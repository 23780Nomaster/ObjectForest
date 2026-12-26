// Android JNI bridge for com.objectforest.ime.EngineBridge. Desktop builds
// compile this as an empty translation unit.
#if defined(__ANDROID__) && __has_include(<jni.h>)

#include <jni.h>

#include <algorithm>
#include <cmath>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "inference.hpp"
#include "lexicon.hpp"
#include "protocol.hpp"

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

  std::string neural_py = input;
  std::vector<Candidate> lexicon_cands, exact;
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
  } else {
    add(norm_positive(b.user_dict.query(input, top_k), 4.0));
    lexicon_cands = b.lexicon.lookup(input, top_k);
    exact = b.lexicon.lookup_exact(input, top_k);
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

  std::vector<Candidate> lex_exact, lex_other;
  for (auto& c : lexicon_cands) {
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

std::string candidates_json(const std::vector<Candidate>& cands) {
  std::vector<of::Json> arr;
  arr.reserve(cands.size());
  for (const auto& c : cands)
    arr.push_back(of::detail::jobj({
        {"text", of::detail::jstr(c.text)},
        {"score", of::detail::jnum(c.score)},
        {"source", of::detail::jstr(c.source)},
    }));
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
  if (g_bridge) g_bridge->user_dict.record_commit(py, t);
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
