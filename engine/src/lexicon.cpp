#include "lexicon.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <system_error>

namespace of {

namespace {

// Standard pinyin syllable table (ü written as "v").
constexpr const char* kSyllables =
    "a ai an ang ao ba bai ban bang bao bei ben beng bi bian biao bie bin bing bo bu "
    "ca cai can cang cao ce cen ceng cha chai chan chang chao che chen cheng chi chong chou chu chua chuai chuan chuang chui chun chuo ci cong cou cu cuan cui cun cuo "
    "da dai dan dang dao de dei den deng di dia dian diao die ding diu dong dou du duan dui dun duo "
    "e ei en eng er fa fan fang fei fen feng fo fou fu "
    "ga gai gan gang gao ge gei gen geng gong gou gu gua guai guan guang gui gun guo "
    "ha hai han hang hao he hei hen heng hm hng hong hou hu hua huai huan huang hui hun huo "
    "ji jia jian jiang jiao jie jin jing jiong jiu ju juan jue jun "
    "ka kai kan kang kao ke kei ken keng kong kou ku kua kuai kuan kuang kui kun kuo "
    "la lai lan lang lao le lei leng li lia lian liang liao lie lin ling liu lo long lou lu lv luan lve lun luo "
    "m ma mai man mang mao me mei men meng mi mian miao mie min ming miu mo mou mu "
    "n na nai nan nang nao ne nei nen neng ng ni nian niang niao nie nin ning niu nong nou nu nv nuan nve nuo "
    "o ou pa pai pan pang pao pei pen peng pi pian piao pie pin ping po pou pu "
    "qi qia qian qiang qiao qie qin qing qiong qiu qu quan que qun "
    "ran rang rao re ren reng ri rong rou ru rua ruan rui run ruo "
    "sa sai san sang sao se sen seng sha shai shan shang shao she shei shen sheng shi shou shu shua shuai shuan shuang shui shun shuo si song sou su suan sui sun suo "
    "ta tai tan tang tao te teng ti tian tiao tie ting tong tou tu tuan tui tun tuo "
    "wa wai wan wang wei wen weng wo wu "
    "xi xia xian xiang xiao xie xin xing xiong xiu xu xuan xue xun "
    "ya yan yang yao ye yi yin ying yo yong you yu yuan yue yun "
    "za zai zan zang zao ze zei zen zeng zha zhai zhan zhang zhao zhe zhei zhen zheng zhi zhong zhou zhu zhua zhuai zhuan zhuang zhui zhun zhuo zi zong zou zu zuan zui zun zuo";

struct SyllableTrie {
  struct Node {
    int child[26];
    bool term = false;
    Node() {
      for (int i = 0; i < 26; ++i) child[i] = -1;
    }
  };
  std::vector<Node> nodes{1};

  SyllableTrie() {
    const char* p = kSyllables;
    while (*p) {
      while (*p == ' ') ++p;
      const char* e = p;
      while (*e && *e != ' ') ++e;
      insert(std::string_view(p, (size_t)(e - p)));
      p = e;
    }
  }
  void insert(std::string_view syl) {
    int n = 0;
    for (char ch : syl) {
      int c = ch - 'a';
      if (nodes[n].child[c] < 0) {
        nodes[n].child[c] = (int)nodes.size();
        nodes.emplace_back();
      }
      n = nodes[n].child[c];
    }
    nodes[n].term = true;
  }
};

const SyllableTrie& trie() {
  static const SyllableTrie t;
  return t;
}

// Fixed-width packing: each initial in a 5-bit slot, sentinel 0 sorts before 'a'.
constexpr int kMaxInitials = 12;  // 60 bits

uint64_t pack_initials(std::string_view inits) {
  uint64_t key = 0;
  // shortcut: initials past 12 chars share the key of their 12-char prefix
  // (over-inclusive matches only; longest real pinyin is ~40 syllables)
  for (size_t i = 0; i < inits.size() && i < (size_t)kMaxInitials; ++i) {
    char c = inits[i];
    int v = (c >= 'a' && c <= 'z') ? c - 'a' + 1 : 0;
    key |= (uint64_t)v << (5 * (kMaxInitials - 1 - (int)i));
  }
  return key;
}

constexpr double kHalfLifeDays = 30.0;
constexpr double kSecondsPerDay = 86400.0;

bool set_err(std::string* err, const std::string& msg) {
  if (err) *err = msg;
  return false;
}

bool is_unspaced_quanpin(const std::string& s) {
  if (s.size() < 4) return false;
  for (unsigned char c : s)
    if (c < 'a' || c > 'z') return false;
  return true;
}

void collect_syllable_completions(const SyllableTrie& t, int node, std::string& suffix,
                                  std::vector<std::string>* out) {
  if (t.nodes[node].term) out->push_back(suffix);
  for (int c = 0; c < 26; ++c) {
    int child = t.nodes[node].child[c];
    if (child < 0) continue;
    suffix.push_back((char)('a' + c));
    collect_syllable_completions(t, child, suffix, out);
    suffix.pop_back();
  }
}

// Lexicographic compare of to_t9_digits(pinyin) with `digits`, allocation-free.
int cmp_t9_key(std::string_view pinyin, std::string_view digits) {
  size_t n = std::min(pinyin.size(), digits.size());
  for (size_t i = 0; i < n; ++i) {
    char d = Lexicon::pinyin_char_to_t9(pinyin[i]);
    if (d != digits[i]) return d < digits[i] ? -1 : 1;
  }
  if (pinyin.size() == digits.size()) return 0;
  return pinyin.size() < digits.size() ? -1 : 1;
}

bool t9_has_prefix(std::string_view pinyin, std::string_view digits) {
  if (pinyin.size() <= digits.size()) return false;
  for (size_t i = 0; i < digits.size(); ++i)
    if (Lexicon::pinyin_char_to_t9(pinyin[i]) != digits[i]) return false;
  return true;
}

template <typename Pred>
size_t first_true(const std::vector<uint32_t>& idx, Pred pred) {
  size_t lo = 0, hi = idx.size();
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (pred(idx[mid])) hi = mid;
    else lo = mid + 1;
  }
  return lo;
}

}  // namespace

bool has_repetition_loop(const std::string& text) {
  std::vector<uint32_t> cps;
  cps.reserve(text.size());
  size_t i = 0, n = text.size();
  while (i < n) {
    unsigned char c = (unsigned char)text[i];
    uint32_t cp;
    size_t len;
    if (c < 0x80) {
      cp = c;
      len = 1;
    } else if ((c & 0xE0) == 0xC0 && i + 1 < n &&
               ((unsigned char)text[i + 1] & 0xC0) == 0x80) {
      cp = ((uint32_t)(c & 0x1F) << 6) | ((unsigned char)text[i + 1] & 0x3F);
      len = 2;
    } else if ((c & 0xF0) == 0xE0 && i + 2 < n &&
               ((unsigned char)text[i + 1] & 0xC0) == 0x80 &&
               ((unsigned char)text[i + 2] & 0xC0) == 0x80) {
      cp = ((uint32_t)(c & 0x0F) << 12) | (((unsigned char)text[i + 1] & 0x3F) << 6) |
           ((unsigned char)text[i + 2] & 0x3F);
      len = 3;
    } else if ((c & 0xF8) == 0xF0 && i + 3 < n &&
               ((unsigned char)text[i + 1] & 0xC0) == 0x80 &&
               ((unsigned char)text[i + 2] & 0xC0) == 0x80 &&
               ((unsigned char)text[i + 3] & 0xC0) == 0x80) {
      cp = ((uint32_t)(c & 0x07) << 18) | (((unsigned char)text[i + 1] & 0x3F) << 12) |
           (((unsigned char)text[i + 2] & 0x3F) << 6) | ((unsigned char)text[i + 3] & 0x3F);
      len = 4;
    } else {
      cp = 0x110000u + c;  // invalid byte: keep distinct from valid codepoints
      len = 1;
    }
    cps.push_back(cp);
    i += len;
  }

  uint32_t prev = 0;
  int streak = 0;
  for (uint32_t cp : cps) {
    if (streak > 0 && cp == prev) {
      if (++streak >= 4) return true;
    } else {
      prev = cp;
      streak = 1;
    }
  }

  for (size_t g = 2; g <= 4; ++g) {
    for (size_t start = 0; start + g <= cps.size(); ++start) {
      int reps = 1;
      size_t pos = start + g;
      while (pos + g <= cps.size() &&
             std::equal(cps.begin() + (long)start, cps.begin() + (long)(start + g),
                        cps.begin() + (long)pos)) {
        if (++reps >= 3) return true;
        pos += g;
      }
    }
  }
  return false;
}

bool has_unexpected_punct(const std::string& text) {
  static const char* const kPunct[] = {
      "，", "。", "！", "？", "；", "：", "、", ",", "!", "?", ";", ":", "\"",
      "“", "”", "‘", "’"};
  for (const char* p : kPunct)
    if (text.find(p) != std::string::npos) return true;
  return false;
}

std::string Lexicon::initials_of(std::string_view pinyin) {
  const SyllableTrie& t = trie();
  const size_t n = pinyin.size();
  if (n == 0) return {};
  std::vector<char> valid(n + 1, 0);
  valid[n] = 1;
  for (size_t i = n; i-- > 0;) {
    int node = 0;
    for (size_t j = i; j < n; ++j) {
      char ch = pinyin[j];
      if (ch < 'a' || ch > 'z') break;
      node = t.nodes[node].child[ch - 'a'];
      if (node < 0) break;
      if (t.nodes[node].term && valid[j + 1]) {
        valid[i] = 1;
        break;
      }
    }
  }
  if (!valid[0]) return std::string(pinyin);  // unsegmentable: return input as-is
  std::string inits;
  for (size_t i = 0; i < n;) {
    inits += pinyin[i];
    int node = 0;
    size_t best = i;
    for (size_t j = i; j < n; ++j) {
      char ch = pinyin[j];
      if (ch < 'a' || ch > 'z') break;
      node = t.nodes[node].child[ch - 'a'];
      if (node < 0) break;
      if (t.nodes[node].term && valid[j + 1]) best = j;  // longest valid syllable
    }
    i = best + 1;
  }
  return inits;
}

int Lexicon::count_syllables(const std::string& pinyin) const {
  const size_t n = pinyin.size();
  if (n == 0) return 0;
  for (unsigned char c : pinyin)
    if (c < 'a' || c > 'z') return 0;
  const SyllableTrie& t = trie();
  const int inf = (int)n + 1;
  std::vector<int> dp(n + 1, inf);
  dp[0] = 0;
  for (size_t i = 0; i < n; ++i) {
    if (dp[i] == inf) continue;
    int node = 0;
    for (size_t j = i; j < n; ++j) {
      node = t.nodes[node].child[pinyin[j] - 'a'];
      if (node < 0) break;
      if (t.nodes[node].term && dp[i] + 1 < dp[j + 1]) dp[j + 1] = dp[i] + 1;
    }
  }
  return dp[n] == inf ? 0 : dp[n];
}

bool Lexicon::load(const std::string& path, std::string* err) {
  if (err) err->clear();
  std::ifstream f(path, std::ios::binary);
  if (!f) return set_err(err, "cannot open " + path);
  f.seekg(0, std::ios::end);
  std::streamoff sz = f.tellg();
  f.seekg(0, std::ios::beg);

  std::string data;
  if (sz > 0) {
    data.resize((size_t)sz);
    f.read(data.data(), sz);
    if (!f) return set_err(err, "short read: " + path);
  }

  entries_.clear();
  jp_.clear();
  t9_idx_.clear();
  by_freq_.clear();
  entries_.reserve((size_t)std::count(data.begin(), data.end(), '\n'));

  size_t pos = 0;
  const size_t n = data.size();
  while (pos < n) {
    size_t nl = data.find('\n', pos);
    if (nl == std::string::npos) nl = n;
    size_t t1 = data.find('\t', pos);
    if (t1 == std::string::npos || t1 >= nl) { pos = nl + 1; continue; }
    size_t t2 = data.find('\t', t1 + 1);
    if (t2 == std::string::npos || t2 >= nl) { pos = nl + 1; continue; }
    if (t1 == pos || t2 == t1 + 1) { pos = nl + 1; continue; }  // skip empty fields
    size_t end = nl;
    if (end > t2 + 1 && data[end - 1] == '\r') --end;
    uint32_t freq = 0;
    for (size_t i = t2 + 1; i < end && data[i] >= '0' && data[i] <= '9'; ++i)
      freq = freq * 10 + (uint32_t)(data[i] - '0');
    entries_.push_back({std::string_view(data.data() + pos, t1 - pos),
                        std::string_view(data.data() + t1 + 1, t2 - t1 - 1), freq});
    pos = nl + 1;
  }

  std::sort(entries_.begin(), entries_.end(), [](const Entry& a, const Entry& b) {
    if (a.pinyin != b.pinyin) return a.pinyin < b.pinyin;
    return a.freq > b.freq;
  });

  jp_.reserve(entries_.size());
  for (uint32_t i = 0; i < (uint32_t)entries_.size(); ++i)
    jp_.emplace_back(pack_initials(initials_of(entries_[i].pinyin)), i);
  std::sort(jp_.begin(), jp_.end());

  // T9 index: sort entry idxs by (t9 key, freq desc) using a flat key buffer so
  // the sort never allocates; the buffer is freed once sorted.
  std::string t9_keys;
  t9_keys.reserve(data.size());
  std::vector<size_t> t9_off(entries_.size() + 1, 0);
  for (size_t i = 0; i < entries_.size(); ++i) {
    t9_off[i] = t9_keys.size();
    for (char c : entries_[i].pinyin) t9_keys += pinyin_char_to_t9(c);
  }
  t9_off[entries_.size()] = t9_keys.size();
  auto t9_view = [&](uint32_t i) {
    return std::string_view(t9_keys.data() + t9_off[i], t9_off[i + 1] - t9_off[i]);
  };
  auto better = [&](uint32_t a, uint32_t b) {
    if (entries_[a].freq != entries_[b].freq) return entries_[a].freq > entries_[b].freq;
    if (entries_[a].word != entries_[b].word) return entries_[a].word < entries_[b].word;
    return a < b;
  };
  t9_idx_.resize(entries_.size());
  std::iota(t9_idx_.begin(), t9_idx_.end(), 0u);
  std::sort(t9_idx_.begin(), t9_idx_.end(), [&](uint32_t a, uint32_t b) {
    std::string_view ka = t9_view(a), kb = t9_view(b);
    if (ka != kb) return ka < kb;
    return better(a, b);
  });

  {
    std::vector<std::pair<uint32_t, uint32_t>> f(entries_.size());  // (freq, idx)
    for (uint32_t i = 0; i < (uint32_t)entries_.size(); ++i) f[i] = {entries_[i].freq, i};
    std::sort(f.begin(), f.end(), [](const auto& a, const auto& b) {
      if (a.first != b.first) return a.first > b.first;
      return a.second < b.second;
    });
    by_freq_.resize(f.size());
    for (size_t i = 0; i < f.size(); ++i) by_freq_[i] = f[i].second;
  }

  buf_ = std::move(data);  // views stay valid: move does not reallocate
  return true;
}

std::vector<Candidate> Lexicon::top_by_freq(std::vector<uint32_t> idxs, int top_k) const {
  if (top_k <= 0 || idxs.empty()) return {};
  auto by_freq = [&](uint32_t a, uint32_t b) {
    if (entries_[a].freq != entries_[b].freq) return entries_[a].freq > entries_[b].freq;
    return entries_[a].word < entries_[b].word;
  };
  if (top_k < (int)idxs.size())
    std::partial_sort(idxs.begin(), idxs.begin() + top_k, idxs.end(), by_freq);
  else
    std::sort(idxs.begin(), idxs.end(), by_freq);
  std::vector<Candidate> out;
  out.reserve(std::min((size_t)top_k, idxs.size()));
  for (size_t i = 0; i < idxs.size() && (int)i < top_k; ++i)
    out.push_back(Candidate{std::string(entries_[idxs[i]].word), (double)entries_[idxs[i]].freq,
                            "lexicon"});
  return out;
}

std::vector<Candidate> Lexicon::lookup_exact(const std::string& pinyin, int top_k) const {
  std::vector<uint32_t> idxs;
  std::string_view p(pinyin);
  auto it = std::lower_bound(entries_.begin(), entries_.end(), p,
                             [](const Entry& e, std::string_view key) { return e.pinyin < key; });
  for (; it != entries_.end() && it->pinyin == p; ++it)
    idxs.push_back((uint32_t)(it - entries_.begin()));
  return top_by_freq(std::move(idxs), top_k);
}

std::vector<Candidate> Lexicon::lookup_prefix(const std::string& prefix, int top_k) const {
  std::vector<uint32_t> idxs;
  std::string_view p(prefix);
  auto it = std::lower_bound(entries_.begin(), entries_.end(), p,
                             [](const Entry& e, std::string_view key) { return e.pinyin < key; });
  for (; it != entries_.end() && it->pinyin.size() >= p.size() &&
         it->pinyin.compare(0, p.size(), p) == 0;
       ++it) {
    if (it->pinyin.size() == p.size()) continue;  // completions only, not the exact match
    idxs.push_back((uint32_t)(it - entries_.begin()));
  }
  return top_by_freq(std::move(idxs), top_k);
}

std::vector<Candidate> Lexicon::lookup_jianpin(const std::string& pinyin_or_initials,
                                               int top_k) const {
  uint64_t key = pack_initials(initials_of(pinyin_or_initials));
  std::vector<uint32_t> idxs;
  auto by_key = [](const std::pair<uint64_t, uint32_t>& e, uint64_t k) { return e.first < k; };
  auto lo = std::lower_bound(jp_.begin(), jp_.end(), key, by_key);
  auto hi = std::lower_bound(jp_.begin(), jp_.end(), key + 1, by_key);
  for (auto it = lo; it != hi; ++it) idxs.push_back(it->second);
  return top_by_freq(std::move(idxs), top_k);
}

char Lexicon::pinyin_char_to_t9(char c) {
  if (c >= 'a' && c <= 'c') return '2';
  if (c >= 'd' && c <= 'f') return '3';
  if (c >= 'g' && c <= 'i') return '4';
  if (c >= 'j' && c <= 'l') return '5';
  if (c >= 'm' && c <= 'o') return '6';
  if (c >= 'p' && c <= 's') return '7';
  if (c >= 't' && c <= 'v') return '8';
  if (c >= 'w' && c <= 'z') return '9';
  return c;
}

std::string Lexicon::to_t9_digits(const std::string& pinyin) {
  std::string out;
  out.reserve(pinyin.size());
  for (char c : pinyin) out += pinyin_char_to_t9(c);
  return out;
}

void Lexicon::t9_exact_range(const std::string& digits, size_t* lo, size_t* hi) const {
  *lo = first_true(t9_idx_, [&](uint32_t ei) {
    return cmp_t9_key(entries_[ei].pinyin, digits) >= 0;
  });
  *hi = first_true(t9_idx_, [&](uint32_t ei) {
    return cmp_t9_key(entries_[ei].pinyin, digits) > 0;
  });
}

std::vector<Candidate> Lexicon::lookup_t9(const std::string& digits, int top_k) const {
  std::vector<Candidate> out;
  if (top_k <= 0 || digits.empty() || t9_idx_.empty()) return out;
  auto dup_text = [&out](std::string_view word) {
    for (const auto& c : out)
      if (std::string_view(c.text) == word) return true;
    return false;
  };
  size_t lo = 0, hi = 0;
  t9_exact_range(digits, &lo, &hi);
  for (size_t i = lo; i < hi && (int)out.size() < top_k; ++i) {
    const Entry& e = entries_[t9_idx_[i]];
    if (!dup_text(e.word))
      out.push_back(Candidate{std::string(e.word), (double)e.freq, "lexicon"});
  }
  if ((int)out.size() >= top_k) return out;

  std::string next = digits;
  next.back() = (char)(next.back() + 1);
  size_t pref_end = first_true(t9_idx_, [&](uint32_t ei) {
    return cmp_t9_key(entries_[ei].pinyin, next) >= 0;
  });
  const size_t range = pref_end - hi;
  if (range == 0) return out;

  constexpr size_t kPrefixRangeScanMax = 4096;
  if (range > kPrefixRangeScanMax && range * 20 >= t9_idx_.size() && !by_freq_.empty()) {
    // Dense prefix: walking global freq order finds the top remaining hits fast.
    // shortcut: capped scan; falls back to the key-range scan below if exhausted.
    size_t scanned = 0;
    for (uint32_t ei : by_freq_) {
      if ((int)out.size() >= top_k || scanned++ >= 500000) break;
      const Entry& e = entries_[ei];
      if (!t9_has_prefix(e.pinyin, digits) || dup_text(e.word)) continue;
      out.push_back(Candidate{std::string(e.word), (double)e.freq, "lexicon"});
    }
    if ((int)out.size() >= top_k) return out;
  }

  std::vector<uint32_t> idxs;
  idxs.reserve(range);
  for (size_t i = hi; i < pref_end; ++i) idxs.push_back(t9_idx_[i]);
  auto pre = top_by_freq(std::move(idxs), top_k - (int)out.size());
  for (auto& c : pre) {
    if ((int)out.size() >= top_k) break;
    if (dup_text(c.text)) continue;
    out.push_back(std::move(c));
  }
  return out;
}

std::vector<std::string> Lexicon::t9_pinyin_candidates(const std::string& digits,
                                                       int max_n) const {
  std::vector<std::string> out;
  if (max_n <= 0 || digits.empty() || t9_idx_.empty()) return out;
  size_t lo = 0, hi = 0;
  t9_exact_range(digits, &lo, &hi);
  for (size_t i = lo; i < hi && (int)out.size() < max_n; ++i) {
    std::string_view py = entries_[t9_idx_[i]].pinyin;
    bool dup = false;
    for (const auto& s : out)
      if (std::string_view(s) == py) {
        dup = true;
        break;
      }
    if (!dup) out.emplace_back(py);
  }
  return out;
}

bool Lexicon::compose_sentence(const std::string& pinyin, Candidate* out) const {
  if (!is_unspaced_quanpin(pinyin)) return false;
  const SyllableTrie& t = trie();
  const int n = (int)pinyin.size();

  std::vector<std::vector<int>> syl_ends((size_t)n + 1);
  for (int i = 0; i < n; ++i) {
    int node = 0;
    for (int j = i; j < n && j < i + 6; ++j) {
      node = t.nodes[node].child[pinyin[(size_t)j] - 'a'];
      if (node < 0) break;
      if (t.nodes[node].term) syl_ends[(size_t)i].push_back(j + 1);
    }
  }

  std::vector<char> reachable((size_t)n + 1, 0);
  reachable[0] = 1;
  for (int i = 0; i < n; ++i)
    if (reachable[(size_t)i])
      for (int j : syl_ends[(size_t)i]) reachable[(size_t)j] = 1;
  const bool full_ok = reachable[(size_t)n] != 0;

  // Raw single-char frequencies reach ~1e7; the log normalization puts each word
  // on a log-probability-like scale and the small boundary penalty favors
  // multi-char words over chains of single chars.
  constexpr double kLogFreqNorm = 18.0;
  constexpr double kBoundaryPenalty = 1.0;
  constexpr double kNegInf = -1e300;
  auto word_score = [&](uint32_t freq) {
    return std::log((double)freq + 1.0) - kLogFreqNorm - kBoundaryPenalty;
  };
  auto find_exact = [&](std::string_view key) -> int {
    auto it = std::lower_bound(entries_.begin(), entries_.end(), key,
                               [](const Entry& e, std::string_view k) { return e.pinyin < k; });
    if (it == entries_.end() || it->pinyin != key) return -1;
    return (int)(it - entries_.begin());
  };

  std::vector<double> dp((size_t)n + 1, kNegInf);
  std::vector<int> prev_pos((size_t)n + 1, -1), prev_entry((size_t)n + 1, -1);
  dp[0] = 0.0;
  std::vector<int> mark((size_t)n + 1, 0);
  int gen = 0;

  for (int i = 0; i < n; ++i) {
    if (dp[(size_t)i] <= kNegInf / 2) continue;
    ++gen;
    mark[(size_t)i] = gen;
    std::vector<int> frontier{(int)i}, next, ends;
    for (int depth = 0; depth <= 5 && !frontier.empty(); ++depth) {
      if (!full_ok) {
        for (int pos : frontier) {
          if (pos >= n) continue;
          int node = 0;
          bool prefix_ok = true;
          for (int k = pos; k < n; ++k) {
            node = t.nodes[node].child[pinyin[(size_t)k] - 'a'];
            if (node < 0) {
              prefix_ok = false;
              break;
            }
          }
          if (!prefix_ok) continue;
          std::vector<std::string> completions;
          std::string suffix;
          collect_syllable_completions(t, node, suffix, &completions);
          for (const auto& cs : completions) {
            int idx = find_exact(pinyin.substr((size_t)i) + cs);
            if (idx < 0) continue;
            double sc = dp[(size_t)i] + word_score(entries_[(size_t)idx].freq);
            if (sc > dp[(size_t)n]) {
              dp[(size_t)n] = sc;
              prev_pos[(size_t)n] = i;
              prev_entry[(size_t)n] = idx;
            }
          }
        }
      }
      next.clear();
      for (int pos : frontier) {
        for (int j : syl_ends[(size_t)pos]) {
          if (mark[(size_t)j] == gen) continue;
          mark[(size_t)j] = gen;
          ends.push_back(j);
          next.push_back(j);
        }
      }
      frontier.swap(next);
    }
    for (int j : ends) {
      std::string_view sub(pinyin.data() + i, (size_t)(j - i));
      int idx = find_exact(sub);
      if (idx < 0) continue;
      double sc = dp[(size_t)i] + word_score(entries_[(size_t)idx].freq);
      if (sc > dp[(size_t)j]) {
        dp[(size_t)j] = sc;
        prev_pos[(size_t)j] = i;
        prev_entry[(size_t)j] = idx;
      }
    }
  }

  if (dp[(size_t)n] <= kNegInf / 2) return false;
  std::string text;
  for (int j = n; j > 0; j = prev_pos[(size_t)j]) {
    int p = prev_pos[(size_t)j];
    if (p < 0) return false;
    text.insert(0, entries_[(size_t)prev_entry[(size_t)j]].word);
  }
  out->text = std::move(text);
  out->score = std::exp(dp[(size_t)n]);
  out->source = "lexicon";
  return true;
}

std::vector<Candidate> Lexicon::lookup(const std::string& pinyin, int top_k) const {
  std::vector<Candidate> out = lookup_exact(pinyin, top_k);
  if ((int)out.size() < top_k) {
    auto pre = lookup_prefix(pinyin, top_k - (int)out.size());
    out.insert(out.end(), pre.begin(), pre.end());
  }
  if ((int)out.size() < top_k && is_unspaced_quanpin(pinyin)) {
    Candidate composed;
    if (compose_sentence(pinyin, &composed)) {
      bool dup = false;
      for (const auto& c : out)
        if (c.text == composed.text) {
          dup = true;
          break;
        }
      if (!dup) out.push_back(std::move(composed));
    }
  }
  std::stable_sort(out.begin(), out.end(),
                   [](const Candidate& a, const Candidate& b) { return a.score > b.score; });
  return out;
}

// ---------------------------------------------------------------------------
// UserDict
// ---------------------------------------------------------------------------

std::string default_user_dict_path() {
  if (const char* x = std::getenv("XDG_DATA_HOME"); x && *x)
    return std::string(x) + "/objectforest/user_dict.db";
  if (const char* h = std::getenv("HOME"); h && *h)
    return std::string(h) + "/.local/share/objectforest/user_dict.db";
  return "objectforest_user_dict.db";  // shortcut: no HOME set
}

UserDict::~UserDict() {
  if (db_) sqlite3_close(db_);
}

bool UserDict::open(std::string* err) {
  if (db_) return true;
  std::filesystem::path parent = std::filesystem::path(path_).parent_path();
  if (!parent.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(parent, ec);
  }
  int rc = sqlite3_open(path_.c_str(), &db_);
  if (rc != SQLITE_OK) {
    std::string msg = db_ ? sqlite3_errmsg(db_) : "sqlite3_open failed";
    if (db_) sqlite3_close(db_);
    db_ = nullptr;
    return set_err(err, msg);
  }
  const char* kSchema =
      "CREATE TABLE IF NOT EXISTS user_words("
      " pinyin TEXT NOT NULL,"
      " word TEXT NOT NULL,"
      " count INTEGER NOT NULL DEFAULT 0,"
      " last_used INTEGER NOT NULL DEFAULT 0,"
      " PRIMARY KEY(pinyin, word));";
  char* emsg = nullptr;
  rc = sqlite3_exec(db_, kSchema, nullptr, nullptr, &emsg);
  if (rc != SQLITE_OK) {
    std::string msg = emsg ? emsg : "schema exec failed";
    if (emsg) sqlite3_free(emsg);
    sqlite3_close(db_);
    db_ = nullptr;
    return set_err(err, msg);
  }
  return true;
}

bool UserDict::record_commit(const std::string& pinyin, const std::string& word,
                             std::string* err) {
  if (pinyin.empty() || word.empty()) return set_err(err, "empty pinyin or word");
  if (!open(err)) return false;
  const char* kUpsert =
      "INSERT INTO user_words(pinyin, word, count, last_used) VALUES(?1, ?2, 1, ?3)"
      " ON CONFLICT(pinyin, word) DO UPDATE SET count = count + 1, last_used = excluded.last_used;";
  sqlite3_stmt* st = nullptr;
  if (sqlite3_prepare_v2(db_, kUpsert, -1, &st, nullptr) != SQLITE_OK)
    return set_err(err, sqlite3_errmsg(db_));
  sqlite3_bind_text(st, 1, pinyin.data(), (int)pinyin.size(), SQLITE_TRANSIENT);
  sqlite3_bind_text(st, 2, word.data(), (int)word.size(), SQLITE_TRANSIENT);
  sqlite3_bind_int64(st, 3, (sqlite3_int64)std::time(nullptr));
  int rc = sqlite3_step(st);
  sqlite3_finalize(st);
  if (rc != SQLITE_DONE) return set_err(err, sqlite3_errmsg(db_));
  return true;
}

std::vector<Candidate> UserDict::query(const std::string& pinyin, int top_k) const {
  std::vector<Candidate> out;
  if (top_k <= 0 || !db_) return out;
  const char* kSelect = "SELECT word, count, last_used FROM user_words WHERE pinyin = ?1;";
  sqlite3_stmt* st = nullptr;
  if (sqlite3_prepare_v2(db_, kSelect, -1, &st, nullptr) != SQLITE_OK) return out;
  sqlite3_bind_text(st, 1, pinyin.data(), (int)pinyin.size(), SQLITE_TRANSIENT);

  double now = (double)std::time(nullptr);
  struct Row {
    double score;
    int64_t count;
    std::string word;
  };
  std::vector<Row> rows;
  while (sqlite3_step(st) == SQLITE_ROW) {
    const unsigned char* w = sqlite3_column_text(st, 0);
    int64_t count = sqlite3_column_int64(st, 1);
    int64_t last = sqlite3_column_int64(st, 2);
    double age_days = std::max(0.0, (now - (double)last) / kSecondsPerDay);
    rows.push_back({(double)count * std::pow(0.5, age_days / kHalfLifeDays), count,
                    std::string((const char*)w)});
  }
  sqlite3_finalize(st);

  std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
    if (a.score != b.score) return a.score > b.score;
    if (a.count != b.count) return a.count > b.count;
    return a.word < b.word;
  });
  for (size_t i = 0; i < rows.size() && (int)i < top_k; ++i)
    out.push_back(Candidate{rows[i].word, rows[i].score, "user"});
  return out;
}

}  // namespace of
