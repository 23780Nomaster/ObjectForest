#!/usr/bin/env python3
"""Build training shards for the ObjectForest pinyin IME model.

Run: .venv/bin/python data/download_rime_ice.py
     .venv/bin/python tokenizer/build_tokenizer.py
     .venv/bin/python data/prepare_dataset.py --mode smoke
     .venv/bin/python data/prepare_dataset.py --mode full   # streams HF corpora

Shard format in data/processed_{smoke,full}/:
  {split}_ids.bin     uint16 flat array of token IDs (samples packed back-to-back)
  {split}_offsets.bin uint64 array of length N+1: start index of each sample
                      (and total length as the last entry) into {split}_ids.bin
  {split}_out_pos.bin uint16 array of length N: index of the <|out|> token
                      within each sample
  meta.json           counts, vocab_size, max_seq_len, special token ids, layout
Training masks labels at positions <= out_pos to -100 (loss only after <|out|>).
"""
from __future__ import annotations

import argparse
import json
import random
import re
import sys
from pathlib import Path

import numpy as np

from synthesize import HAN_RE, synthesize_sample

ROOT = Path(__file__).resolve().parent.parent
LEXICON = ROOT / "data" / "lexicon.tsv"
TOKENIZER_DIR = ROOT / "artifacts" / "tokenizer"
MAX_SEQ_LEN = 256
CTX, PY, OUT, EOS = 2, 3, 4, 1
FLUSH_SAMPLES = 50000

SLOTS = {
    "{TIME}": ["今天", "明天", "昨天", "周末", "早上", "下午", "晚上", "现在",
               "下周", "刚才", "后天", "每年夏天", "放假的时候"],
    "{PLACE}": ["公司", "学校", "家里", "超市", "公园", "图书馆", "咖啡馆",
                "医院", "地铁站", "机场", "火车站", "商场"],
    "{FOOD}": ["米饭", "面条", "饺子", "火锅", "苹果", "咖啡", "牛奶", "鸡蛋",
               "面包", "西瓜", "包子", "蛋糕"],
    "{ACT}": ["跑步", "游泳", "看书", "写代码", "听音乐", "看电影", "打篮球",
              "做饭", "逛街", "睡觉", "散步", "玩游戏"],
    "{NAME}": ["小明", "小红", "张伟", "李娜", "王强", "刘洋", "陈晨", "赵磊"],
    "{TECH}": ["电脑", "手机", "程序", "软件", "数据库", "服务器", "网络",
               "算法", "系统", "浏览器", "编译器", "路由器"],
    "{NUM}": ["三", "五", "十", "二十", "五十", "一百", "两百"],
    "{ADJ}": ["高兴", "开心", "累", "忙", "舒服", "方便", "便宜", "好吃",
              "漂亮", "安静", "热闹", "简单"],
    "{CLOTHES}": ["外套", "衬衫", "牛仔裤", "运动鞋", "帽子", "围巾"],
}

TEMPLATES = [
    # daily life
    "你{ACT}了吗",
    "我{ADJ}得不行",
    "{TIME}一起去{PLACE}吧",
    "这个{FOOD}真{ADJ}",
    "他正在{PLACE}{ACT}",
    "我们{PLACE}见",
    "今天天气{ADJ}",
    "我想吃{FOOD}",
    "帮我买{NUM}个{FOOD}",
    "{NAME}昨天没来{PLACE}",
    "这件{CLOTHES}太{ADJ}了",
    "晚上要不要一起去{PLACE}",
    "我{ACT}回来了",
    "她{ACT}完就去{PLACE}了",
    "门口的{PLACE}关门了",
    "这个{FOOD}多少钱一斤",
    "你最近在{ACT}吗",
    "明天{PLACE}有活动",
    "我刚从{PLACE}回来",
    "他{ACT}的时候摔倒了",
    "妈妈做的{FOOD}最好吃",
    "下{PLACE}买点{FOOD}",
    "周末去{PLACE}{ACT}怎么样",
    "这件{CLOTHES}多少钱",
    "我把{FOOD}落在{PLACE}了",
    "你{PLACE}怎么走",
    "今天{PLACE}人特别多",
    "他{ADJ}得说不出话",
    "我们{ACT}去不去",
    "冰箱里的{FOOD}坏了",
    "下午{PLACE}见",
    "孩子{ACT}去了",
    "这{FOOD}太{ADJ}了",
    "你{ACT}多少年了",
    "他{PLACE}工作{NUM}年了",
    # conversation
    "你觉得怎么样",
    "这件事就这么定了",
    "你怎么才来",
    "别着急慢慢说",
    "我知道了谢谢",
    "那我们现在出发",
    "你说的有道理",
    "我也这么觉得",
    "下次再聊",
    "就这么说定了",
    "你有什么想法",
    "让我想想再说",
    "没问题包在我身上",
    "这个主意不错",
    "我们好好谈谈",
    "你先听我说完",
    "真的假的我不信",
    "太好了就这样",
    "随便你看着办",
    "不好意思打扰了",
    "没关系不用客气",
    "请问这里有人吗",
    "麻烦你帮我一下",
    "谢谢你的帮助",
    "大家安静一下",
    "时间不早了该走了",
    "这件事以后再说",
    "你到底想说什么",
    "我已经等很久了",
    "能不能快点",
    # study & work
    "他每天都在{PLACE}学习",
    "这个{PLACE}的工资很高",
    "我把作业忘在{PLACE}了",
    "考试时间定在{TIME}",
    "他{ACT}的水平很高",
    "这个项目{TIME}交付",
    "我们{PLACE}开会讨论",
    "论文写到一半卡住了",
    "老师布置的作业太难了",
    "他在准备下个月的考试",
    "今天加班到很晚",
    "这份报告{TIME}之前要交",
    "新来的同事很认真",
    "他把工作辞了",
    "这个月业绩不错",
    "我们{PLACE}见个面吧",
    "会议改到下午两点",
    "他负责这个项目",
    "方案已经通过了",
    "合同今天签完了",
    # tech
    "我的{TECH}突然死机了",
    "这个软件更新之后变得很卡",
    "数据库查询太慢了需要优化",
    "服务器内存不够用了",
    "代码编译通过了但是运行报错",
    "网络连接不稳定总是掉线",
    "人工智能的发展速度超出了预期",
    "开源社区的氛围越来越好了",
    "这个函数的时间复杂度太高了",
    "他把数据备份到了云端",
    "新版本的{TECH}功能更强了",
    "这个接口的响应速度很慢",
    "我写了一个脚本自动处理数据",
    "程序员每天都在改需求",
    "这个框架的文档写得很清楚",
    "手机上的应用占了很多内存",
    "他重启了{TECH}之后就好了",
    "这个网站加载速度太慢了",
    "机器学习模型的训练成本很高",
    "用命令行操作效率更高",
    "他把密码忘了只好重置",
    "这个游戏的画面很精美",
    "网络安全问题越来越严重",
    "他在学习新的编程语言",
    "这个算法能解决很多问题",
    # travel & misc
    "明天出差去外地",
    "火车票已经买好了",
    "这条路经常堵车",
    "他开车去{PLACE}了",
    "行李收拾好了吗",
    "航班延误了两个小时",
    "酒店已经订好了",
    "这次旅行玩得很开心",
    "地图上找不到这个地方",
    "他骑车摔了一跤",
    "公交车还要等很久",
    "这个城市很漂亮",
    "山上风景特别好",
    "河边有很多人钓鱼",
    "他每天跑步锻炼身体",
    "外面的雨下得很大",
    "记得带伞出门",
    "天气越来越冷了",
    "春天来了花都开了",
    "他养了一只猫",
    "这只狗很听话",
    "菜市场的菜很新鲜",
    "他把房间打扫得很干净",
    "邻居家的小孩很调皮",
    "这个电视剧很好看",
    "电影票已经卖完了",
    "他唱歌唱得很好听",
    "比赛结果出来了",
    "他赢了这场比赛",
    "球队今天输了",
    "他每天早上六点起床",
    "晚饭吃什么好呢",
    "这道菜怎么做的",
    "他做饭的手艺不错",
    "这家店的菜很好吃",
    "他一个月挣多少钱",
    "这个月开销太大了",
    "存钱买房不容易",
    "房价又涨了",
    "他租的房子离公司很近",
    "快递什么时候到",
    "他在网上买了很多东西",
    "这个包裹是寄给谁的",
    "他把垃圾扔到楼下",
    "小区里新开了一家店",
    "他去医院看病了",
    "身体不舒服就早点休息",
    "医生让他多喝水",
    "他感冒了还没好",
    "锻炼身体很重要",
]

# (sentence, key_word): the key word is always used as the commit target so
# the model must rely on context to disambiguate the pinyin.
DISAMBIG_PAIRS = [
    ("我去银行取点钱", "银行"),
    ("河对岸有一片银杏林", "银杏"),
    ("苹果很好吃", "苹果"),
    ("苹果公司发布了新手机", "苹果"),
    ("他喜欢听音乐", "音乐"),
    ("远处隐约传来歌声", "隐约"),
    ("我没有时间了", "时间"),
    ("实践是检验真理的唯一标准", "实践"),
    ("这个事件影响很大", "事件"),
    ("这道数学公式很难", "公式"),
    ("这是公事不是私事", "公事"),
    ("知识就是力量", "知识"),
    ("我只是路过而已", "只是"),
    ("他的生意做得很大", "生意"),
    ("这个方案通过了", "方案"),
    ("他对此很反感", "反感"),
    ("他说的很有道理", "道理"),
    ("他每天练习倒立", "倒立"),
    ("我的手机没电了", "手机"),
    ("他在收集邮票", "收集"),
    ("这个星期五有考试", "星期"),
    ("最近兴起了露营热", "兴起"),
    ("总会有办法的", "办法"),
    ("学校颁发了奖状", "颁发"),
    ("请解释一下原因", "解释"),
    ("这块木头很结实", "结实"),
    ("他是一名医生", "医生"),
    ("这是他一生的事业", "一生"),
    ("她买了一件新衣服", "衣服"),
    ("他每天坚持跑步", "跑步"),
    ("这个城市发展很快", "城市"),
    ("他在城市场馆工作", "城市"),
]

GLUE = ["", "", "", "的", "了", "和", "，", "。"]


def load_lexicon_words(rng: random.Random, cap: int = 400000) -> list[str]:
    """Reservoir-sample words from lexicon.tsv."""
    words: list[str] = []
    for i, line in enumerate(open(LEXICON, encoding="utf-8")):
        word = line.split("\t")[1]
        if i < cap:
            words.append(word)
        else:
            j = rng.randrange(i + 1)
            if j < cap:
                words[j] = word
    return words


def make_lexicon_doc(words: list[str], rng: random.Random) -> str:
    n = rng.randrange(2, 7)
    parts = [rng.choice(words) for _ in range(n)]
    doc = parts[0]
    for w in parts[1:]:
        doc += rng.choice(GLUE) + w
    return doc


def fill_template(tpl: str, rng: random.Random) -> str:
    while "{" in tpl:
        tpl = re.sub(r"\{[A-Z]+\}", lambda m: rng.choice(SLOTS[m.group(0)]), tpl, count=1)
    return tpl


def make_template_doc(rng: random.Random) -> str:
    return fill_template(rng.choice(TEMPLATES), rng)


def iter_docs(rng: random.Random, lex_words: list[str]):
    pairs = list(DISAMBIG_PAIRS)
    while True:
        kind = rng.random()
        if kind < 0.12:
            text, word = rng.choice(pairs)
            i = text.find(word)
            yield text, (i, i + len(word))
        elif kind < 0.55:
            yield make_template_doc(rng), None
        else:
            yield make_lexicon_doc(lex_words, rng), None


def build_sample(context: str, pinyin: str, target: str, tok,
                 max_seq_len: int = MAX_SEQ_LEN) -> tuple[list[int], int]:
    ids = tok.encode(f"<|ctx|>{context}<|py|>{pinyin}<|out|>{target}<|eos|>",
                     add_special_tokens=False)
    if len(ids) > max_seq_len:
        # keep <|ctx|> and the tail (which always contains <|out|>..<|eos|>)
        ids = [ids[0]] + ids[-(max_seq_len - 1):]
    out_pos = ids.index(OUT)
    assert len(ids) <= max_seq_len and ids[0] == CTX and ids[-1] == EOS
    return ids, out_pos


class ShardWriter:
    def __init__(self, out_dir: Path, name: str):
        self.ids_path = out_dir / f"{name}_ids.bin"
        self.offsets_path = out_dir / f"{name}_offsets.bin"
        self.out_pos_path = out_dir / f"{name}_out_pos.bin"
        self.buf_ids: list[int] = []
        self.buf_offsets: list[int] = []
        self.buf_out_pos: list[int] = []
        self.n = 0
        self.total_ids = 0

    def add(self, ids: list[int], out_pos: int):
        self.buf_ids.extend(ids)
        self.buf_offsets.append(self.total_ids)
        self.buf_out_pos.append(out_pos)
        self.total_ids += len(ids)
        self.n += 1
        if len(self.buf_ids) >= FLUSH_SAMPLES * MAX_SEQ_LEN:
            self.flush()

    def flush(self):
        with open(self.ids_path, "ab") as f:
            np.array(self.buf_ids, dtype=np.uint16).tofile(f)
        with open(self.offsets_path, "ab") as f:
            np.array(self.buf_offsets, dtype=np.uint64).tofile(f)
        with open(self.out_pos_path, "ab") as f:
            np.array(self.buf_out_pos, dtype=np.uint16).tofile(f)
        self.buf_ids.clear()
        self.buf_offsets.clear()
        self.buf_out_pos.clear()

    def close(self):
        self.flush()
        with open(self.offsets_path, "ab") as f:
            np.array([self.total_ids], dtype=np.uint64).tofile(f)


def write_meta(out_dir: Path, mode: str, split: str, n_train: int, n_val: int):
    meta = {
        "mode": mode,
        "vocab_size": 8192,
        "max_seq_len": MAX_SEQ_LEN,
        "special_token_ids": {"pad": 0, "eos": EOS, "ctx": CTX, "py": PY,
                              "out": OUT, "unk": 5},
        "dtype": {"ids": "uint16", "offsets": "uint64", "out_pos": "uint16"},
        "layout": ("{split}_ids.bin: flat uint16 token ids, samples packed "
                   "back-to-back; {split}_offsets.bin: N+1 uint64 start offsets; "
                   "{split}_out_pos.bin: N uint16 indices of the <|out|> token "
                   "in each sample; loss mask: labels at positions <= out_pos "
                   "are set to -100"),
        "loss_mask": "labels[0 : out_pos + 1] = -100",
        "split": split,
        "train": {"samples": n_train, "ids_file": "train_ids.bin",
                  "offsets_file": "train_offsets.bin",
                  "out_pos_file": "train_out_pos.bin"},
        "val": {"samples": n_val, "ids_file": "val_ids.bin",
                "offsets_file": "val_offsets.bin", "out_pos_file": "val_out_pos.bin"},
    }
    (out_dir / "meta.json").write_text(json.dumps(meta, ensure_ascii=False, indent=2)
                                       + "\n", encoding="utf-8")


def run_smoke(out_dir: Path, num_samples: int, seed: int):
    from transformers import AutoTokenizer
    tok = AutoTokenizer.from_pretrained(str(TOKENIZER_DIR))
    rng = random.Random(seed)
    lex_words = load_lexicon_words(rng)
    print(f"lexicon words sampled: {len(lex_words)}")

    out_dir.mkdir(parents=True, exist_ok=True)
    for f in out_dir.glob("*.bin"):
        f.unlink()
    train_w, val_w = ShardWriter(out_dir, "train"), ShardWriter(out_dir, "val")
    n_train = n_val = 0
    docs = iter_docs(rng, lex_words)
    while n_train + n_val < num_samples:
        text, span = next(docs)
        is_val = rng.random() < 0.02
        w = val_w if is_val else train_w
        for _ in range(rng.randrange(2, 4)):
            s = synthesize_sample(text, rng, span=span)
            ids, out_pos = build_sample(s["context"], s["pinyin"], s["target"], tok)
            w.add(ids, out_pos)
            if is_val:
                n_val += 1
            else:
                n_train += 1
    train_w.close()
    val_w.close()
    write_meta(out_dir, "smoke", "doc_level_random_98_2_seed%d" % seed, n_train, n_val)
    print(f"smoke: train={n_train} val={n_val} -> {out_dir}/")


def is_clean_cn(text: str, t2s: dict) -> bool:
    """Keep lines that are mostly Simplified Chinese, 8..500 chars."""
    text = re.sub(r"\s+", "", text)
    if not (8 <= len(text) <= 500):
        return False
    han = sum(1 for ch in text if HAN_RE.match(ch))
    if han / len(text) < 0.6:
        return False
    trad = 0
    for ch in text:
        opts = t2s.get(ch)
        if opts and ch not in opts:
            trad += 1
    return trad / max(han, 1) < 0.02


TEXT_FIELDS = ("text", "content", "output", "instruction", "completion", "input")
DEFAULT_DATASETS = ["BelleGroup/train_2M_CN", "BelleGroup/train_1M_CN",
                    "opencsg/chinese-fineweb-edu"]
SEG_MIN, SEG_MAX = 8, 200
LOG_EVERY = 50000


def parse_repo_config(spec: str) -> tuple[str, str | None]:
    repo, sep, config = spec.partition(":")
    return repo, (config if sep and config else None)


def extract_texts(row: dict, text_field: str | None = None):
    fields = (text_field,) if text_field else TEXT_FIELDS
    for field in fields:
        val = row.get(field)
        if isinstance(val, str) and val.strip():
            yield val.strip()


def split_text_segments(text: str, min_len: int = SEG_MIN,
                        max_len: int = SEG_MAX):
    """Split a document on 。！？ and newlines into 8..200 char segments;
    over-long sentences are further split on commas and hard-wrapped."""
    for chunk in re.findall(r"[^。！？\n]+[。！？]*", text):
        chunk = re.sub(r"\s+", " ", chunk).strip()
        if not chunk:
            continue
        if len(chunk) <= max_len:
            parts = [chunk]
        else:
            parts, cur = [], ""
            for piece in re.findall(r"[^，,；;：:]+[，,；;：:]*", chunk):
                if len(piece) > max_len:
                    if cur:
                        parts.append(cur)
                        cur = ""
                    parts.extend(piece[i:i + max_len]
                                 for i in range(0, len(piece), max_len))
                elif cur and len(cur) + len(piece) > max_len:
                    parts.append(cur)
                    cur = piece
                else:
                    cur += piece
            if cur:
                parts.append(cur)
        for part in parts:
            part = part.strip()
            if min_len <= len(part) <= max_len:
                yield part


def stream_texts(dataset_names: list[str], text_field: str | None = None):
    """Stream clean text segments from HuggingFace datasets; supports
    repo:config specs and auto-extracts common text schema fields."""
    import datasets
    for spec in dataset_names:
        repo, config = parse_repo_config(spec)
        kwargs = {"name": config} if config else {}
        ds = datasets.load_dataset(repo, split="train", streaming=True, **kwargs)
        for row in ds:
            for text in extract_texts(row, text_field):
                yield from split_text_segments(text)


def stream_local_files(paths: list[str], text_field: str | None = None):
    """Stream clean text segments from .txt (line-per-doc) or .jsonl files."""
    for path in map(Path, paths):
        if not path.is_file():
            raise FileNotFoundError(path)
        with open(path, encoding="utf-8") as f:
            if path.suffix == ".jsonl":
                for line in f:
                    line = line.strip()
                    if not line:
                        continue
                    try:
                        row = json.loads(line)
                    except json.JSONDecodeError:
                        continue
                    if isinstance(row, str):
                        row = {"text": row}
                    if isinstance(row, dict):
                        for text in extract_texts(row, text_field):
                            yield from split_text_segments(text)
            else:
                for line in f:
                    yield from split_text_segments(line)


def run_full(out_dir: Path, dataset_names: list[str], max_samples: int | None,
             seed: int, local_files: list[str] | None = None,
             per_dataset_cap: int | None = None):
    from transformers import AutoTokenizer
    tok = AutoTokenizer.from_pretrained(str(TOKENIZER_DIR))
    rng = random.Random(seed)
    sys.path.insert(0, str(ROOT / "data"))
    from download_rime_ice import load_t2s_map
    t2s = load_t2s_map()

    out_dir.mkdir(parents=True, exist_ok=True)
    for f in out_dir.glob("*.bin"):
        f.unlink()
    train_w, val_w = ShardWriter(out_dir, "train"), ShardWriter(out_dir, "val")
    n_train = n_val = 0
    logged_bucket = 0

    def add_text(text: str) -> bool:
        nonlocal n_train, n_val, logged_bucket
        if not is_clean_cn(text, t2s):
            return False
        for _ in range(rng.randrange(1, 3)):
            if max_samples and n_train + n_val >= max_samples:
                break
            s = synthesize_sample(text, rng)
            ids, out_pos = build_sample(s["context"], s["pinyin"], s["target"], tok)
            if (n_train + n_val) % 50 == 0:  # ~2% validation
                val_w.add(ids, out_pos)
                n_val += 1
            else:
                train_w.add(ids, out_pos)
                n_train += 1
            total = n_train + n_val
            bucket = total // LOG_EVERY
            if bucket > logged_bucket:
                logged_bucket = bucket
                print(f"progress: {total} samples "
                      f"(train={n_train} val={n_val})", flush=True)
        return True

    streams = [stream_texts([name]) for name in dataset_names]
    if local_files:
        streams += [stream_local_files([p]) for p in local_files]

    n_streams = len(streams)
    base_cap = max(1, max_samples // n_streams) \
        if per_dataset_cap is None and max_samples and n_streams > 1 else None
    for i, stream in enumerate(streams):
        if max_samples and n_train + n_val >= max_samples:
            break
        if per_dataset_cap is not None:
            cap = per_dataset_cap
        elif base_cap is not None:
            # later datasets absorb the budget left by earlier ones that ran dry
            remaining = max_samples - (n_train + n_val)
            cap = max(base_cap, remaining - base_cap * (n_streams - i - 1))
        else:
            cap = None
        before = n_train + n_val
        for text in stream:
            add_text(text)
            total = n_train + n_val
            if max_samples and total >= max_samples:
                break
            if cap and total - before >= cap:
                break

    train_w.close()
    val_w.close()
    write_meta(out_dir, "full", "every_50th_sample", n_train, n_val)
    print(f"full: train={n_train} val={n_val} -> {out_dir}/")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--mode", choices=["smoke", "full"], required=True)
    ap.add_argument("--num-samples", type=int, default=None,
                    help="default: 60000 smoke, 5000000 full (full 0 = unlimited)")
    ap.add_argument("--datasets", nargs="*", default=None,
                    help=f"HF repo[:config] specs (default: {DEFAULT_DATASETS})")
    ap.add_argument("--local-files", nargs="*", default=None,
                    help="optional .txt / .jsonl files for offline corpora")
    ap.add_argument("--per-dataset-cap", type=int, default=None,
                    help="max samples per dataset (default: balanced cap)")
    ap.add_argument("--outdir", default=None)
    ap.add_argument("--seed", type=int, default=42)
    args = ap.parse_args()

    out_dir = Path(args.outdir) if args.outdir else ROOT / f"data/processed_{args.mode}"
    if args.mode == "smoke":
        num = args.num_samples if args.num_samples is not None else 60000
        run_smoke(out_dir, num, args.seed)
    else:
        num = args.num_samples if args.num_samples is not None else 5000000
        datasets = args.datasets
        if datasets is None:
            datasets = [] if args.local_files else DEFAULT_DATASETS
        run_full(out_dir, datasets, num or None, args.seed,
                 local_files=args.local_files,
                 per_dataset_cap=args.per_dataset_cap)


if __name__ == "__main__":
    main()
