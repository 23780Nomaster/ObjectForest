#include "lexicon.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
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
constexpr double kNegativePenalty = 2.0;

bool is_syllable(std::string_view s) {
  const SyllableTrie& t = trie();
  int node = 0;
  for (char ch : s) {
    if (ch < 'a' || ch > 'z') return false;
    node = t.nodes[node].child[ch - 'a'];
    if (node < 0) return false;
  }
  return t.nodes[node].term;
}

bool segment_syllables(const std::string& s, std::vector<std::string>* out) {
  const size_t n = s.size();
  if (n == 0) return false;
  for (unsigned char c : s)
    if (c < 'a' || c > 'z') return false;
  const SyllableTrie& t = trie();
  std::vector<char> can(n + 1, 0);
  can[n] = 1;
  for (size_t i = n; i-- > 0;) {
    int node = 0;
    for (size_t j = i; j < n; ++j) {
      node = t.nodes[node].child[s[j] - 'a'];
      if (node < 0) break;
      if (t.nodes[node].term && can[j + 1]) {
        can[i] = 1;
        break;
      }
    }
  }
  if (!can[0]) return false;
  out->clear();
  for (size_t i = 0; i < n;) {
    int node = 0;
    size_t best = i;
    for (size_t j = i; j < n; ++j) {
      node = t.nodes[node].child[s[j] - 'a'];
      if (node < 0) break;
      if (t.nodes[node].term && can[j + 1]) best = j + 1;
    }
    if (best == i) return false;
    out->emplace_back(s.substr(i, best - i));
    i = best;
  }
  return true;
}

size_t initial_length(const std::string& syl) {
  if (syl.size() >= 2 && (syl[0] == 'z' || syl[0] == 'c' || syl[0] == 's') && syl[1] == 'h')
    return 2;
  if (!syl.empty() && std::strchr("bpmfdtnlgkhjqxrzcsyw", syl[0])) return 1;
  return 0;
}

std::vector<std::string> syllable_variants(const std::string& syl, uint32_t flags) {
  const size_t ilen = initial_length(syl);
  const std::string init = syl.substr(0, ilen);
  const std::string final_s = syl.substr(ilen);
  std::vector<std::string> inits{init};
  std::vector<std::string> finals{final_s};
  auto add_unique = [](std::vector<std::string>* v, const char* s) {
    for (const auto& e : *v)
      if (e == s) return;
    v->emplace_back(s);
  };
  if (flags & kFuzzyZ_ZH) {
    if (init == "zh") add_unique(&inits, "z");
    else if (init == "z") add_unique(&inits, "zh");
  }
  if (flags & kFuzzyC_CH) {
    if (init == "ch") add_unique(&inits, "c");
    else if (init == "c") add_unique(&inits, "ch");
  }
  if (flags & kFuzzyS_SH) {
    if (init == "sh") add_unique(&inits, "s");
    else if (init == "s") add_unique(&inits, "sh");
  }
  if (flags & kFuzzyL_N) {
    if (init == "l") add_unique(&inits, "n");
    else if (init == "n") add_unique(&inits, "l");
  }
  if (flags & kFuzzyF_H) {
    if (init == "f") add_unique(&inits, "h");
    else if (init == "h") add_unique(&inits, "f");
  }
  if (flags & kFuzzyR_L) {
    if (init == "r") add_unique(&inits, "l");
    else if (init == "l") add_unique(&inits, "r");
  }
  if (flags & kFuzzyAN_ANG) {
    if (final_s == "an") add_unique(&finals, "ang");
    else if (final_s == "ang") add_unique(&finals, "an");
  }
  if (flags & kFuzzyEN_ENG) {
    if (final_s == "en") add_unique(&finals, "eng");
    else if (final_s == "eng") add_unique(&finals, "en");
  }
  if (flags & kFuzzyIN_ING) {
    if (final_s == "in") add_unique(&finals, "ing");
    else if (final_s == "ing") add_unique(&finals, "in");
  }
  if (flags & kFuzzyIAN_IANG) {
    if (final_s == "ian") add_unique(&finals, "iang");
    else if (final_s == "iang") add_unique(&finals, "ian");
  }
  if (flags & kFuzzyUAN_UANG) {
    if (final_s == "uan") add_unique(&finals, "uang");
    else if (final_s == "uang") add_unique(&finals, "uan");
  }
  std::vector<std::string> out;
  for (const auto& in : inits) {
    for (const auto& fin : finals) {
      std::string cand = in + fin;
      if (cand == syl || !is_syllable(cand)) continue;
      if (std::find(out.begin(), out.end(), cand) != out.end()) continue;
      out.push_back(std::move(cand));
    }
  }
  return out;
}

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

namespace {

size_t utf8_char_count(std::string_view s) {
  size_t n = 0;
  for (unsigned char c : s)
    if ((c & 0xC0) != 0x80) ++n;
  return n;
}

std::string_view first_utf8_char(std::string_view s) {
  if (s.empty()) return {};
  size_t i = 1;
  while (i < s.size() && (((unsigned char)s[i]) & 0xC0) == 0x80) ++i;
  return s.substr(0, i);
}

// Gentle 1.5x boost for ultra-common single characters so they lead single-syllable
// lookups without overriding multi-char words, neural consensus, or user habits.
constexpr double kUltraCommonBoost = 1.5;

bool is_ultra_common_char(std::string_view word) {
  static constexpr std::string_view kChars =
      "的一是不了在人有我他这个们中来上大为和国地到以说时要就出会可也你"
      "对生能而子那得于着下自之年过发后作里用道行所然家种事成方多经么去"
      "法学如都同现当没动面起看定天分还进好小部其些主样理心她本前开但因"
      "只从想实日军者意无力它与长把机十民第公此已工使情明性知全三又关点"
      "正业外将两高间由问很最重并物手应战向头文体政美相见被利什等产或新"
      "己制身果加西斯月话合回特代内信表化老给世位次度门任常先海通教儿原"
      "东声提立及比员解水名真论处走义各入几口认条平系气题活尔更别打女变"
      "四神总何电数安少报才结反受目太量再感建务做接必场件计管期市直德资"
      "命山金指克许统区保至队形社便空决治展马科司五基眼书非则听白却界达"
      "光放强即像难且权思王象完设式色路记南品住告类求据程北边死张该交规"
      "万取拉格望觉术领共确传师观清今切院让识带导争运笑飞风步改收根干造"
      "言联持组每济车亲极林服快办议往元英士证近失转夫令准布始怎呢存未远"
      "叫台单影具罗字爱击流备兵连调深商算质团集百需价花党华城石级整府离"
      "况亚请技速错累痛吃喝睡买卖找帮拿写读坐站跑唱玩怕忘懂";
  return word.size() == 3 && kChars.find(word) != std::string_view::npos;
}

double effective_freq(std::string_view word, uint32_t freq) {
  const double f = (double)freq;
  return is_ultra_common_char(word) ? f * kUltraCommonBoost : f;
}

bool is_trie_prefix(std::string_view s) {
  if (s.empty()) return false;
  const SyllableTrie& t = trie();
  int node = 0;
  for (char ch : s) {
    if (ch < 'a' || ch > 'z') return false;
    node = t.nodes[node].child[ch - 'a'];
    if (node < 0) return false;
  }
  return true;
}

bool split_apostrophe_segments(const std::string& s, std::vector<std::string>* segs) {
  segs->clear();
  std::string cur;
  for (unsigned char c : s) {
    if (c == '\'') {
      if (!cur.empty()) {
        segs->push_back(std::move(cur));
        cur.clear();
      }
    } else if (c >= 'a' && c <= 'z') {
      cur += (char)c;
    } else {
      return false;
    }
  }
  if (!cur.empty()) segs->push_back(std::move(cur));
  return !segs->empty();
}

}  // namespace

int Lexicon::approx_syllables(const std::string& pinyin) const {
  std::vector<std::string> segs;
  if (!split_apostrophe_segments(pinyin, &segs)) return 0;
  int total = 0;
  for (const auto& seg : segs) {
    int exact = count_syllables(seg);
    if (exact > 0) {
      total += exact;
      continue;
    }
    // Try longest segmentable prefix + trailing incomplete syllable prefix (e.g. "zhengtis" -> 2+1).
    bool matched = false;
    for (size_t k = seg.size(); k-- > 0;) {
      if (!is_trie_prefix(std::string_view(seg).substr(k))) continue;
      if (k == 0) {
        total += 1;
        matched = true;
        break;
      }
      int pre = count_syllables(seg.substr(0, k));
      if (pre > 0) {
        total += pre + 1;
        matched = true;
        break;
      }
    }
    if (matched) continue;
    // Pure Jianpin / consonant initials (e.g. "jttq", "zts", "shg"): count greedy initials.
    int init_cnt = 0;
    for (size_t i = 0; i < seg.size();) {
      if (i + 1 < seg.size() && (seg[i] == 'z' || seg[i] == 'c' || seg[i] == 's') &&
          seg[i + 1] == 'h') {
        i += 2;
      } else {
        i += 1;
      }
      ++init_cnt;
    }
    total += init_cnt;
  }
  return total;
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
    const double fa = effective_freq(entries_[a].word, entries_[a].freq);
    const double fb = effective_freq(entries_[b].word, entries_[b].freq);
    if (fa != fb) return fa > fb;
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
    std::vector<std::pair<double, uint32_t>> f(entries_.size());  // (freq, idx)
    for (uint32_t i = 0; i < (uint32_t)entries_.size(); ++i)
      f[i] = {effective_freq(entries_[i].word, entries_[i].freq), i};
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
    const double fa = effective_freq(entries_[a].word, entries_[a].freq);
    const double fb = effective_freq(entries_[b].word, entries_[b].freq);
    if (fa != fb) return fa > fb;
    return entries_[a].word < entries_[b].word;
  };
  if (top_k < (int)idxs.size())
    std::partial_sort(idxs.begin(), idxs.begin() + top_k, idxs.end(), by_freq);
  else
    std::sort(idxs.begin(), idxs.end(), by_freq);
  std::vector<Candidate> out;
  out.reserve(std::min((size_t)top_k, idxs.size()));
  for (size_t i = 0; i < idxs.size() && (int)i < top_k; ++i) {
    const Entry& e = entries_[idxs[i]];
    out.push_back(Candidate{std::string(e.word), effective_freq(e.word, e.freq), "lexicon"});
  }
  return out;
}

std::vector<Candidate> Lexicon::lookup_exact(const std::string& pinyin, int top_k) const {
  if (pinyin.find('\'') != std::string::npos) {
    std::vector<std::string> segs;
    if (!split_apostrophe_segments(pinyin, &segs)) return {};
    if (segs.size() == 1) return lookup_exact(segs[0], top_k);
    std::string joined;
    for (const auto& s : segs) joined += s;
    std::vector<Candidate> first_hits = lookup_exact(segs[0], 512);
    auto first_ok = [&](std::string_view word) {
      if (first_hits.empty()) return true;
      std::string_view fc = first_utf8_char(word);
      for (const auto& fh : first_hits)
        if (std::string_view(fh.text) == fc) return true;
      return false;
    };
    std::vector<uint32_t> idxs;
    std::string_view p(joined);
    auto it = std::lower_bound(entries_.begin(), entries_.end(), p,
                               [](const Entry& e, std::string_view key) { return e.pinyin < key; });
    for (; it != entries_.end() && it->pinyin == p; ++it) {
      if (utf8_char_count(it->word) < segs.size()) continue;
      if (!first_ok(it->word)) continue;
      idxs.push_back((uint32_t)(it - entries_.begin()));
    }
    return top_by_freq(std::move(idxs), top_k);
  }
  std::vector<uint32_t> idxs;
  std::string_view p(pinyin);
  auto it = std::lower_bound(entries_.begin(), entries_.end(), p,
                             [](const Entry& e, std::string_view key) { return e.pinyin < key; });
  for (; it != entries_.end() && it->pinyin == p; ++it)
    idxs.push_back((uint32_t)(it - entries_.begin()));
  return top_by_freq(std::move(idxs), top_k);
}

std::vector<Candidate> Lexicon::lookup_prefix(const std::string& prefix, int top_k) const {
  if (prefix.find('\'') != std::string::npos) {
    std::vector<std::string> segs;
    if (!split_apostrophe_segments(prefix, &segs)) return {};
    if (segs.size() == 1) return lookup_prefix(segs[0], top_k);
    std::string joined;
    for (const auto& s : segs) joined += s;
    std::vector<Candidate> first_hits = lookup_exact(segs[0], 512);
    auto first_ok = [&](std::string_view word) {
      if (first_hits.empty()) return true;
      std::string_view fc = first_utf8_char(word);
      for (const auto& fh : first_hits)
        if (std::string_view(fh.text) == fc) return true;
      return false;
    };
    auto raw = lookup_prefix(joined, top_k * 6);
    std::vector<Candidate> out;
    for (auto& c : raw) {
      if (utf8_char_count(c.text) < segs.size()) continue;
      if (!first_ok(c.text)) continue;
      out.push_back(std::move(c));
      if ((int)out.size() >= top_k) break;
    }
    return out;
  }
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

std::vector<std::string> Lexicon::expand_fuzzy(const std::string& pinyin,
                                               size_t max_variants) const {
  std::vector<std::string> out;
  if (max_variants == 0 || fuzzy_flags_ == kFuzzyNone) return out;
  std::string clean;
  clean.reserve(pinyin.size());
  for (char c : pinyin) {
    if (c == '\'') continue;
    if (c < 'a' || c > 'z') return out;
    clean += c;
  }
  std::vector<std::string> syls;
  if (!segment_syllables(clean, &syls)) return out;

  std::vector<std::vector<std::string>> options;
  options.reserve(syls.size());
  bool any_alt = false;
  for (const auto& syl : syls) {
    std::vector<std::string> alts = syllable_variants(syl, fuzzy_flags_);
    if (!alts.empty()) any_alt = true;
    alts.insert(alts.begin(), syl);
    options.push_back(std::move(alts));
  }
  if (!any_alt) return out;

  std::string cur;
  auto dfs = [&](auto&& self, size_t idx) -> void {
    if (out.size() >= max_variants) return;
    if (idx == options.size()) {
      if (cur != clean && std::find(out.begin(), out.end(), cur) == out.end())
        out.push_back(cur);
      return;
    }
    for (const auto& alt : options[idx]) {
      const size_t old = cur.size();
      cur += alt;
      self(self, idx + 1);
      cur.resize(old);
      if (out.size() >= max_variants) return;
    }
  };
  dfs(dfs, 0);
  return out;
}

std::vector<Candidate> Lexicon::lookup_fuzzy(const std::string& pinyin, int top_k) const {
  std::vector<Candidate> out;
  if (top_k <= 0) return out;
  constexpr double kFuzzyPenalty = 0.85;
  for (const auto& v : expand_fuzzy(pinyin)) {
    for (auto& c : lookup_exact(v, top_k)) {
      c.score *= kFuzzyPenalty;
      bool merged = false;
      for (auto& e : out) {
        if (e.text == c.text) {
          e.score = std::max(e.score, c.score);
          merged = true;
          break;
        }
      }
      if (!merged) out.push_back(std::move(c));
    }
  }
  std::stable_sort(out.begin(), out.end(), [](const Candidate& a, const Candidate& b) {
    if (a.score != b.score) return a.score > b.score;
    return a.text < b.text;
  });
  if ((int)out.size() > top_k) out.resize((size_t)top_k);
  return out;
}

std::vector<Candidate> Lexicon::lookup_typo(const std::string& pinyin, int top_k) const {
  std::vector<Candidate> out;
  if (top_k <= 0 || pinyin.size() < 3) return out;
  for (unsigned char c : pinyin)
    if (c < 'a' || c > 'z') return out;

  static const char* const kNeighbors[26] = {
      "qwsz" /*a*/,  "vghn" /*b*/,  "xdfv" /*c*/,  "serfcx" /*d*/,
      "wrsd" /*e*/,  "drtgvc" /*f*/, "ftyhbv" /*g*/, "gyujnb" /*h*/,
      "uojk" /*i*/,  "huiknm" /*j*/, "jiolm" /*k*/,  "kop" /*l*/,
      "njk" /*m*/,   "bhjm" /*n*/,  "ipkl" /*o*/,   "ol" /*p*/,
      "wa" /*q*/,    "etdf" /*r*/,  "awedzx" /*s*/, "ryfg" /*t*/,
      "yihj" /*u*/,  "cfgb" /*v*/,  "qeas" /*w*/,   "zsdc" /*x*/,
      "tugh" /*y*/,  "asx" /*z*/,
  };

  struct Variant {
    std::string py;
    double factor;
  };
  std::vector<Variant> variants;
  auto add = [&variants](std::string py, double factor) {
    for (const auto& v : variants)
      if (v.py == py) return;
    variants.push_back({std::move(py), factor});
  };
  for (size_t i = 0; i + 1 < pinyin.size(); ++i) {
    if (pinyin[i] == pinyin[i + 1]) continue;
    std::string v = pinyin;
    std::swap(v[i], v[i + 1]);
    add(std::move(v), 0.6);
  }
  for (size_t i = 0; i < pinyin.size(); ++i) {
    const char* ns = kNeighbors[(size_t)(pinyin[i] - 'a')];
    for (const char* p = ns; *p; ++p) {
      std::string v = pinyin;
      v[i] = *p;
      add(std::move(v), 0.45);
    }
  }
  for (const auto& v : variants) {
    for (auto& c : lookup_exact(v.py, top_k)) {
      c.score *= v.factor;
      bool found = false;
      for (auto& e : out) {
        if (e.text == c.text) {
          e.score = std::max(e.score, c.score);
          found = true;
          break;
        }
      }
      if (!found) out.push_back(std::move(c));
    }
  }
  std::stable_sort(out.begin(), out.end(), [](const Candidate& a, const Candidate& b) {
    if (a.score != b.score) return a.score > b.score;
    return a.text < b.text;
  });
  if ((int)out.size() > top_k) out.resize((size_t)top_k);
  return out;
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
      out.push_back(Candidate{std::string(e.word), effective_freq(e.word, e.freq), "lexicon"});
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
      out.push_back(Candidate{std::string(e.word), effective_freq(e.word, e.freq), "lexicon"});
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

std::vector<Candidate> Lexicon::lookup_partial_prefixes(const std::string& pinyin,
                                                        int top_k) const {
  std::vector<Candidate> out;
  if (top_k <= 0 || pinyin.size() < 2) return out;

  // Map clean alpha positions back to raw `pinyin` indices (handling `'`).
  std::string clean;
  std::vector<int> raw_end;  // raw index after i-th clean char (including trailing `'`)
  clean.reserve(pinyin.size());
  raw_end.reserve(pinyin.size() + 1);
  raw_end.push_back(0);
  std::vector<char> forced_boundary(pinyin.size() + 1, 0);
  for (size_t i = 0; i < pinyin.size(); ++i) {
    unsigned char c = (unsigned char)pinyin[i];
    if (c == '\'') {
      forced_boundary[clean.size()] = 1;
      if (!raw_end.empty()) raw_end.back() = (int)(i + 1);
    } else if (c >= 'a' && c <= 'z') {
      clean += (char)c;
      raw_end.push_back((int)(i + 1));
    } else {
      return out;
    }
  }
  const size_t n = clean.size();
  if (n < 2) return out;

  // Find longest prefix `best_end` of `clean` that segments cleanly into syllables,
  // such that `clean[best_end..]` is empty or a valid syllable prefix (or start of initials).
  const SyllableTrie& t = trie();
  const int inf = (int)n + 1;
  std::vector<int> dp_fwd(n + 1, inf);
  dp_fwd[0] = 0;
  for (size_t i = 0; i < n; ++i) {
    if (dp_fwd[i] == inf) continue;
    int node = 0;
    for (size_t j = i; j < n; ++j) {
      if (j > i && forced_boundary[j]) break;  // cannot cross explicit `'` inside one syllable
      node = t.nodes[node].child[clean[j] - 'a'];
      if (node < 0) break;
      if (t.nodes[node].term && dp_fwd[i] + 1 < dp_fwd[j + 1]) dp_fwd[j + 1] = dp_fwd[i] + 1;
    }
  }

  size_t best_end = 0;
  for (size_t k = n; k >= 1; --k) {
    if (dp_fwd[k] == inf) continue;
    if (k == n || is_trie_prefix(std::string_view(clean).substr(k)) ||
        t.nodes[0].child[clean[k] - 'a'] >= 0) {
      best_end = k;
      break;
    }
  }
  if (best_end == 0) return out;

  // Backward minimum-syllable distances up to `best_end` so we ONLY offer splits
  // along optimal syllable boundaries (e.g. "jiaonan" -> "jiao" [4], never "ji" [2]).
  std::vector<int> dp_bwd(best_end + 1, inf);
  dp_bwd[best_end] = 0;
  for (size_t i = best_end; i-- > 0;) {
    int node = 0;
    for (size_t j = i; j < best_end; ++j) {
      if (j > i && forced_boundary[j]) break;
      node = t.nodes[node].child[clean[j] - 'a'];
      if (node < 0) break;
      if (t.nodes[node].term && dp_bwd[j + 1] != inf && dp_bwd[j + 1] + 1 < dp_bwd[i]) {
        dp_bwd[i] = dp_bwd[j + 1] + 1;
      }
    }
  }

  const int total_syls = dp_fwd[best_end];
  std::vector<size_t> cuts;  // clean lengths 0 < k < n on an optimal path
  for (size_t k = 1; k < n && k <= best_end; ++k) {
    if (dp_fwd[k] != inf && dp_bwd[k] != inf && dp_fwd[k] + dp_bwd[k] == total_syls) {
      cuts.push_back(k);
    }
  }
  if (cuts.empty()) return out;

  auto has_word = [&out](const std::string& w) {
    for (const auto& c : out)
      if (c.text == w) return true;
    return false;
  };

  // 1) Longest multi-syllable sub-phrases first (capped at 4 each so first-char list stays close).
  for (size_t idx = cuts.size(); idx-- > 0;) {
    size_t k = cuts[idx];
    if (dp_fwd[k] < 2) continue;
    int raw_len = raw_end[k];
    if (raw_len >= (int)pinyin.size()) continue;
    auto hits = lookup_exact(clean.substr(0, k), 4);
    for (auto& c : hits) {
      if ((int)out.size() >= top_k) return out;
      if (has_word(c.text)) continue;
      c.consumed = raw_len;
      out.push_back(std::move(c));
    }
  }

  // 2) First-syllable character fallback (longest valid 1st syllable first: e.g. "jiao" -> 交,叫,教...).
  for (size_t idx = cuts.size(); idx-- > 0;) {
    size_t k = cuts[idx];
    if (dp_fwd[k] != 1) continue;
    int raw_len = raw_end[k];
    if (raw_len >= (int)pinyin.size()) continue;
    auto hits = lookup_exact(clean.substr(0, k), top_k);
    for (auto& c : hits) {
      if ((int)out.size() >= top_k) return out;
      if (has_word(c.text)) continue;
      c.consumed = raw_len;
      out.push_back(std::move(c));
    }
  }
  return out;
}

std::vector<Candidate> Lexicon::lookup_t9_partial_prefixes(const std::string& digits,
                                                           int top_k) const {
  std::vector<Candidate> out;
  if (top_k <= 0 || digits.size() < 3 || t9_idx_.empty()) return out;
  for (char c : digits)
    if (c < '2' || c > '9') return out;

  struct Hit {
    std::string word;
    double score;
    int consumed;
  };
  std::vector<Hit> hits;
  const size_t max_len = std::min<size_t>(6, digits.size() - 1);
  for (size_t L = max_len; L >= 1; --L) {
    if (L == 1 && digits[0] != '2' && digits[0] != '3' && digits[0] != '6') continue;  // a/e/o only
    size_t lo = 0, hi = 0;
    t9_exact_range(digits.substr(0, L), &lo, &hi);
    int taken = 0;
    for (size_t i = lo; i < hi && taken < 16; ++i) {
      const Entry& e = entries_[t9_idx_[i]];
      if (utf8_char_count(e.word) != 1) continue;  // single-char first-syllable fallback
      // Slight preference for longer valid 1st syllable (e.g. 4-digit 'jiao' over 2-digit 'ji').
      double sc = effective_freq(e.word, e.freq) * (1.0 + 0.25 * (double)L);
      hits.push_back({std::string(e.word), sc, (int)L});
      ++taken;
    }
  }
  std::sort(hits.begin(), hits.end(),
            [](const Hit& a, const Hit& b) { return a.score > b.score; });
  for (auto& h : hits) {
    if ((int)out.size() >= top_k) break;
    bool dup = false;
    for (const auto& c : out)
      if (c.text == h.word) {
        dup = true;
        break;
      }
    if (!dup) out.push_back(Candidate{std::move(h.word), h.score, "lexicon", true, h.consumed});
  }
  return out;
}

std::string Lexicon::canonical_pinyin_for(const std::string& input,
                                          const std::string& word) const {
  if (input.empty() || word.empty()) return {};
  std::string clean;
  clean.reserve(input.size());
  bool all_digits = true;
  bool all_alpha = true;
  for (unsigned char c : input) {
    if (c == '\'') continue;
    clean += (char)c;
    if (c < '2' || c > '9') all_digits = false;
    if (c < 'a' || c > 'z') all_alpha = false;
  }
  if (clean.empty()) return {};

  if (all_digits && !t9_idx_.empty()) {
    size_t lo = 0, hi = 0;
    t9_exact_range(clean, &lo, &hi);
    for (size_t i = lo; i < hi; ++i) {
      if (entries_[t9_idx_[i]].word == word) return std::string(entries_[t9_idx_[i]].pinyin);
    }
    // Check T9 prefix range (e.g. user selected "整体上" while typing "94364847").
    std::string next = clean;
    next.back() = (char)(next.back() + 1);
    size_t pref_end = first_true(t9_idx_, [&](uint32_t ei) {
      return cmp_t9_key(entries_[ei].pinyin, next) >= 0;
    });
    uint32_t best_freq = 0;
    std::string_view best_py;
    for (size_t i = hi; i < pref_end; ++i) {
      const Entry& e = entries_[t9_idx_[i]];
      if (e.word == word && (best_py.empty() || e.freq > best_freq)) {
        best_freq = e.freq;
        best_py = e.pinyin;
      }
    }
    if (!best_py.empty()) return std::string(best_py);
    return {};  // unknown coined word on T9: caller stores raw digits in t9 column
  }

  if (all_alpha && !entries_.empty()) {
    std::string_view p(clean);
    auto it = std::lower_bound(entries_.begin(), entries_.end(), p,
                               [](const Entry& e, std::string_view k) { return e.pinyin < k; });
    // 1) Exact match in lexicon.
    auto ex_it = it;
    for (; ex_it != entries_.end() && ex_it->pinyin == p; ++ex_it) {
      if (ex_it->word == word) return clean;
    }
    // 2) Prefix completion match (e.g. typed "zhengtis" and selected "整体上" -> "zhengtishang").
    uint32_t best_freq = 0;
    std::string_view best_py;
    for (auto pre_it = ex_it;
         pre_it != entries_.end() && pre_it->pinyin.size() > p.size() &&
         pre_it->pinyin.compare(0, p.size(), p) == 0;
         ++pre_it) {
      if (pre_it->word == word && (best_py.empty() || pre_it->freq > best_freq)) {
        best_freq = pre_it->freq;
        best_py = pre_it->pinyin;
      }
    }
    if (!best_py.empty()) return std::string(best_py);
    // 3) Jianpin match (e.g. typed "zts" and selected "整体上" -> "zhengtishang").
    uint64_t key = pack_initials(initials_of(clean));
    auto by_key = [](const std::pair<uint64_t, uint32_t>& e, uint64_t k) { return e.first < k; };
    auto lo = std::lower_bound(jp_.begin(), jp_.end(), key, by_key);
    auto hi = std::lower_bound(jp_.begin(), jp_.end(), key + 1, by_key);
    for (auto jit = lo; jit != hi; ++jit) {
      const Entry& e = entries_[jit->second];
      if (e.word == word && (best_py.empty() || e.freq > best_freq)) {
        best_freq = e.freq;
        best_py = e.pinyin;
      }
    }
    if (!best_py.empty()) return std::string(best_py);
  }
  return all_alpha ? clean : std::string();
}

// ---------------------------------------------------------------------------
// UserDict
// ---------------------------------------------------------------------------

namespace {

std::string strip_apostrophes(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s)
    if (c != '\'') out += c;
  return out;
}

std::string normalize_pinyin_key(const std::string& pinyin, const std::string& word,
                                 const Lexicon* lex) {
  std::string canon = lex ? lex->canonical_pinyin_for(pinyin, word) : std::string();
  if (!canon.empty()) return canon;
  return strip_apostrophes(pinyin);
}

}  // namespace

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
      " t9 TEXT NOT NULL DEFAULT '',"
      " initials TEXT NOT NULL DEFAULT '',"
      " pinned INTEGER NOT NULL DEFAULT 0,"
      " PRIMARY KEY(pinyin, word));"
      "CREATE TABLE IF NOT EXISTS user_neg("
      " pinyin TEXT NOT NULL,"
      " word TEXT NOT NULL,"
      " count INTEGER NOT NULL DEFAULT 0,"
      " last_ts INTEGER NOT NULL DEFAULT 0,"
      " PRIMARY KEY(pinyin, word));"
      "CREATE TABLE IF NOT EXISTS user_bigram("
      " prev_word TEXT NOT NULL,"
      " word TEXT NOT NULL,"
      " count INTEGER NOT NULL DEFAULT 0,"
      " last_ts INTEGER NOT NULL DEFAULT 0,"
      " PRIMARY KEY(prev_word, word));";
  char* emsg = nullptr;
  rc = sqlite3_exec(db_, kSchema, nullptr, &emsg, &emsg);
  if (rc != SQLITE_OK) {
    std::string msg = emsg ? emsg : "schema exec failed";
    if (emsg) sqlite3_free(emsg);
    sqlite3_close(db_);
    db_ = nullptr;
    return set_err(err, msg);
  }
  // Auto-migrate older DBs created before `t9`, `initials`, and `pinned` columns existed.
  sqlite3_exec(db_, "ALTER TABLE user_words ADD COLUMN t9 TEXT NOT NULL DEFAULT '';", nullptr,
               nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE user_words ADD COLUMN initials TEXT NOT NULL DEFAULT '';",
               nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "ALTER TABLE user_words ADD COLUMN pinned INTEGER NOT NULL DEFAULT 0;",
               nullptr, nullptr, nullptr);
  sqlite3_exec(db_, "CREATE INDEX IF NOT EXISTS idx_user_t9 ON user_words(t9);", nullptr, nullptr,
               nullptr);
  sqlite3_exec(db_, "CREATE INDEX IF NOT EXISTS idx_user_initials ON user_words(initials);",
               nullptr, nullptr, nullptr);

  // Backfill legacy rows where `t9` is still empty.
  sqlite3_stmt* st = nullptr;
  if (sqlite3_prepare_v2(db_, "SELECT pinyin, word FROM user_words WHERE t9 = '';", -1, &st,
                         nullptr) == SQLITE_OK) {
    std::vector<std::pair<std::string, std::string>> todo;
    while (sqlite3_step(st) == SQLITE_ROW) {
      const char* p = (const char*)sqlite3_column_text(st, 0);
      const char* w = (const char*)sqlite3_column_text(st, 1);
      if (p && w) todo.emplace_back(p, w);
    }
    sqlite3_finalize(st);
    if (!todo.empty()) {
      sqlite3_stmt* up = nullptr;
      if (sqlite3_prepare_v2(
              db_, "UPDATE user_words SET t9 = ?1, initials = ?2 WHERE pinyin = ?3 AND word = ?4;",
              -1, &up, nullptr) == SQLITE_OK) {
        for (const auto& kv : todo) {
          bool digits = !kv.first.empty() &&
                        std::all_of(kv.first.begin(), kv.first.end(),
                                    [](unsigned char c) { return c >= '2' && c <= '9'; });
          std::string t9 = digits ? kv.first : Lexicon::to_t9_digits(kv.first);
          std::string ini = digits ? std::string() : Lexicon::initials_of(kv.first);
          sqlite3_reset(up);
          sqlite3_bind_text(up, 1, t9.data(), (int)t9.size(), SQLITE_TRANSIENT);
          sqlite3_bind_text(up, 2, ini.data(), (int)ini.size(), SQLITE_TRANSIENT);
          sqlite3_bind_text(up, 3, kv.first.data(), (int)kv.first.size(), SQLITE_TRANSIENT);
          sqlite3_bind_text(up, 4, kv.second.data(), (int)kv.second.size(), SQLITE_TRANSIENT);
          sqlite3_step(up);
        }
        sqlite3_finalize(up);
      }
    }
  }
  return true;
}

bool UserDict::record_commit(const std::string& pinyin, const std::string& word, std::string* err,
                             const Lexicon* lex) {
  if (pinyin.empty() || word.empty()) return set_err(err, "empty pinyin or word");
  if (!open(err)) return false;

  std::string key_py = normalize_pinyin_key(pinyin, word, lex);
  if (key_py.empty()) return set_err(err, "empty normalized pinyin");

  bool is_digits = std::all_of(key_py.begin(), key_py.end(),
                               [](unsigned char c) { return c >= '2' && c <= '9'; });
  std::string t9_key = is_digits ? key_py : Lexicon::to_t9_digits(key_py);
  std::string inits = is_digits ? std::string() : Lexicon::initials_of(key_py);

  const char* kUpsert =
      "INSERT INTO user_words(pinyin, word, count, last_used, t9, initials)"
      " VALUES(?1, ?2, 1, ?3, ?4, ?5)"
      " ON CONFLICT(pinyin, word) DO UPDATE SET"
      " count = count + 1, last_used = excluded.last_used,"
      " t9 = CASE WHEN excluded.t9 != '' THEN excluded.t9 ELSE user_words.t9 END,"
      " initials = CASE WHEN excluded.initials != '' THEN excluded.initials ELSE user_words.initials END;";
  sqlite3_stmt* st = nullptr;
  if (sqlite3_prepare_v2(db_, kUpsert, -1, &st, nullptr) != SQLITE_OK)
    return set_err(err, sqlite3_errmsg(db_));
  sqlite3_bind_text(st, 1, key_py.data(), (int)key_py.size(), SQLITE_TRANSIENT);
  sqlite3_bind_text(st, 2, word.data(), (int)word.size(), SQLITE_TRANSIENT);
  sqlite3_bind_int64(st, 3, (sqlite3_int64)std::time(nullptr));
  sqlite3_bind_text(st, 4, t9_key.data(), (int)t9_key.size(), SQLITE_TRANSIENT);
  sqlite3_bind_text(st, 5, inits.data(), (int)inits.size(), SQLITE_TRANSIENT);
  int rc = sqlite3_step(st);
  sqlite3_finalize(st);
  if (rc != SQLITE_DONE) return set_err(err, sqlite3_errmsg(db_));
  return true;
}

std::vector<Candidate> UserDict::query(const std::string& pinyin, int top_k) const {
  std::vector<Candidate> out;
  if (top_k <= 0 || !db_) return out;
  std::string clean;
  clean.reserve(pinyin.size());
  int apos_segs = 1;
  bool prev_apos = true;
  for (char c : pinyin) {
    if (c == '\'') {
      prev_apos = true;
      continue;
    }
    if (!clean.empty() && prev_apos) ++apos_segs;
    prev_apos = false;
    clean += c;
  }
  if (clean.empty()) return out;

  const char* kSelect =
      "SELECT w.word, w.count, w.last_used, w.pinned, COALESCE(n.count, 0)"
      " FROM user_words w LEFT JOIN user_neg n"
      " ON n.pinyin = w.pinyin AND n.word = w.word"
      " WHERE w.pinyin = ?1;";
  sqlite3_stmt* st = nullptr;
  if (sqlite3_prepare_v2(db_, kSelect, -1, &st, nullptr) != SQLITE_OK) return out;
  sqlite3_bind_text(st, 1, clean.data(), (int)clean.size(), SQLITE_TRANSIENT);

  double now = (double)std::time(nullptr);
  struct Row {
    double score;
    int64_t count;
    std::string word;
  };
  std::vector<Row> rows;
  while (sqlite3_step(st) == SQLITE_ROW) {
    const unsigned char* w = sqlite3_column_text(st, 0);
    if (!w) continue;
    std::string word_str((const char*)w);
    if (apos_segs >= 2 && utf8_char_count(word_str) < (size_t)apos_segs) continue;
    int64_t count = sqlite3_column_int64(st, 1);
    int64_t last = sqlite3_column_int64(st, 2);
    int64_t pinned = sqlite3_column_int64(st, 3);
    int64_t neg = sqlite3_column_int64(st, 4);
    if (pinned == 0 && count < min_count_) continue;
    if (pinned == 0 && neg >= 2) continue;
    double age_days = std::max(0.0, (now - (double)last) / kSecondsPerDay);
    double sc = pinned != 0 ? (1000.0 + (double)count)
                            : (double)count * std::pow(0.5, age_days / half_life_days_);
    sc -= kNegativePenalty * (double)neg;
    rows.push_back({sc, count, std::move(word_str)});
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

void UserDict::query_smart(const std::string& input, int top_k, std::vector<Candidate>* exact_out,
                           std::vector<Candidate>* fuzzy_out) const {
  if (exact_out) exact_out->clear();
  if (fuzzy_out) fuzzy_out->clear();
  if (top_k <= 0 || !db_) return;

  std::string clean;
  clean.reserve(input.size());
  const bool has_apos = input.find('\'') != std::string::npos;
  for (char c : input)
    if (c != '\'') clean += c;
  if (clean.empty()) return;

  if (exact_out) *exact_out = query(input, top_k);
  if (!fuzzy_out || has_apos) return;

  double now = (double)std::time(nullptr);
  struct Row {
    double score;
    std::string word;
  };
  std::vector<Row> rows;
  auto push_row = [&rows, exact_out](const std::string& w, double sc) {
    if (exact_out) {
      for (const auto& e : *exact_out)
        if (e.text == w) return;
    }
    for (auto& r : rows) {
      if (r.word == w) {
        if (sc > r.score) r.score = sc;
        return;
      }
    }
    rows.push_back({sc, w});
  };

  // 1) Jianpin / initials match (e.g. "zts" -> "整体上").
  if (clean.size() >= 2) {
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(
            db_,
            "SELECT w.word, w.count, w.last_used, w.pinned, COALESCE(n.count, 0)"
            " FROM user_words w LEFT JOIN user_neg n"
            " ON n.pinyin = w.pinyin AND n.word = w.word WHERE w.initials = ?1;",
            -1, &st, nullptr) == SQLITE_OK) {
      sqlite3_bind_text(st, 1, clean.data(), (int)clean.size(), SQLITE_TRANSIENT);
      while (sqlite3_step(st) == SQLITE_ROW) {
        const char* w = (const char*)sqlite3_column_text(st, 0);
        int64_t count = sqlite3_column_int64(st, 1);
        int64_t last = sqlite3_column_int64(st, 2);
        int64_t pinned = sqlite3_column_int64(st, 3);
        int64_t neg = sqlite3_column_int64(st, 4);
        if (!w || (pinned == 0 && count < min_count_)) continue;
        if (pinned == 0 && neg >= 2) continue;
        double age_days = std::max(0.0, (now - (double)last) / kSecondsPerDay);
        double sc = pinned != 0 ? (900.0 + (double)count)
                                : (double)count * std::pow(0.5, age_days / half_life_days_) * 0.9;
        sc -= kNegativePenalty * (double)neg;
        push_row(w, sc);
      }
      sqlite3_finalize(st);
    }
  }

  // 2) Prefix match (e.g. "zhengtis" -> "整体上", active from 3+ chars).
  if (clean.size() >= 3) {
    std::string next = clean;
    next.back() = (char)(next.back() + 1);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
                           "SELECT w.pinyin, w.word, w.count, w.last_used, w.pinned,"
                           " COALESCE(n.count, 0) FROM user_words w"
                           " LEFT JOIN user_neg n ON n.pinyin = w.pinyin AND n.word = w.word"
                           " WHERE w.pinyin > ?1 AND w.pinyin < ?2;",
                           -1, &st, nullptr) == SQLITE_OK) {
      sqlite3_bind_text(st, 1, clean.data(), (int)clean.size(), SQLITE_TRANSIENT);
      sqlite3_bind_text(st, 2, next.data(), (int)next.size(), SQLITE_TRANSIENT);
      while (sqlite3_step(st) == SQLITE_ROW) {
        const char* py = (const char*)sqlite3_column_text(st, 0);
        const char* w = (const char*)sqlite3_column_text(st, 1);
        int64_t count = sqlite3_column_int64(st, 2);
        int64_t last = sqlite3_column_int64(st, 3);
        int64_t pinned = sqlite3_column_int64(st, 4);
        int64_t neg = sqlite3_column_int64(st, 5);
        if (!py || !w || (pinned == 0 && count < min_count_)) continue;
        if (pinned == 0 && neg >= 2) continue;
        size_t py_len = std::strlen(py);
        size_t extra = py_len > clean.size() ? py_len - clean.size() : 0;
        if (extra > 10) continue;  // don't pull 20-letter sentences from a 3-letter prefix
        double age_days = std::max(0.0, (now - (double)last) / kSecondsPerDay);
        double sc = pinned != 0 ? (950.0 + (double)count) * std::pow(0.98, (double)extra)
                                : (double)count * std::pow(0.5, age_days / half_life_days_) *
                                      std::pow(0.92, (double)extra);
        sc -= kNegativePenalty * (double)neg;
        push_row(w, sc);
      }
      sqlite3_finalize(st);
    }
  }

  std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
    if (a.score != b.score) return a.score > b.score;
    return a.word < b.word;
  });
  for (size_t i = 0; i < rows.size() && (int)i < top_k; ++i)
    fuzzy_out->push_back(Candidate{rows[i].word, rows[i].score, "user"});
}

void UserDict::query_t9(const std::string& digits, int top_k, std::vector<Candidate>* exact_out,
                        std::vector<Candidate>* prefix_out) const {
  if (exact_out) exact_out->clear();
  if (prefix_out) prefix_out->clear();
  if (top_k <= 0 || !db_ || digits.empty()) return;

  double now = (double)std::time(nullptr);
  struct Row {
    double score;
    std::string word;
  };

  if (exact_out) {
    std::vector<Row> ex_rows;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(
            db_,
            "SELECT w.word, w.count, w.last_used, w.pinned, COALESCE(n.count, 0)"
            " FROM user_words w LEFT JOIN user_neg n"
            " ON n.pinyin = w.pinyin AND n.word = w.word"
            " WHERE w.t9 = ?1 OR w.pinyin = ?1;",
            -1, &st, nullptr) == SQLITE_OK) {
      sqlite3_bind_text(st, 1, digits.data(), (int)digits.size(), SQLITE_TRANSIENT);
      while (sqlite3_step(st) == SQLITE_ROW) {
        const char* w = (const char*)sqlite3_column_text(st, 0);
        int64_t count = sqlite3_column_int64(st, 1);
        int64_t last = sqlite3_column_int64(st, 2);
        int64_t pinned = sqlite3_column_int64(st, 3);
        int64_t neg = sqlite3_column_int64(st, 4);
        if (!w || (pinned == 0 && count < min_count_)) continue;
        if (pinned == 0 && neg >= 2) continue;
        double age_days = std::max(0.0, (now - (double)last) / kSecondsPerDay);
        double sc = pinned != 0 ? (1000.0 + (double)count)
                                : (double)count * std::pow(0.5, age_days / half_life_days_);
        sc -= kNegativePenalty * (double)neg;
        bool found = false;
        for (auto& r : ex_rows)
          if (r.word == w) {
            r.score = std::max(r.score, sc);
            found = true;
            break;
          }
        if (!found) ex_rows.push_back({sc, w});
      }
      sqlite3_finalize(st);
    }
    std::sort(ex_rows.begin(), ex_rows.end(), [](const Row& a, const Row& b) {
      if (a.score != b.score) return a.score > b.score;
      return a.word < b.word;
    });
    for (size_t i = 0; i < ex_rows.size() && (int)i < top_k; ++i)
      exact_out->push_back(Candidate{ex_rows[i].word, ex_rows[i].score, "user"});
  }

  if (prefix_out && digits.size() >= 4) {
    std::string next = digits;
    next.back() = (char)(next.back() + 1);
    std::vector<Row> pre_rows;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
                           "SELECT w.t9, w.word, w.count, w.last_used, w.pinned,"
                           " COALESCE(n.count, 0) FROM user_words w"
                           " LEFT JOIN user_neg n ON n.pinyin = w.pinyin AND n.word = w.word"
                           " WHERE w.t9 > ?1 AND w.t9 < ?2;",
                           -1, &st, nullptr) == SQLITE_OK) {
      sqlite3_bind_text(st, 1, digits.data(), (int)digits.size(), SQLITE_TRANSIENT);
      sqlite3_bind_text(st, 2, next.data(), (int)next.size(), SQLITE_TRANSIENT);
      while (sqlite3_step(st) == SQLITE_ROW) {
        const char* t9 = (const char*)sqlite3_column_text(st, 0);
        const char* w = (const char*)sqlite3_column_text(st, 1);
        int64_t count = sqlite3_column_int64(st, 2);
        int64_t last = sqlite3_column_int64(st, 3);
        int64_t pinned = sqlite3_column_int64(st, 4);
        int64_t neg = sqlite3_column_int64(st, 5);
        if (!t9 || !w || (pinned == 0 && count < min_count_)) continue;
        if (pinned == 0 && neg >= 2) continue;
        if (exact_out) {
          bool in_ex = false;
          for (const auto& e : *exact_out)
            if (e.text == w) {
              in_ex = true;
              break;
            }
          if (in_ex) continue;
        }
        size_t t9_len = std::strlen(t9);
        size_t extra = t9_len > digits.size() ? t9_len - digits.size() : 0;
        if (extra > 10) continue;
        double age_days = std::max(0.0, (now - (double)last) / kSecondsPerDay);
        double sc = pinned != 0 ? (950.0 + (double)count) * std::pow(0.98, (double)extra)
                                : (double)count * std::pow(0.5, age_days / half_life_days_) *
                                      std::pow(0.92, (double)extra);
        sc -= kNegativePenalty * (double)neg;
        bool found = false;
        for (auto& r : pre_rows)
          if (r.word == w) {
            r.score = std::max(r.score, sc);
            found = true;
            break;
          }
        if (!found) pre_rows.push_back({sc, w});
      }
      sqlite3_finalize(st);
    }
    std::sort(pre_rows.begin(), pre_rows.end(), [](const Row& a, const Row& b) {
      if (a.score != b.score) return a.score > b.score;
      return a.word < b.word;
    });
    for (size_t i = 0; i < pre_rows.size() && (int)i < top_k; ++i)
      prefix_out->push_back(Candidate{pre_rows[i].word, pre_rows[i].score, "user"});
  }
}

void UserDict::set_memory_policy(double half_life_days, int min_count) {
  half_life_days_ = std::max(0.5, std::min(3650.0, half_life_days));
  min_count_ = std::max(1, std::min(20, min_count));
}

bool UserDict::pin_word(const std::string& pinyin, const std::string& word, bool pinned,
                        std::string* err, const Lexicon* lex) {
  if (pinyin.empty() || word.empty()) return set_err(err, "empty pinyin or word");
  if (!open(err)) return false;

  std::string key_py = normalize_pinyin_key(pinyin, word, lex);
  if (key_py.empty()) return set_err(err, "empty normalized pinyin");

  bool is_digits = std::all_of(key_py.begin(), key_py.end(),
                               [](unsigned char c) { return c >= '2' && c <= '9'; });
  std::string t9_key = is_digits ? key_py : Lexicon::to_t9_digits(key_py);
  std::string inits = is_digits ? std::string() : Lexicon::initials_of(key_py);

  const char* kUpsert =
      "INSERT INTO user_words(pinyin, word, count, last_used, t9, initials, pinned)"
      " VALUES(?1, ?2, 3, ?3, ?4, ?5, ?6)"
      " ON CONFLICT(pinyin, word) DO UPDATE SET"
      " count = MAX(user_words.count, 3), last_used = excluded.last_used,"
      " pinned = excluded.pinned,"
      " t9 = CASE WHEN excluded.t9 != '' THEN excluded.t9 ELSE user_words.t9 END,"
      " initials = CASE WHEN excluded.initials != '' THEN excluded.initials ELSE user_words.initials END;";
  sqlite3_stmt* st = nullptr;
  if (sqlite3_prepare_v2(db_, kUpsert, -1, &st, nullptr) != SQLITE_OK)
    return set_err(err, sqlite3_errmsg(db_));
  sqlite3_bind_text(st, 1, key_py.data(), (int)key_py.size(), SQLITE_TRANSIENT);
  sqlite3_bind_text(st, 2, word.data(), (int)word.size(), SQLITE_TRANSIENT);
  sqlite3_bind_int64(st, 3, (sqlite3_int64)std::time(nullptr));
  sqlite3_bind_text(st, 4, t9_key.data(), (int)t9_key.size(), SQLITE_TRANSIENT);
  sqlite3_bind_text(st, 5, inits.data(), (int)inits.size(), SQLITE_TRANSIENT);
  sqlite3_bind_int64(st, 6, pinned ? 1 : 0);
  int rc = sqlite3_step(st);
  sqlite3_finalize(st);
  if (rc != SQLITE_DONE) return set_err(err, sqlite3_errmsg(db_));
  if (pinned) {
    sqlite3_stmt* del = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM user_neg WHERE word = ?1;", -1, &del, nullptr) !=
        SQLITE_OK)
      return set_err(err, sqlite3_errmsg(db_));
    sqlite3_bind_text(del, 1, word.data(), (int)word.size(), SQLITE_TRANSIENT);
    int drc = sqlite3_step(del);
    sqlite3_finalize(del);
    if (drc != SQLITE_DONE) return set_err(err, sqlite3_errmsg(db_));
  }
  return true;
}

bool UserDict::record_negative(const std::string& pinyin, const std::string& word,
                               std::string* err, const Lexicon* lex) {
  if (pinyin.empty() || word.empty()) return set_err(err, "empty pinyin or word");
  if (!open(err)) return false;
  std::string key_py = normalize_pinyin_key(pinyin, word, lex);
  if (key_py.empty()) return set_err(err, "empty normalized pinyin");
  const char* kUpsert =
      "INSERT INTO user_neg(pinyin, word, count, last_ts) VALUES(?1, ?2, 1, ?3)"
      " ON CONFLICT(pinyin, word) DO UPDATE SET"
      " count = count + 1, last_ts = excluded.last_ts;";
  sqlite3_stmt* st = nullptr;
  if (sqlite3_prepare_v2(db_, kUpsert, -1, &st, nullptr) != SQLITE_OK)
    return set_err(err, sqlite3_errmsg(db_));
  sqlite3_bind_text(st, 1, key_py.data(), (int)key_py.size(), SQLITE_TRANSIENT);
  sqlite3_bind_text(st, 2, word.data(), (int)word.size(), SQLITE_TRANSIENT);
  sqlite3_bind_int64(st, 3, (sqlite3_int64)std::time(nullptr));
  int rc = sqlite3_step(st);
  sqlite3_finalize(st);
  if (rc != SQLITE_DONE) return set_err(err, sqlite3_errmsg(db_));
  return true;
}

int UserDict::negative_count(const std::string& pinyin, const std::string& word) const {
  if (!db_ || pinyin.empty() || word.empty()) return 0;
  std::string key_py = strip_apostrophes(pinyin);
  if (key_py.empty()) return 0;
  sqlite3_stmt* st = nullptr;
  if (sqlite3_prepare_v2(db_, "SELECT count FROM user_neg WHERE pinyin = ?1 AND word = ?2;", -1,
                         &st, nullptr) != SQLITE_OK)
    return 0;
  sqlite3_bind_text(st, 1, key_py.data(), (int)key_py.size(), SQLITE_TRANSIENT);
  sqlite3_bind_text(st, 2, word.data(), (int)word.size(), SQLITE_TRANSIENT);
  int out = 0;
  if (sqlite3_step(st) == SQLITE_ROW) out = (int)sqlite3_column_int64(st, 0);
  sqlite3_finalize(st);
  return out;
}

bool UserDict::record_bigram(const std::string& prev_word, const std::string& word,
                             std::string* err) {
  if (prev_word.empty() || word.empty()) return set_err(err, "empty bigram word");
  if (!open(err)) return false;
  const char* kUpsert =
      "INSERT INTO user_bigram(prev_word, word, count, last_ts) VALUES(?1, ?2, 1, ?3)"
      " ON CONFLICT(prev_word, word) DO UPDATE SET"
      " count = count + 1, last_ts = excluded.last_ts;";
  sqlite3_stmt* st = nullptr;
  if (sqlite3_prepare_v2(db_, kUpsert, -1, &st, nullptr) != SQLITE_OK)
    return set_err(err, sqlite3_errmsg(db_));
  sqlite3_bind_text(st, 1, prev_word.data(), (int)prev_word.size(), SQLITE_TRANSIENT);
  sqlite3_bind_text(st, 2, word.data(), (int)word.size(), SQLITE_TRANSIENT);
  sqlite3_bind_int64(st, 3, (sqlite3_int64)std::time(nullptr));
  int rc = sqlite3_step(st);
  sqlite3_finalize(st);
  if (rc != SQLITE_DONE) return set_err(err, sqlite3_errmsg(db_));
  return true;
}

std::vector<Candidate> UserDict::query_bigram(const std::string& prev_word, int top_k) const {
  std::vector<Candidate> out;
  if (top_k <= 0 || !db_ || prev_word.empty()) return out;
  sqlite3_stmt* st = nullptr;
  if (sqlite3_prepare_v2(
          db_, "SELECT word, count, last_ts FROM user_bigram WHERE prev_word = ?1;", -1, &st,
          nullptr) != SQLITE_OK)
    return out;
  sqlite3_bind_text(st, 1, prev_word.data(), (int)prev_word.size(), SQLITE_TRANSIENT);
  double now = (double)std::time(nullptr);
  struct Row {
    double score;
    int64_t count;
    std::string word;
  };
  std::vector<Row> rows;
  while (sqlite3_step(st) == SQLITE_ROW) {
    const unsigned char* w = sqlite3_column_text(st, 0);
    if (!w) continue;
    int64_t count = sqlite3_column_int64(st, 1);
    int64_t last = sqlite3_column_int64(st, 2);
    double age_days = std::max(0.0, (now - (double)last) / kSecondsPerDay);
    double sc = (double)count * std::pow(0.5, age_days / half_life_days_);
    rows.push_back({sc, count, std::string((const char*)w)});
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

bool UserDict::forget_word(const std::string& word, std::string* err) {
  if (word.empty()) return set_err(err, "empty word");
  if (!open(err)) return false;
  auto del = [&](const char* sql) -> bool {
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK)
      return set_err(err, sqlite3_errmsg(db_));
    sqlite3_bind_text(st, 1, word.data(), (int)word.size(), SQLITE_TRANSIENT);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) return set_err(err, sqlite3_errmsg(db_));
    return true;
  };
  return del("DELETE FROM user_words WHERE word = ?1;") &&
         del("DELETE FROM user_neg WHERE word = ?1;") &&
         del("DELETE FROM user_bigram WHERE prev_word = ?1 OR word = ?1;");
}

}  // namespace of
