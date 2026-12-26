// JNI bridge for the ObjectForest Android IME: mirrors the daemon fusion
// pipeline (engine/src/main.cpp) in-process and adds T9 digit->pinyin expansion.
#include <jni.h>
#include <android/log.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "inference.hpp"
#include "lexicon.hpp"
#include "protocol.hpp"

#define OF_LOG_TAG "ObjectForestJNI"
#define OF_LOGI(...) __android_log_print(ANDROID_LOG_INFO, OF_LOG_TAG, __VA_ARGS__)
#define OF_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, OF_LOG_TAG, __VA_ARGS__)

namespace {

using of::Candidate;

struct Bridge {
  of::Lexicon lexicon;
  std::unique_ptr<of::UserDict> user_dict;
  of::InferenceEngine engine;
};

std::mutex g_mu;
Bridge* g_bridge = nullptr;

// ---------------------------------------------------------------------------
// UTF-16 (JNI) <-> UTF-8 helpers. Avoids NewStringUTF's modified-UTF-8 quirk
// and keeps 4-byte emoji / CJK strings intact in both directions.
// ---------------------------------------------------------------------------
std::string jstring_to_utf8(JNIEnv* env, jstring s) {
  if (!s) return {};
  const jsize n = env->GetStringLength(s);
  if (n <= 0) return {};
  const jchar* chars = env->GetStringChars(s, nullptr);
  if (!chars) return {};
  std::string out;
  out.reserve((size_t)n * 3);
  for (jsize i = 0; i < n; ++i) {
    uint32_t cp = chars[i];
    if (cp >= 0xD800 && cp <= 0xDBFF) {
      if (i + 1 < n && chars[i + 1] >= 0xDC00 && chars[i + 1] <= 0xDFFF) {
        cp = 0x10000u + ((cp - 0xD800u) << 10) + (chars[++i] - 0xDC00u);
      } else {
        cp = 0xFFFDu;
      }
    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
      cp = 0xFFFDu;
    }
    if (cp < 0x80u) {
      out += (char)cp;
    } else if (cp < 0x800u) {
      out += (char)(0xC0u | (cp >> 6));
      out += (char)(0x80u | (cp & 0x3Fu));
    } else if (cp < 0x10000u) {
      out += (char)(0xE0u | (cp >> 12));
      out += (char)(0x80u | ((cp >> 6) & 0x3Fu));
      out += (char)(0x80u | (cp & 0x3Fu));
    } else {
      out += (char)(0xF0u | (cp >> 18));
      out += (char)(0x80u | ((cp >> 12) & 0x3Fu));
      out += (char)(0x80u | ((cp >> 6) & 0x3Fu));
      out += (char)(0x80u | (cp & 0x3Fu));
    }
  }
  env->ReleaseStringChars(s, chars);
  return out;
}

jstring utf8_to_jstring(JNIEnv* env, const std::string& s) {
  std::vector<jchar> out;
  out.reserve(s.size());
  const size_t n = s.size();
  size_t i = 0;
  while (i < n) {
    const unsigned char c = (unsigned char)s[i];
    uint32_t cp = 0xFFFDu;
    size_t len = 1;
    if (c < 0x80u) {
      cp = c;
    } else if ((c & 0xE0u) == 0xC0u && i + 1 < n && ((unsigned char)s[i + 1] & 0xC0u) == 0x80u) {
      cp = ((uint32_t)(c & 0x1Fu) << 6) | ((unsigned char)s[i + 1] & 0x3Fu);
      len = 2;
      if (cp < 0x80u) cp = 0xFFFDu;
    } else if ((c & 0xF0u) == 0xE0u && i + 2 < n &&
               ((unsigned char)s[i + 1] & 0xC0u) == 0x80u &&
               ((unsigned char)s[i + 2] & 0xC0u) == 0x80u) {
      cp = ((uint32_t)(c & 0x0Fu) << 12) | (((unsigned char)s[i + 1] & 0x3Fu) << 6) |
           ((unsigned char)s[i + 2] & 0x3Fu);
      len = 3;
      if (cp < 0x800u) cp = 0xFFFDu;
    } else if ((c & 0xF8u) == 0xF0u && i + 3 < n &&
               ((unsigned char)s[i + 1] & 0xC0u) == 0x80u &&
               ((unsigned char)s[i + 2] & 0xC0u) == 0x80u &&
               ((unsigned char)s[i + 3] & 0xC0u) == 0x80u) {
      cp = ((uint32_t)(c & 0x07u) << 18) | (((unsigned char)s[i + 1] & 0x3Fu) << 12) |
           (((unsigned char)s[i + 2] & 0x3Fu) << 6) | ((unsigned char)s[i + 3] & 0x3Fu);
      len = 4;
      if (cp < 0x10000u || cp > 0x10FFFFu) cp = 0xFFFDu;
    }
    i += len;
    if (cp <= 0xFFFFu) {
      out.push_back((jchar)cp);
    } else {
      cp -= 0x10000u;
      out.push_back((jchar)(0xD800u + (cp >> 10)));
      out.push_back((jchar)(0xDC00u + (cp & 0x3FFu)));
    }
  }
  static const jchar kEmpty = 0;
  return env->NewString(out.empty() ? &kEmpty : out.data(), (jsize)out.size());
}

// ---------------------------------------------------------------------------
// Fusion pipeline (kept in sync with engine/src/main.cpp fuse()).
// ---------------------------------------------------------------------------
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
    if ((c & 0xC0u) != 0x80u) ++count;
  return count;
}

std::vector<Candidate> fuse(Bridge& b, const std::string& context, const std::string& pinyin,
                            int top_k) {
  auto norm_positive = [](std::vector<Candidate> v, double prio) {
    double m = 0.0;
    for (const auto& c : v) m = std::max(m, c.score);
    for (auto& c : v) c.score = (m > 0.0 ? c.score / m : 0.0) + prio;
    return v;
  };
  std::vector<Candidate> merged;
  auto add = [&merged](std::vector<Candidate>&& v) {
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

  if (b.user_dict) add(norm_positive(b.user_dict->query(pinyin, top_k), 4.0));

  auto lexicon = b.lexicon.lookup(pinyin, top_k);
  auto exact = b.lexicon.lookup_exact(pinyin, top_k);
  auto has_text = [](const std::vector<Candidate>& v, const std::string& text) {
    for (const auto& c : v)
      if (c.text == text) return true;
    return false;
  };

  // Cap neural top_k at 8: keeps beam cost flat when the frontend asks for 50.
  auto neural = b.engine.query(context, pinyin, std::min(top_k, 8));
  const bool pinyin_clean = is_pure_alnum(pinyin);
  // Syllable length-sanity guard: skip when pinyin is not clean Quanpin (n_syl == 0).
  const int n_syl = b.lexicon.count_syllables(pinyin);
  const size_t max_chars =
      n_syl > 0 ? (size_t)((!exact.empty() && n_syl <= 3) ? n_syl : n_syl + 1) : 0;
  std::vector<Candidate> neural_ok;
  neural_ok.reserve(neural.size());
  for (auto& c : neural) {
    if (!c.finished || of::has_repetition_loop(c.text)) continue;
    if (pinyin_clean && of::has_unexpected_punct(c.text)) continue;
    if (n_syl > 0 && utf8_len(c.text) > max_chars) continue;
    neural_ok.push_back(std::move(c));
  }
  double max_logp = -1e300;
  for (const auto& c : neural_ok) max_logp = std::max(max_logp, c.score);

  std::vector<Candidate> neural_consensus, neural_other;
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

  std::vector<Candidate> lex_exact, lex_other;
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
            [](const Candidate& a, const Candidate& b) { return a.score > b.score; });
  if ((int)merged.size() > top_k) merged.resize((size_t)top_k);
  return merged;
}

// ---------------------------------------------------------------------------
// T9 (9-key) digit sequence -> ranked Quanpin strings.
// Syllable table mirrors engine/src/lexicon.cpp kSyllables.
// ---------------------------------------------------------------------------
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

// a-c->2, d-f->3, g-i->4, j-l->5, m-o->6, p-s->7, t-v->8, w-z->9; others unchanged.
std::string t9_digits_of(const std::string& pinyin) {
  std::string out;
  out.reserve(pinyin.size());
  for (char c : pinyin) {
    if (c >= 'a' && c <= 'c') out += '2';
    else if (c >= 'd' && c <= 'f') out += '3';
    else if (c >= 'g' && c <= 'i') out += '4';
    else if (c >= 'j' && c <= 'l') out += '5';
    else if (c >= 'm' && c <= 'o') out += '6';
    else if (c >= 'p' && c <= 's') out += '7';
    else if (c >= 't' && c <= 'v') out += '8';
    else if (c >= 'w' && c <= 'z') out += '9';
    else out += c;
  }
  return out;
}

struct T9Syllable {
  std::string text;
  std::string code;
};

const std::vector<T9Syllable>& t9_syllables() {
  static const std::vector<T9Syllable> syls = [] {
    std::vector<T9Syllable> out;
    const char* p = kSyllables;
    while (*p) {
      while (*p == ' ') ++p;
      const char* e = p;
      while (*e && *e != ' ') ++e;
      if (e == p) break;
      std::string text(p, (size_t)(e - p));
      out.push_back({text, t9_digits_of(text)});
      p = e;
    }
    return out;
  }();
  return syls;
}

const std::array<std::vector<int>, 10>& t9_by_digit() {
  static const std::array<std::vector<int>, 10> idx = [] {
    std::array<std::vector<int>, 10> m;
    const auto& syls = t9_syllables();
    for (int i = 0; i < (int)syls.size(); ++i) {
      if (syls[i].code.empty()) continue;
      const char d = syls[i].code[0];
      if (d >= '2' && d <= '9') m[(size_t)(d - '0')].push_back(i);
    }
    return m;
  }();
  return idx;
}

double pinyin_freq(const of::Lexicon* lex, const std::string& py) {
  if (!lex || lex->size() == 0) return 0.0;
  auto ex = lex->lookup_exact(py, 1);
  if (!ex.empty()) return ex.front().score;
  auto pre = lex->lookup_prefix(py, 1);
  if (!pre.empty()) return pre.front().score;
  return 0.0;
}

std::string t9_pinyins_json(const std::string& digits) {
  if (digits.empty()) return "[]";
  for (char c : digits)
    if (c < '2' || c > '9') return "[]";
  // shortcut: cap digit run at 48; longer sequences are beyond phrase-length T9 use.
  if (digits.size() > 48) return "[]";

  const auto& syls = t9_syllables();
  const auto& by_digit = t9_by_digit();
  std::vector<std::pair<std::string, bool>> raw;  // (pinyin, is_full_segmentation)
  raw.reserve(256);
  std::unordered_set<std::string> seen;
  int budget = 3000;  // DFS node budget bounds ambiguous digit runs
  int full_count = 0, prefix_count = 0;
  std::string cur;

  auto dfs = [&](auto&& self, size_t pos) -> void {
    if (budget <= 0) return;
    if (pos == digits.size()) {
      if (full_count < 128) {
        if (seen.insert(cur).second) raw.emplace_back(cur, true);
        ++full_count;
      }
      return;
    }
    const char d = digits[pos];
    const auto& group = by_digit[(size_t)(d - '0')];
    const size_t rem = digits.size() - pos;
    // Prefix syllable: tail is a proper prefix of a longer syllable code.
    for (int idx : group) {
      const T9Syllable& s = syls[(size_t)idx];
      if (s.code.size() <= rem) continue;
      if (digits.compare(pos, rem, s.code, 0, rem) != 0) continue;
      if (--budget <= 0) return;
      if (prefix_count < 128) {
        std::string py = cur + s.text;
        if (seen.insert(py).second) raw.emplace_back(std::move(py), false);
        ++prefix_count;
      }
    }
    // Complete syllable: advance along the digit string.
    for (int idx : group) {
      const T9Syllable& s = syls[(size_t)idx];
      if (digits.compare(pos, s.code.size(), s.code) != 0) continue;
      if (--budget <= 0) return;
      const size_t before = cur.size();
      cur += s.text;
      self(self, pos + s.code.size());
      cur.resize(before);
      if (budget <= 0) return;
    }
  };
  dfs(dfs, 0);

  std::string resp;
  {
    std::lock_guard<std::mutex> lock(g_mu);
    const of::Lexicon* lex = g_bridge ? &g_bridge->lexicon : nullptr;
    struct Scored {
      const std::string* py;
      bool full;
      double score;
    };
    std::vector<Scored> scored;
    scored.reserve(raw.size());
    bool any_positive = false;
    for (const auto& entry : raw) {
      const double sc = pinyin_freq(lex, entry.first);
      if (sc > 0.0) any_positive = true;
      scored.push_back({&entry.first, entry.second, sc});
    }
    std::vector<Scored> out;
    out.reserve(scored.size());
    for (const auto& s : scored) {
      if (any_positive) {
        if (s.score > 0.0) out.push_back(s);
      } else if (s.full) {
        out.push_back(s);
      }
    }
    if (!any_positive && out.empty()) {
      // No lexicon hits and no complete segmentation: fall back to prefix candidates.
      out = scored;
    }
    std::sort(out.begin(), out.end(), [](const Scored& a, const Scored& b) {
      if (a.score != b.score) return a.score > b.score;
      if (a.full != b.full) return a.full > b.full;
      if (a.py->size() != b.py->size()) return a.py->size() < b.py->size();
      return *a.py < *b.py;
    });
    if (out.size() > 50) out.resize(50);
    std::vector<of::Json> arr;
    arr.reserve(out.size());
    for (const auto& s : out) arr.push_back(of::detail::jstr(*s.py));
    resp = of::json_dump(of::detail::jarr(std::move(arr)));
  }
  return resp;
}

}  // namespace

extern "C" JNIEXPORT jstring JNICALL Java_com_objectforest_ime_EngineBridge_nativeInit(
    JNIEnv* env, jobject /*thiz*/, jstring j_model, jstring j_lexicon, jstring j_user_db,
    jint threads) {
  const std::string model_path = jstring_to_utf8(env, j_model);
  const std::string lexicon_path = jstring_to_utf8(env, j_lexicon);
  const std::string user_db_path = jstring_to_utf8(env, j_user_db);
  int n_threads = (int)threads;
  if (n_threads <= 0) n_threads = 4;

  std::string error;
  bool model_loaded = false;
  size_t lexicon_entries = 0;
  bool ok = true;

  {
    std::lock_guard<std::mutex> lock(g_mu);
    delete g_bridge;
    g_bridge = nullptr;

    auto* b = new Bridge();
    if (!b->lexicon.load(lexicon_path, &error)) {
      OF_LOGE("lexicon load failed: %s", error.c_str());
      delete b;
      ok = false;
    } else {
      lexicon_entries = b->lexicon.size();
      b->user_dict = std::make_unique<of::UserDict>(user_db_path);
      std::string ud_err;
      if (!b->user_dict->open(&ud_err)) {
        OF_LOGE("user dict open failed (%s): %s", user_db_path.c_str(), ud_err.c_str());
        b->user_dict.reset();
        error = "user dict: " + ud_err;
      }
      if (!model_path.empty()) {
        std::string model_err;
        if (b->engine.load(model_path, 4, n_threads, &model_err)) {
          model_loaded = true;
        } else {
          OF_LOGE("model load failed: %s", model_err.c_str());
          if (error.empty()) error = "model: " + model_err;
          else error += "; model: " + model_err;
        }
      }
      g_bridge = b;
      OF_LOGI("init ok: lexicon=%zu model_loaded=%d threads=%d", lexicon_entries,
              model_loaded ? 1 : 0, n_threads);
    }
  }

  const std::string resp = of::json_dump(of::detail::jobj({
      {"ok", of::detail::jbool(ok)},
      {"model_loaded", of::detail::jbool(model_loaded)},
      {"lexicon_entries", of::detail::jnum((double)lexicon_entries)},
      {"error", of::detail::jstr(error)},
  }));
  return utf8_to_jstring(env, resp);
}

extern "C" JNIEXPORT jstring JNICALL Java_com_objectforest_ime_EngineBridge_nativeQuery(
    JNIEnv* env, jobject /*thiz*/, jstring j_context, jstring j_pinyin, jint j_top_k) {
  const std::string context = jstring_to_utf8(env, j_context);
  const std::string pinyin = jstring_to_utf8(env, j_pinyin);
  int top_k = (int)j_top_k;
  if (top_k <= 0) top_k = 5;
  if (top_k > 100) top_k = 100;

  std::string resp;
  {
    std::lock_guard<std::mutex> lock(g_mu);
    if (!g_bridge || pinyin.empty()) {
      resp = "[]";
    } else {
      auto cands = fuse(*g_bridge, context, pinyin, top_k);
      std::vector<of::Json> arr;
      arr.reserve(cands.size());
      for (const auto& c : cands) {
        arr.push_back(of::detail::jobj({
            {"text", of::detail::jstr(c.text)},
            {"score", of::detail::jnum(c.score)},
            {"source", of::detail::jstr(c.source)},
        }));
      }
      resp = of::json_dump(of::detail::jarr(std::move(arr)));
    }
  }
  return utf8_to_jstring(env, resp);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_objectforest_ime_EngineBridge_nativeQueryT9Pinyins(JNIEnv* env, jobject /*thiz*/,
                                                            jstring j_digits) {
  const std::string digits = jstring_to_utf8(env, j_digits);
  return utf8_to_jstring(env, t9_pinyins_json(digits));
}

extern "C" JNIEXPORT void JNICALL Java_com_objectforest_ime_EngineBridge_nativeCommit(
    JNIEnv* env, jobject /*thiz*/, jstring j_pinyin, jstring j_text) {
  const std::string pinyin = jstring_to_utf8(env, j_pinyin);
  const std::string text = jstring_to_utf8(env, j_text);
  if (pinyin.empty() || text.empty()) return;
  std::lock_guard<std::mutex> lock(g_mu);
  if (!g_bridge || !g_bridge->user_dict) return;
  std::string err;
  if (!g_bridge->user_dict->record_commit(pinyin, text, &err))
    OF_LOGE("record_commit failed: %s", err.c_str());
}

extern "C" JNIEXPORT void JNICALL Java_com_objectforest_ime_EngineBridge_nativeReset(
    JNIEnv* /*env*/, jobject /*thiz*/) {
  std::lock_guard<std::mutex> lock(g_mu);
  if (g_bridge) g_bridge->engine.reset();
}

extern "C" JNIEXPORT void JNICALL Java_com_objectforest_ime_EngineBridge_nativeRelease(
    JNIEnv* /*env*/, jobject /*thiz*/) {
  std::lock_guard<std::mutex> lock(g_mu);
  delete g_bridge;
  g_bridge = nullptr;
}
