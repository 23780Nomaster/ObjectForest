#!/usr/bin/env python3
"""Benchmark objectforest-daemon against bench/eval_cases.jsonl (stdlib only).

Usage: .venv/bin/python bench/run_bench.py [--socket PATH] [--cases PATH]
                                           [--top-k N] [--output out.json]
"""

import argparse
import json
import os
import socket
import sys
import time
from pathlib import Path

PROJECT_ROOT = Path(__file__).resolve().parent.parent
CATEGORIES = ("quanpin", "jianpin", "mixed", "context_disambiguation",
              "typo", "english_mix")


def default_socket_path():
    runtime = os.environ.get("XDG_RUNTIME_DIR")
    if runtime:
        return os.path.join(runtime, "objectforest.sock")
    return "/tmp/objectforest-%d.sock" % os.getuid()


def roundtrip(sock, payload):
    sock.sendall((json.dumps(payload) + "\n").encode())
    buf = b""
    while b"\n" not in buf:
        chunk = sock.recv(4096)
        if not chunk:
            raise ConnectionError("daemon closed connection")
        buf += chunk
    return json.loads(buf.split(b"\n", 1)[0])


def percentile(xs, p):
    xs = sorted(xs)
    return xs[min(len(xs) - 1, int(len(xs) * p))]


def summarize(cases):
    n = len(cases)
    top1 = sum(1 for c in cases if c["rank"] == 0)
    top5 = sum(1 for c in cases if c["rank"] is not None)
    lats = [c["latency_ms"] for c in cases]
    return {"n": n, "top1": top1, "top5": top5,
            "p50_ms": percentile(lats, 0.5), "p95_ms": percentile(lats, 0.95),
            "mean_ms": sum(lats) / n}


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--socket", default=default_socket_path())
    ap.add_argument("--cases", default=str(PROJECT_ROOT / "bench" / "eval_cases.jsonl"))
    ap.add_argument("--top-k", type=int, default=5)
    ap.add_argument("--output", default=None, help="save full results as JSON")
    args = ap.parse_args()

    with open(args.cases, encoding="utf-8") as f:
        eval_cases = [json.loads(line) for line in f if line.strip()]

    try:
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        sock.settimeout(10.0)
        sock.connect(args.socket)
    except OSError as e:
        sys.exit("cannot connect to daemon at %s: %s\n"
                 "start it first: engine/build/objectforest-daemon" % (args.socket, e))

    ping = roundtrip(sock, {"op": "ping"})
    print("daemon: model_loaded=%s lexicon_entries=%s" %
          (ping.get("model_loaded"), ping.get("lexicon_entries")))

    results = []
    for case in eval_cases:
        t0 = time.perf_counter()
        resp = roundtrip(sock, {"op": "query", "req_id": case["id"],
                                "context": case.get("context", ""),
                                "pinyin": case["pinyin"], "top_k": args.top_k})
        client_ms = (time.perf_counter() - t0) * 1000.0
        cands = [c.get("text", "") for c in resp.get("candidates", [])]
        expected = case["expected"]
        rank = cands.index(expected) if expected in cands else None
        results.append({"id": case["id"], "category": case["category"],
                        "context": case.get("context", ""), "pinyin": case["pinyin"],
                        "expected": expected, "candidates": cands, "rank": rank,
                        "latency_ms": resp.get("latency_ms", client_ms)})
    sock.close()

    overall = summarize(results)
    rows = [("category", "n", "top1", "top5", "p50(ms)", "p95(ms)", "mean(ms)")]
    for cat in CATEGORIES:
        sub = [c for c in results if c["category"] == cat]
        if not sub:
            continue
        s = summarize(sub)
        rows.append((cat, str(s["n"]), "%.1f%%" % (100.0 * s["top1"] / s["n"]),
                     "%.1f%%" % (100.0 * s["top5"] / s["n"]),
                     "%.1f" % s["p50_ms"], "%.1f" % s["p95_ms"],
                     "%.1f" % s["mean_ms"]))
    rows.append(("overall", str(overall["n"]),
                 "%.1f%%" % (100.0 * overall["top1"] / overall["n"]),
                 "%.1f%%" % (100.0 * overall["top5"] / overall["n"]),
                 "%.1f" % overall["p50_ms"], "%.1f" % overall["p95_ms"],
                 "%.1f" % overall["mean_ms"]))
    widths = [max(len(r[i]) for r in rows) for i in range(len(rows[0]))]
    for row in rows:
        print("  ".join(cell.ljust(widths[i]) for i, cell in enumerate(row)))

    if args.output:
        with open(args.output, "w", encoding="utf-8") as f:
            json.dump({"overall": overall, "categories": {
                cat: summarize([c for c in results if c["category"] == cat])
                for cat in CATEGORIES if any(c["category"] == cat for c in results)},
                "cases": results}, f, ensure_ascii=False, indent=2)
        print("saved %s" % args.output)
    return 0


if __name__ == "__main__":
    sys.exit(main())
