// objectforest-daemon: Unix socket server for the SPEC.md section 6 JSON protocol.
#include <unistd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "inference.hpp"
#include "lexicon.hpp"
#include "protocol.hpp"

namespace {

volatile sig_atomic_t g_stop = 0;
void on_signal(int) { g_stop = 1; }

struct Daemon {
  of::Lexicon lexicon;
  of::UserDict user_dict;
  of::InferenceEngine engine;
  std::mutex mu;

  Daemon(std::string db_path) : user_dict(std::move(db_path)) {}
};

bool write_all(int fd, const std::string& s) {
  size_t off = 0;
  while (off < s.size()) {
    ssize_t n = write(fd, s.data() + off, s.size() - off);
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    off += (size_t)n;
  }
  return true;
}

bool is_pure_alnum(const std::string& s) {
  if (s.empty()) return false;
  for (unsigned char c : s)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')))
      return false;
  return true;
}

size_t utf8_len(const std::string& s) {
  size_t count = 0;
  for (unsigned char c : s)
    if ((c & 0xC0) != 0x80) ++count;  // count leading bytes only
  return count;
}

// Hybrid fusion: user (4.0) > neural/lexicon consensus (3.0) > exact lexicon
// (2.0) > non-consensus neural (1.5, max 5) > other lexicon (0.0). Positive
// count/freq scores normalize by their group max; neural avg log-probs use
// exp(score - max_logp) so ranking is preserved in (0,1].
std::vector<of::Candidate> fuse(Daemon& d, const of::QueryReq& q) {
  auto norm_positive = [](std::vector<of::Candidate> v, double prio) {
    double m = 0.0;
    for (const auto& c : v) m = std::max(m, c.score);
    for (auto& c : v) c.score = (m > 0.0 ? c.score / m : 0.0) + prio;
    return v;
  };
  std::vector<of::Candidate> merged;
  auto add = [&merged](std::vector<of::Candidate>&& v) {
    for (auto& c : v) {
      bool seen = false;
      for (auto& m : merged)
        if (m.text == c.text) {
          if (c.score > m.score) m = std::move(c);
          seen = true;
          break;
        }
      if (!seen) merged.push_back(std::move(c));
    }
  };

  add(norm_positive(d.user_dict.query(q.pinyin, q.top_k), 4.0));

  auto lexicon = d.lexicon.lookup(q.pinyin, q.top_k);
  auto exact = d.lexicon.lookup_exact(q.pinyin, q.top_k);
  auto has_text = [](const std::vector<of::Candidate>& v, const std::string& text) {
    for (const auto& c : v)
      if (c.text == text) return true;
    return false;
  };

  // Cap neural top_k at 8: keeps beam cost flat when the frontend asks for 50.
  auto neural = d.engine.query(q.context, q.pinyin, std::min(q.top_k, 8));
  const bool pinyin_clean = is_pure_alnum(q.pinyin);
  // Syllable length-sanity guard: skip when pinyin is not clean Quanpin (n_syl == 0).
  const int n_syl = d.lexicon.count_syllables(q.pinyin);
  const size_t max_chars =
      n_syl > 0 ? (size_t)((!exact.empty() && n_syl <= 3) ? n_syl : n_syl + 1) : 0;
  std::vector<of::Candidate> neural_ok;
  neural_ok.reserve(neural.size());
  for (auto& c : neural) {
    if (!c.finished || of::has_repetition_loop(c.text)) continue;
    if (pinyin_clean && of::has_unexpected_punct(c.text)) continue;
    if (n_syl > 0 && utf8_len(c.text) > max_chars) continue;
    neural_ok.push_back(std::move(c));
  }
  double max_logp = -1e300;
  for (const auto& c : neural_ok) max_logp = std::max(max_logp, c.score);

  std::vector<of::Candidate> neural_consensus, neural_other;
  for (auto& c : neural_ok) {
    const double rel = std::exp(c.score - max_logp);
    if (has_text(lexicon, c.text)) {
      c.score = 3.0 + rel;
      c.source = "neural";
      neural_consensus.push_back(std::move(c));
    } else if (neural_other.size() < 5) {
      c.score = 1.5 + rel;
      c.source = "neural";
      neural_other.push_back(std::move(c));
    }
  }

  std::vector<of::Candidate> lex_exact, lex_other;
  for (auto& c : lexicon) {
    if (has_text(exact, c.text))
      lex_exact.push_back(std::move(c));
    else
      lex_other.push_back(std::move(c));
  }

  add(std::move(neural_consensus));
  add(norm_positive(std::move(lex_exact), 2.0));
  add(std::move(neural_other));
  add(norm_positive(std::move(lex_other), 0.0));

  std::sort(merged.begin(), merged.end(),
            [](const of::Candidate& a, const of::Candidate& b) { return a.score > b.score; });
  if ((int)merged.size() > q.top_k) merged.resize((size_t)q.top_k);
  return merged;
}

std::string handle_request(Daemon& d, const std::string& line) {
  of::Request req = of::parse_request(line);
  if (req.op == of::Op::Invalid) return of::resp_error(req.error);
  std::lock_guard<std::mutex> lock(d.mu);
  switch (req.op) {
    case of::Op::Ping:
      return of::resp_ping_ok(d.engine.loaded(), d.lexicon.size());
    case of::Op::Reset:
      d.engine.reset();
      return of::resp_ok();
    case of::Op::Commit: {
      std::string err;
      if (!d.user_dict.record_commit(req.commit.pinyin, req.commit.text, &err))
        return of::resp_error(err);
      return of::resp_ok();
    }
    case of::Op::Query: {
      auto t0 = std::chrono::steady_clock::now();
      auto cands = fuse(d, req.query);
      double ms = std::chrono::duration<double, std::milli>(
                      std::chrono::steady_clock::now() - t0)
                      .count();
      return of::resp_query_ok(req.query.req_id, cands, ms);
    }
    default:
      return of::resp_error("unhandled op");
  }
}

void handle_client(int fd, Daemon* d) {
  FILE* in = fdopen(fd, "r");
  if (!in) {
    close(fd);
    return;
  }
  char* buf = nullptr;
  size_t cap = 0;
  while (!g_stop) {
    ssize_t n = getline(&buf, &cap, in);
    if (n < 0) break;
    std::string line(buf, (size_t)n);
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
    if (line.empty()) continue;
    if (line.size() > (1u << 20)) {
      write_all(fd, of::resp_error("line too long") + "\n");
      break;
    }
    std::string resp = handle_request(*d, line) + "\n";
    if (!write_all(fd, resp)) break;
  }
  free(buf);
  fclose(in);  // closes fd
}

void usage(const char* prog) {
  std::fprintf(stderr,
               "usage: %s [--model <path.gguf>] [--lexicon <lexicon.tsv>] [--user-db <path>]\n"
               "          [--socket <path>] [--threads <n>] [--beam-size <n>]\n",
               prog);
}

}  // namespace

int main(int argc, char** argv) {
  std::string model_path;
  std::string lexicon_path = "data/lexicon.tsv";
  std::string socket_path;
  std::string user_db = of::default_user_dict_path();
  int threads = 0;  // default: hardware_concurrency/2 capped at 8
  int beam_size = 4;

  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto next = [&](const char* flag) -> std::string {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "%s: %s needs a value\n", argv[0], flag);
        std::exit(2);
      }
      return argv[++i];
    };
    if (a == "--model") model_path = next("--model");
    else if (a == "--lexicon") lexicon_path = next("--lexicon");
    else if (a == "--user-db") user_db = next("--user-db");
    else if (a == "--socket") socket_path = next("--socket");
    else if (a == "--threads") threads = std::atoi(next("--threads").c_str());
    else if (a == "--beam-size") beam_size = std::atoi(next("--beam-size").c_str());
    else if (a == "--help") { usage(argv[0]); return 0; }
    else {
      std::fprintf(stderr, "%s: unknown flag: %s\n", argv[0], a.c_str());
      usage(argv[0]);
      return 2;
    }
  }

  if (threads <= 0) {
    unsigned hw = std::thread::hardware_concurrency();
    threads = hw ? (int)std::min(8u, std::max(2u, hw / 2)) : 4;
  }
  beam_size = std::clamp(beam_size, 1, 8);

  if (socket_path.empty()) {
    if (const char* x = std::getenv("XDG_RUNTIME_DIR"); x && *x)
      socket_path = std::string(x) + "/objectforest.sock";
    else
      socket_path = "/tmp/objectforest-" + std::to_string(getuid()) + ".sock";
  }

  // Heap-allocated on purpose: detached client threads may still be running
  // when main returns on SIGINT/SIGTERM, so its destructor must not run.
  static Daemon* d = new Daemon(user_db);

  std::string err;
  if (!d->lexicon.load(lexicon_path, &err)) {
    std::fprintf(stderr, "objectforest-daemon: lexicon: %s\n", err.c_str());
    return 1;
  }
  if (!d->user_dict.open(&err)) {
    std::fprintf(stderr, "objectforest-daemon: user-db: %s\n", err.c_str());
    return 1;
  }
  d->engine.load(model_path, beam_size, threads, &err);  // optional: lexicon+user only on failure
  if (!model_path.empty() && !d->engine.loaded())
    std::fprintf(stderr, "objectforest-daemon: model disabled: %s\n", err.c_str());

  int sfd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (sfd < 0) {
    std::fprintf(stderr, "objectforest-daemon: socket: %s\n", std::strerror(errno));
    return 1;
  }
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  std::strncpy(addr.sun_path, socket_path.c_str(), sizeof(addr.sun_path) - 1);
  if (bind(sfd, (sockaddr*)&addr, sizeof(addr)) != 0) {
    if (errno == EADDRINUSE) {
      // Stale socket from a previous run: remove and retry once.
      unlink(socket_path.c_str());
      if (bind(sfd, (sockaddr*)&addr, sizeof(addr)) != 0) {
        std::fprintf(stderr, "objectforest-daemon: bind: %s\n", std::strerror(errno));
        close(sfd);
        return 1;
      }
    } else {
      std::fprintf(stderr, "objectforest-daemon: bind: %s\n", std::strerror(errno));
      close(sfd);
      return 1;
    }
  }
  chmod(socket_path.c_str(), 0600);
  if (listen(sfd, 16) != 0) {
    std::fprintf(stderr, "objectforest-daemon: listen: %s\n", std::strerror(errno));
    close(sfd);
    unlink(socket_path.c_str());
    return 1;
  }

  signal(SIGPIPE, SIG_IGN);  // write to a closed client socket must not kill us
  struct sigaction sa {};
  sa.sa_handler = on_signal;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGINT, &sa, nullptr);
  sigaction(SIGTERM, &sa, nullptr);

  std::fprintf(stderr,
               "objectforest-daemon: listening on %s (model=%s lexicon=%zu threads=%d beam=%d)\n",
               socket_path.c_str(), d->engine.loaded() ? model_path.c_str() : "none",
               d->lexicon.size(), threads, beam_size);

  while (!g_stop) {
    int cfd = accept(sfd, nullptr, nullptr);
    if (cfd < 0) {
      if (errno == EINTR) continue;  // signal arrived
      break;
    }
    std::thread(handle_client, cfd, d).detach();
  }

  close(sfd);
  unlink(socket_path.c_str());
  std::fflush(stdout);
  std::fflush(stderr);
  return 0;
}
