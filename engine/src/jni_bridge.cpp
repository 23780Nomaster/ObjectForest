// Android JNI bridge for com.objectforest.ime.EngineBridge. Desktop builds
// compile this as an empty translation unit.
#if defined(__ANDROID__) && __has_include(<jni.h>)

#include <jni.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "followers.hpp"
#include "inference.hpp"
#include "lexicon.hpp"
#include "protocol.hpp"
#include "punc_habit.hpp"

namespace {

using of::Candidate;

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

size_t utf8_seq_len(const std::string& s, size_t i) {
  const unsigned char c = (unsigned char)s[i];
  size_t n = 1;
  if ((c & 0xE0) == 0xC0) n = 2;
  else if ((c & 0xF0) == 0xE0) n = 3;
  else if ((c & 0xF8) == 0xF0) n = 4;
  return i + n <= s.size() ? n : 1;
}

uint32_t decode_utf8_cp(const std::string& s, size_t i, size_t n) {
  const unsigned char* p = reinterpret_cast<const unsigned char*>(s.data() + i);
  if (n == 1) return p[0];
  if (n == 2) return ((uint32_t)(p[0] & 0x1F) << 6) | (uint32_t)(p[1] & 0x3F);
  if (n == 3)
    return ((uint32_t)(p[0] & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) |
           (uint32_t)(p[2] & 0x3F);
  return ((uint32_t)(p[0] & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) |
         ((uint32_t)(p[2] & 0x3F) << 6) | (uint32_t)(p[3] & 0x3F);
}

bool is_context_separator(uint32_t cp) {
  if (cp < 0x80) return std::isspace((int)cp) || std::ispunct((int)cp);
  if (cp >= 0x3000 && cp <= 0x303F) return true;  // CJK punctuation
  if (cp >= 0xFF01 && cp <= 0xFF0F) return true;  // fullwidth punctuation
  if (cp >= 0xFF1A && cp <= 0xFF20) return true;
  if (cp >= 0xFF3B && cp <= 0xFF40) return true;
  if (cp >= 0xFF5B && cp <= 0xFF65) return true;
  return false;
}

// Best-effort trailing word candidates from `context` for bigram memory:
// the last word run (up to 8 codepoints) plus its 1..4-codepoint suffixes.
std::vector<std::string> trailing_context_words(const std::string& context) {
  std::vector<size_t> starts;
  for (size_t i = 0; i < context.size();) {
    starts.push_back(i);
    i += utf8_seq_len(context, i);
  }
  size_t end = starts.size();
  while (end > 0) {
    const size_t st = starts[end - 1];
    if (!is_context_separator(decode_utf8_cp(context, st, utf8_seq_len(context, st)))) break;
    --end;
  }
  size_t begin = end;
  while (begin > 0) {
    const size_t st = starts[begin - 1];
    if (is_context_separator(decode_utf8_cp(context, st, utf8_seq_len(context, st)))) break;
    --begin;
  }
  std::vector<std::string> out;
  if (begin >= end) return out;
  auto slice = [&](size_t from_cp, size_t to_cp) {
    const size_t st = starts[from_cp];
    const size_t en = to_cp < starts.size() ? starts[to_cp] : context.size();
    return context.substr(st, en - st);
  };
  const size_t run_len = end - begin;
  if (run_len <= 8) out.push_back(slice(begin, end));
  const size_t max_suffix = std::min<size_t>(4, run_len > 0 ? run_len - 1 : 0);
  for (size_t len = max_suffix; len >= 1; --len) out.push_back(slice(end - len, end));
  return out;
}

std::string jstr_to_std(JNIEnv* env, jstring s) {
  if (!s) return {};
  const char* p = env->GetStringUTFChars(s, nullptr);
  std::string out = p ? p : "";
  if (p) env->ReleaseStringUTFChars(s, p);
  return out;
}

jstring std_to_jstr(JNIEnv* env, const std::string& s) {
  return env->NewStringUTF(s.c_str());
}

struct Bridge {
  of::Lexicon lexicon;
  of::UserDict user_dict;
  of::InferenceEngine engine;
  std::string last_committed_word;
  of::PunctuationHabit punc_habit;

  explicit Bridge(std::string db_path) : user_dict(std::move(db_path)) {}
};

std::mutex g_mu;
Bridge* g_bridge = nullptr;

// Mirrors main.cpp's fuse: user (4.0) > neural/lexicon consensus (3.0) > exact
// lexicon (2.0) > non-consensus neural (1.5, max 5) > other lexicon (0.0).
std::vector<Candidate> fuse_query(Bridge& b, const std::string& context, const std::string& input,
                                  bool is_t9, int top_k) {
  if (top_k <= 0) top_k = 5;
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
  auto has_text = [](const std::vector<Candidate>& v, const std::string& text) {
    for (const auto& c : v)
      if (c.text == text) return true;
    return false;
  };

  // Smart followers (dates, times, arithmetic) outrank ordinary candidates.
  add(of::match_followers(input));

  std::string neural_py = input;
  std::vector<Candidate> lexicon_cands, exact;
  std::vector<Candidate> fuzzy, typo, partial;
  if (is_t9) {
    std::vector<std::string> pinyins = b.lexicon.t9_pinyin_candidates(input, 8);
    neural_py = pinyins.empty() ? std::string() : pinyins.front();
    lexicon_cands = b.lexicon.lookup_t9(input, top_k);

    // shortcut: exact T9 hits come from the top 64 matching pinyins only;
    // enough to cover the freq leaders without enumerating every pinyin.
    std::vector<std::string> all_py = b.lexicon.t9_pinyin_candidates(input, 64);
    std::vector<Candidate> raw;
    for (const auto& py : all_py) {
      auto v = b.lexicon.lookup_exact(py, top_k);
      raw.insert(raw.end(), v.begin(), v.end());
    }
    std::sort(raw.begin(), raw.end(), [](const Candidate& a, const Candidate& b) {
      if (a.score != b.score) return a.score > b.score;
      return a.text < b.text;
    });
    for (auto& c : raw) {
      if ((int)exact.size() >= top_k) break;
      if (!has_text(exact, c.text)) exact.push_back(std::move(c));
    }

    // User commits may be keyed by raw digits or by the chosen Quanpin.
    std::vector<Candidate> user = b.user_dict.query(input, top_k);
    for (const auto& py : pinyins) {
      auto v = b.user_dict.query(py, top_k);
      user.insert(user.end(), v.begin(), v.end());
    }
    add(norm_positive(std::move(user), 4.0));
    if (!(b.lexicon.approx_syllables(neural_py) == 1 && !exact.empty()))
      partial = b.lexicon.lookup_t9_partial_prefixes(input, std::min(top_k, 20));
  } else {
    add(norm_positive(b.user_dict.query(input, top_k), 4.0));
    lexicon_cands = b.lexicon.lookup(input, top_k);
    exact = b.lexicon.lookup_exact(input, top_k);
    if (b.lexicon.fuzzy_flags() != 0)
      fuzzy = b.lexicon.lookup_fuzzy(input, std::min(top_k, 12));
    bool lower_alpha = input.size() >= 3;
    for (unsigned char c : input) {
      if (c < 'a' || c > 'z') {
        lower_alpha = false;
        break;
      }
    }
    if (lower_alpha && exact.size() < 3)
      typo = b.lexicon.lookup_typo(input, std::min(top_k, 8));
    if (!(b.lexicon.approx_syllables(input) == 1 && !exact.empty())) {
      partial = b.lexicon.lookup_partial_prefixes(input, std::min(top_k, 25));
      for (size_t i = 0; i < partial.size(); ++i)
        partial[i].score = 1.0 + (double)(partial.size() - i) / (double)(partial.size() + 1);
    }
  }

  auto neural = neural_py.empty()
                    ? std::vector<Candidate>{}
                    : b.engine.query(context, neural_py, std::min(top_k, 8));
  const bool pinyin_clean = is_pure_alnum(neural_py);
  const int n_syl = neural_py.empty() ? 0 : b.lexicon.count_syllables(neural_py);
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
    if (has_text(lexicon_cands, c.text)) {
      c.score = 3.0 + rel;
      c.source = "neural";
      neural_consensus.push_back(std::move(c));
    } else if (neural_other.size() < 5) {
      c.score = 1.5 + rel;
      c.source = "neural";
      neural_other.push_back(std::move(c));
    }
  }

  std::unordered_map<std::string, int> partial_consumed;
  for (const auto& c : partial)
    if (c.consumed > 0) partial_consumed.emplace(c.text, c.consumed);
  std::unordered_set<std::string> full_texts;
  for (const auto& c : exact) full_texts.insert(c.text);
  for (const auto& c : lexicon_cands) full_texts.insert(c.text);

  std::vector<Candidate> lex_exact, lex_other;
  for (auto& c : lexicon_cands) {
    if (has_text(exact, c.text))
      lex_exact.push_back(std::move(c));
    else
      lex_other.push_back(std::move(c));
  }

  add(std::move(neural_consensus));
  add(norm_positive(std::move(lex_exact), 2.0));
  add(norm_positive(std::move(fuzzy), 1.2));
  add(norm_positive(std::move(typo), 0.9));
  if (is_t9)
    add(norm_positive(std::move(partial), 1.0));
  else
    add(std::move(partial));
  add(std::move(neural_other));
  add(norm_positive(std::move(lex_other), 0.0));

  // Bigram context boost: nudge candidates that followed the trailing context
  // word in this user's commit history.
  if (!context.empty()) {
    std::vector<std::pair<std::string, double>> bigram_hits;
    for (const auto& prev : trailing_context_words(context)) {
      for (const auto& bg : b.user_dict.query_bigram(prev, 8)) {
        bool seen = false;
        for (auto& h : bigram_hits)
          if (h.first == bg.text) {
            h.second = std::max(h.second, bg.score);
            seen = true;
            break;
          }
        if (!seen) bigram_hits.emplace_back(bg.text, bg.score);
      }
    }
    for (auto& m : merged)
      for (const auto& h : bigram_hits)
        if (m.text == h.first) m.score += std::min(1.5, 0.5 * h.second);
  }

  for (auto& m : merged) {
    if (m.consumed != 0 || full_texts.count(m.text)) continue;
    auto it = partial_consumed.find(m.text);
    if (it != partial_consumed.end()) m.consumed = it->second;
  }

  std::sort(merged.begin(), merged.end(),
            [](const Candidate& a, const Candidate& b) { return a.score > b.score; });
  if ((int)merged.size() > top_k) merged.resize((size_t)top_k);
  return merged;
}

std::string candidates_json(const std::vector<Candidate>& cands) {
  std::vector<of::Json> arr;
  arr.reserve(cands.size());
  for (const auto& c : cands) {
    std::vector<std::pair<std::string, of::Json>> fields = {
        {"text", of::detail::jstr(c.text)},
        {"score", of::detail::jnum(c.score)},
        {"source", of::detail::jstr(c.source)},
    };
    if (c.consumed > 0)
      fields.emplace_back("consumed", of::detail::jnum((double)c.consumed));
    arr.push_back(of::detail::jobj(std::move(fields)));
  }
  return of::json_dump(of::detail::jarr(std::move(arr)));
}

}  // namespace

extern "C" {

JNIEXPORT jboolean JNICALL
Java_com_objectforest_ime_EngineBridge_nativeInit(JNIEnv* env, jobject /*thiz*/,
                                                  jstring model_path, jstring lexicon_path,
                                                  jstring user_db_path, jint threads,
                                                  jint beam_size) {
  std::string model = jstr_to_std(env, model_path);
  std::string lexicon = jstr_to_std(env, lexicon_path);
  std::string user_db = jstr_to_std(env, user_db_path);
  if (threads <= 0) {
    unsigned hw = std::thread::hardware_concurrency();
    threads = hw ? (jint)std::min(8u, std::max(2u, hw / 2)) : 4;
  }
  beam_size = std::clamp((int)beam_size, 1, 8);

  std::lock_guard<std::mutex> lock(g_mu);
  delete g_bridge;
  g_bridge = nullptr;

  auto* b = new Bridge(user_db);
  std::string err;
  if (!b->lexicon.load(lexicon, &err) || !b->user_dict.open(&err)) {
    delete b;
    return JNI_FALSE;
  }
  b->engine.load(model, (int)beam_size, (int)threads, &err);  // optional: lexicon+user only
  g_bridge = b;
  return JNI_TRUE;
}

JNIEXPORT jstring JNICALL
Java_com_objectforest_ime_EngineBridge_nativeQuery(JNIEnv* env, jobject /*thiz*/, jstring context,
                                                   jstring input, jboolean is_t9, jint top_k) {
  std::string ctx = jstr_to_std(env, context);
  std::string in = jstr_to_std(env, input);
  std::vector<Candidate> cands;
  {
    std::lock_guard<std::mutex> lock(g_mu);
    if (g_bridge) cands = fuse_query(*g_bridge, ctx, in, is_t9 == JNI_TRUE, (int)top_k);
  }
  return std_to_jstr(env, candidates_json(cands));
}

JNIEXPORT jstring JNICALL
Java_com_objectforest_ime_EngineBridge_nativeQueryT9Pinyins(JNIEnv* env, jobject /*thiz*/,
                                                            jstring digits, jint max_n) {
  std::string d = jstr_to_std(env, digits);
  std::vector<std::string> py;
  {
    std::lock_guard<std::mutex> lock(g_mu);
    if (g_bridge) py = g_bridge->lexicon.t9_pinyin_candidates(d, (int)max_n);
  }
  std::vector<of::Json> arr;
  arr.reserve(py.size());
  for (const auto& s : py) arr.push_back(of::detail::jstr(s));
  return std_to_jstr(env, of::json_dump(of::detail::jarr(std::move(arr))));
}

JNIEXPORT void JNICALL
Java_com_objectforest_ime_EngineBridge_nativeCommit(JNIEnv* env, jobject /*thiz*/, jstring pinyin,
                                                    jstring text) {
  std::string py = jstr_to_std(env, pinyin);
  std::string t = jstr_to_std(env, text);
  std::lock_guard<std::mutex> lock(g_mu);
  if (g_bridge) {
    g_bridge->user_dict.record_commit(py, t);
    if (!g_bridge->last_committed_word.empty() && !t.empty())
      g_bridge->user_dict.record_bigram(g_bridge->last_committed_word, t);
    if (!t.empty()) g_bridge->last_committed_word = t;
  }
}

JNIEXPORT void JNICALL
Java_com_objectforest_ime_EngineBridge_nativeRecordNegative(JNIEnv* env, jobject /*thiz*/,
                                                            jstring pinyin, jstring word) {
  std::string py = jstr_to_std(env, pinyin);
  std::string w = jstr_to_std(env, word);
  std::lock_guard<std::mutex> lock(g_mu);
  if (g_bridge && !py.empty() && !w.empty())
    g_bridge->user_dict.record_negative(py, w, nullptr, &g_bridge->lexicon);
}

JNIEXPORT void JNICALL
Java_com_objectforest_ime_EngineBridge_nativeSetFuzzyFlags(JNIEnv* /*env*/, jobject /*thiz*/,
                                                           jint flags) {
  std::lock_guard<std::mutex> lock(g_mu);
  if (g_bridge) g_bridge->lexicon.set_fuzzy_flags((uint32_t)flags);
}

JNIEXPORT void JNICALL
Java_com_objectforest_ime_EngineBridge_nativeRecordPuncAction(JNIEnv* env, jobject /*thiz*/,
                                                              jstring app_id, jstring punct_type,
                                                              jstring action) {
  const std::string app = jstr_to_std(env, app_id);
  const std::string pt = jstr_to_std(env, punct_type);
  const std::string act = jstr_to_std(env, action);
  std::lock_guard<std::mutex> lock(g_mu);
  if (g_bridge) g_bridge->punc_habit.record_action(app, pt, act);
}

JNIEXPORT jboolean JNICALL
Java_com_objectforest_ime_EngineBridge_nativeShouldAutoPunct(JNIEnv* env, jobject /*thiz*/,
                                                             jstring app_id, jstring punct_type) {
  const std::string app = jstr_to_std(env, app_id);
  const std::string pt = jstr_to_std(env, punct_type);
  std::lock_guard<std::mutex> lock(g_mu);
  const bool yes = g_bridge && g_bridge->punc_habit.should_auto_punct(app, pt);
  return yes ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_objectforest_ime_EngineBridge_nativeReset(JNIEnv* env, jobject /*thiz*/) {
  (void)env;
  std::lock_guard<std::mutex> lock(g_mu);
  if (g_bridge) g_bridge->engine.reset();
}

JNIEXPORT void JNICALL
Java_com_objectforest_ime_EngineBridge_nativeRelease(JNIEnv* env, jobject /*thiz*/) {
  (void)env;
  std::lock_guard<std::mutex> lock(g_mu);
  delete g_bridge;
  g_bridge = nullptr;
}

}  // extern "C"

#endif  // defined(__ANDROID__) && __has_include(<jni.h>)
