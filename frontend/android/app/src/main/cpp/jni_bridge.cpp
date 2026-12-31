// JNI bridge for the ObjectForest Android IME: mirrors the daemon fusion
// pipeline (engine/src/main.cpp) in-process and adds T9 digit->pinyin expansion.
#include <jni.h>
#include <android/log.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "followers.hpp"
#include "inference.hpp"
#include "lexicon.hpp"
#include "protocol.hpp"
#include "punc_habit.hpp"

#define OF_LOG_TAG "ObjectForestJNI"
#define OF_LOGI(...) __android_log_print(ANDROID_LOG_INFO, OF_LOG_TAG, __VA_ARGS__)
#define OF_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, OF_LOG_TAG, __VA_ARGS__)

namespace {

using of::Candidate;

struct Bridge {
  of::Lexicon lexicon;
  std::unique_ptr<of::UserDict> user_dict;
  of::InferenceEngine engine;
  std::string last_committed_word;
  of::PunctuationHabit punc_habit;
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
size_t utf8_len(const std::string& s) {
  size_t count = 0;
  for (unsigned char c : s)
    if ((c & 0xC0u) != 0x80u) ++count;
  return count;
}

bool is_pure_pinyin_input(const std::string& s) {
  if (s.empty()) return false;
  for (unsigned char c : s)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '\''))
      return false;
  return true;
}

std::vector<Candidate> norm_positive(std::vector<Candidate> v, double prio) {
  double m = 0.0;
  for (const auto& c : v) m = std::max(m, c.score);
  for (auto& c : v) c.score = (m > 0.0 ? c.score / m : 0.0) + prio;
  return v;
}

size_t utf8_seq_len(const std::string& s, size_t i) {
  const unsigned char c = (unsigned char)s[i];
  size_t n = 1;
  if ((c & 0xE0u) == 0xC0u) n = 2;
  else if ((c & 0xF0u) == 0xE0u) n = 3;
  else if ((c & 0xF8u) == 0xF0u) n = 4;
  return i + n <= s.size() ? n : 1;
}

uint32_t decode_utf8_cp(const std::string& s, size_t i, size_t n) {
  const unsigned char* p = reinterpret_cast<const unsigned char*>(s.data() + i);
  if (n == 1) return p[0];
  if (n == 2) return ((uint32_t)(p[0] & 0x1Fu) << 6) | (uint32_t)(p[1] & 0x3Fu);
  if (n == 3)
    return ((uint32_t)(p[0] & 0x0Fu) << 12) | ((uint32_t)(p[1] & 0x3Fu) << 6) |
           (uint32_t)(p[2] & 0x3Fu);
  return ((uint32_t)(p[0] & 0x07u) << 18) | ((uint32_t)(p[1] & 0x3Fu) << 12) |
         ((uint32_t)(p[2] & 0x3Fu) << 6) | (uint32_t)(p[3] & 0x3Fu);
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

// Nudge candidates that followed the trailing context word in this user's
// commit history.
void apply_bigram_boost(Bridge& b, const std::string& context,
                        std::vector<Candidate>& merged) {
  if (context.empty() || !b.user_dict) return;
  std::vector<std::pair<std::string, double>> bigram_hits;
  for (const auto& prev : trailing_context_words(context)) {
    for (const auto& bg : b.user_dict->query_bigram(prev, 8)) {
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

of::Json candidate_to_json(const Candidate& c) {
  std::vector<std::pair<std::string, of::Json>> fields = {
      {"text", of::detail::jstr(c.text)},
      {"score", of::detail::jnum(c.score)},
      {"source", of::detail::jstr(c.source)},
  };
  if (c.consumed > 0) fields.emplace_back("consumed", of::detail::jnum((double)c.consumed));
  return of::detail::jobj(std::move(fields));
}

// Mature 9-tier hybrid fusion for 26-key & manually-selected T9 pinyin:
//   user_exact (4.5) > user_fuzzy (3.6) > neural_consensus (3.0) > lex_exact+composed (2.2) >
//   mid-syllable short_prefix (1.8) > lex_jianpin (1.6/1.1) > length-guarded neural_other (1.2) >
//   progressive partial-syllable fallback (1.0, consumed>0) > tail_prefix (0.0).
std::vector<Candidate> fuse(Bridge& b, const std::string& context, const std::string& pinyin,
                            int top_k) {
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
  add(of::match_followers(pinyin));

  if (b.user_dict) {
    std::vector<Candidate> u_ex, u_fz;
    b.user_dict->query_smart(pinyin, top_k, &u_ex, &u_fz);
    add(norm_positive(std::move(u_ex), 4.5));
    add(norm_positive(std::move(u_fz), 3.6));
  }

  auto exact = b.lexicon.lookup_exact(pinyin, top_k);
  auto prefix = b.lexicon.lookup_prefix(pinyin, top_k);
  std::vector<Candidate> fuzzy, typo;
  if (b.lexicon.fuzzy_flags() != 0)
    fuzzy = b.lexicon.lookup_fuzzy(pinyin, std::min(top_k, 12));
  bool lower_alpha = pinyin.size() >= 3;
  for (unsigned char c : pinyin) {
    if (c < 'a' || c > 'z') {
      lower_alpha = false;
      break;
    }
  }
  if (lower_alpha && exact.size() < 3)
    typo = b.lexicon.lookup_typo(pinyin, std::min(top_k, 8));
  std::string clean_py;
  clean_py.reserve(pinyin.size());
  bool all_lower = !pinyin.empty();
  int apostrophe_segs = 1;
  bool prev_apos = true;
  for (unsigned char c : pinyin) {
    if (c == '\'') {
      prev_apos = true;
      continue;
    }
    if (c >= 'a' && c <= 'z') {
      if (!clean_py.empty() && prev_apos) ++apostrophe_segs;
      prev_apos = false;
      clean_py += (char)c;
    } else {
      all_lower = false;
    }
  }
  const bool has_apostrophe = (apostrophe_segs >= 2);
  const int clean_full_syls = all_lower ? b.lexicon.count_syllables(clean_py) : 0;

  std::vector<Candidate> composed_vec;
  if (all_lower && !has_apostrophe && clean_py.size() >= 4) {
    Candidate comp;
    if (b.lexicon.compose(clean_py, &comp) && !has_text(exact, comp.text)) {
      composed_vec.push_back(std::move(comp));
    }
  }

  const bool allow_jianpin =
      all_lower && !has_apostrophe && clean_full_syls == 0 && clean_py.size() >= 2 &&
      clean_py.size() <= 12;
  std::vector<Candidate> jianpin;
  if (allow_jianpin) {
    jianpin = b.lexicon.lookup_jianpin(clean_py, std::min(top_k, 15));
  }

  const int n_syl = b.lexicon.approx_syllables(pinyin);
  auto partial = (n_syl == 1 && !exact.empty())
                     ? std::vector<Candidate>{}
                     : b.lexicon.lookup_partial_prefixes(pinyin, std::min(top_k, 25));
  for (size_t i = 0; i < partial.size(); ++i) {
    partial[i].score = 1.0 + (double)(partial.size() - i) / (double)(partial.size() + 1);
  }
  std::unordered_map<std::string, int> partial_consumed;
  for (const auto& c : partial)
    if (c.consumed > 0) partial_consumed.emplace(c.text, c.consumed);

  std::vector<Candidate> verified_pool;
  verified_pool.reserve(exact.size() + composed_vec.size() + prefix.size() + jianpin.size());
  for (const auto& c : exact) verified_pool.push_back(c);
  for (const auto& c : composed_vec) verified_pool.push_back(c);
  for (const auto& c : prefix) verified_pool.push_back(c);
  for (const auto& c : jianpin) verified_pool.push_back(c);

  const std::string& neural_in = clean_py.empty() ? pinyin : clean_py;
  auto neural = neural_in.empty() ? std::vector<Candidate>{}
                                  : b.engine.query(context, neural_in, std::min(top_k, 8));
  const bool pinyin_clean = is_pure_pinyin_input(pinyin);
  const size_t min_chars = has_apostrophe ? (size_t)apostrophe_segs : 1;
  const size_t max_chars =
      n_syl > 0 ? (size_t)((!exact.empty() && n_syl <= 3) ? n_syl : n_syl + 1) : 0;
  std::vector<Candidate> neural_ok;
  neural_ok.reserve(neural.size());
  for (auto& c : neural) {
    if (!c.finished || of::has_repetition_loop(c.text)) continue;
    if (pinyin_clean && of::has_unexpected_punct(c.text)) continue;
    const size_t clen = utf8_len(c.text);
    if (clen < min_chars) continue;
    if (n_syl > 0 && clen > max_chars) continue;
    neural_ok.push_back(std::move(c));
  }
  double max_logp = -1e300;
  for (const auto& c : neural_ok) max_logp = std::max(max_logp, c.score);

  std::vector<Candidate> exact_plus_comp = std::move(exact);
  for (auto& c : composed_vec) exact_plus_comp.push_back(std::move(c));

  std::vector<Candidate> short_prefix, tail_prefix;
  const size_t short_char_cap = n_syl > 0 ? (size_t)(n_syl + 1) : 4;
  for (auto& c : prefix) {
    if (short_prefix.size() < 6 && utf8_len(c.text) <= short_char_cap)
      short_prefix.push_back(std::move(c));
    else if (tail_prefix.size() < 10)
      tail_prefix.push_back(std::move(c));
  }

  const bool mid_syllable = exact_plus_comp.empty();
  const bool pure_jianpin_no_ctx =
      mid_syllable && short_prefix.empty() && allow_jianpin && context.empty();
  const double consensus_base = pure_jianpin_no_ctx ? 1.5 : 3.0;

  std::vector<Candidate> neural_consensus, neural_other;
  for (auto& c : neural_ok) {
    const double rel = std::exp(c.score - max_logp);
    if (has_text(verified_pool, c.text)) {
      c.score = consensus_base + 0.4 * rel;
      c.source = "neural";
      neural_consensus.push_back(std::move(c));
    } else if (!has_apostrophe && !pure_jianpin_no_ctx && neural_other.size() < 3) {
      c.score = 1.15 + 0.3 * rel;
      c.source = "neural";
      neural_other.push_back(std::move(c));
    }
  }

  const double short_pref_prio = mid_syllable ? 1.8 : 0.7;
  const double jp_prio = (mid_syllable && short_prefix.empty()) ? 2.0 : 1.1;

  add(std::move(neural_consensus));
  add(norm_positive(std::move(exact_plus_comp), 2.2));
  add(norm_positive(std::move(fuzzy), 1.2));
  add(norm_positive(std::move(typo), 0.9));
  if (mid_syllable) add(norm_positive(std::move(short_prefix), short_pref_prio));
  add(norm_positive(std::move(jianpin), jp_prio));
  add(std::move(partial));
  add(std::move(neural_other));
  if (!mid_syllable) add(norm_positive(std::move(short_prefix), short_pref_prio));
  add(norm_positive(std::move(tail_prefix), 0.0));

  apply_bigram_boost(b, context, merged);

  // A consumed==0 copy (user habit under a poisoned full-input key, or a neural
  // guess) must not erase the partial-prefix consumption of the same text.
  for (auto& m : merged) {
    if (m.consumed != 0 || has_text(verified_pool, m.text)) continue;
    auto it = partial_consumed.find(m.text);
    if (it != partial_consumed.end()) m.consumed = it->second;
  }

  std::sort(merged.begin(), merged.end(),
            [](const Candidate& a, const Candidate& b) { return a.score > b.score; });
  if ((int)merged.size() > top_k) merged.resize((size_t)top_k);
  return merged;
}

std::vector<std::string> t9_decode_pinyins(const of::Lexicon* lex, const of::UserDict* ud,
                                            const std::string& digits, int max_n);

// T9 cross-reading aggregation with prefix user-habit learning, progressive 1st-syllable
// partial fallback (`consumed > 0`), and protection against low-freq coincidences.
std::vector<Candidate> fuse_t9(Bridge& b, const std::string& context,
                               const std::string& digits, int top_k) {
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

  add(of::match_followers(digits));

  if (b.user_dict) {
    std::vector<Candidate> u_ex, u_pre;
    b.user_dict->query_t9(digits, top_k, &u_ex, &u_pre);
    add(norm_positive(std::move(u_ex), 4.5));
    add(norm_positive(std::move(u_pre), 3.6));
  }

  auto exact_pys = b.lexicon.t9_pinyin_candidates(digits, 64);
  auto lexicon = b.lexicon.lookup_t9(digits, top_k);

  std::vector<Candidate> exact;
  double max_exact_freq = 0.0;
  for (const auto& py : exact_pys) {
    auto e = b.lexicon.lookup_exact(py, top_k);
    for (auto& c : e) {
      max_exact_freq = std::max(max_exact_freq, c.score);
      if (!has_text(exact, c.text)) exact.push_back(std::move(c));
    }
  }

  std::vector<std::string> decoded;
  if (exact_pys.empty() || max_exact_freq < 500.0 || lexicon.size() < 5) {
    decoded = t9_decode_pinyins(&b.lexicon, b.user_dict.get(), digits, 8);
    for (size_t i = 0; i < decoded.size() && i < 2; ++i) {
      Candidate comp;
      if (b.lexicon.compose(decoded[i], &comp) && !has_text(exact, comp.text)) {
        exact.push_back(comp);
        if (!has_text(lexicon, comp.text)) lexicon.push_back(std::move(comp));
      }
      auto v = b.lexicon.lookup_prefix(decoded[i], 8);
      for (auto& c : v) {
        if (!has_text(lexicon, c.text)) lexicon.push_back(std::move(c));
      }
    }
  }

  std::unordered_set<std::string> full_texts;
  for (const auto& c : exact) full_texts.insert(c.text);
  for (const auto& c : lexicon) full_texts.insert(c.text);

  const std::string neural_py =
      (!exact_pys.empty() && max_exact_freq >= 500.0)
          ? exact_pys.front()
          : (!decoded.empty() ? decoded.front()
                              : (!exact_pys.empty() ? exact_pys.front() : std::string()));

  auto neural = neural_py.empty() ? std::vector<Candidate>{}
                                  : b.engine.query(context, neural_py, std::min(top_k, 8));
  const int n_syl = neural_py.empty() ? 0 : b.lexicon.approx_syllables(neural_py);
  const size_t max_chars =
      n_syl > 0 ? (size_t)((!exact.empty() && n_syl <= 3) ? n_syl : n_syl + 1) : 4;
  std::vector<Candidate> neural_ok;
  for (auto& c : neural) {
    if (!c.finished || of::has_repetition_loop(c.text)) continue;
    if (of::has_unexpected_punct(c.text)) continue;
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
    } else if (neural_other.size() < 3) {
      c.score = 1.2 + 0.5 * rel;
      c.source = "neural";
      neural_other.push_back(std::move(c));
    }
  }

  std::vector<Candidate> lex_exact, short_prefix, tail_prefix;
  double max_pref_freq = 0.0;
  const size_t short_char_cap = n_syl > 0 ? (size_t)(n_syl + 1) : (digits.size() / 2 + 2);
  for (auto& c : lexicon) {
    if (has_text(exact, c.text)) {
      lex_exact.push_back(std::move(c));
    } else if (short_prefix.size() < 8 && utf8_len(c.text) <= short_char_cap) {
      max_pref_freq = std::max(max_pref_freq, c.score);
      short_prefix.push_back(std::move(c));
    } else if (tail_prefix.size() < 10) {
      tail_prefix.push_back(std::move(c));
    }
  }

  // If exact T9 match is absent OR just a tiny low-freq coincidence (<500, like "真会是"=100)
  // while a short prefix phrase ("整体上"=28035) is 20x+ more frequent, promote short_prefix!
  const bool weak_or_no_exact =
      lex_exact.empty() ||
      (n_syl > 1 && max_exact_freq < 500.0 && max_pref_freq > max_exact_freq * 20.0);
  const double short_pref_prio = weak_or_no_exact ? 2.25 : 0.7;

  // On a single-syllable query (e.g. "94" / "yi"), keep ALL exact homophones ahead of
  // longer prefix phrases so expanding the candidate grid shows homophones instead of
  // progressively longer words.
  auto t9_partial = (n_syl == 1 && !lex_exact.empty())
                        ? std::vector<Candidate>{}
                        : b.lexicon.lookup_t9_partial_prefixes(digits, std::min(top_k, 20));
  std::unordered_map<std::string, int> partial_consumed;
  for (const auto& c : t9_partial)
    if (c.consumed > 0) partial_consumed.emplace(c.text, c.consumed);

  add(std::move(neural_consensus));
  if (weak_or_no_exact) add(norm_positive(std::move(short_prefix), short_pref_prio));
  add(norm_positive(std::move(lex_exact), 2.2));
  add(std::move(neural_other));
  add(norm_positive(std::move(t9_partial), 1.0));
  if (!weak_or_no_exact) add(norm_positive(std::move(short_prefix), short_pref_prio));
  add(norm_positive(std::move(tail_prefix), 0.0));

  apply_bigram_boost(b, context, merged);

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
  auto sum_scores = [](const std::vector<Candidate>& v) {
    double s = 0.0;
    for (const auto& c : v) s += c.score;
    return s;
  };
  auto ex = lex->lookup_exact(py, 5);
  if (!ex.empty()) return std::log(1.0 + sum_scores(ex));
  auto pre = lex->lookup_prefix(py, 5);
  if (!pre.empty()) return std::log(1.0 + sum_scores(pre)) * 0.6;
  return 0.0;
}

bool is_rare_interjection(const std::string& syl) {
  return syl == "m" || syl == "n" || syl == "ng" || syl == "hm" || syl == "hng" ||
         syl == "lo" || syl == "yo";
}

// Position-based beam search DP for T9 digit sequences (O(N * beam * branching)).
// Never locks g_mu itself so fuse_t9() can invoke it while holding g_mu.
std::vector<std::string> t9_decode_pinyins(const of::Lexicon* lex, const of::UserDict* ud,
                                            const std::string& digits, int max_n) {
  if (digits.empty() || max_n <= 0) return {};
  for (char c : digits)
    if (c < '2' || c > '9') return {};
  if (digits.size() > 48) return {};

  const size_t n = digits.size();
  const bool allow_rare = (n <= 2);
  const auto& syls = t9_syllables();
  const auto& by_digit = t9_by_digit();

  // Compute NEGATIVE log-probability syllable priors once per lexicon (re-checked if lex changes).
  // Subtracting kLogFreqNorm keeps every syllable cost <= 0 so splitting into more syllables
  // (e.g. 'yi+e+o+hu') is ALWAYS penalized instead of accumulating positive frequency mass.
  static const of::Lexicon* cached_lex = nullptr;
  static std::vector<double> cached_priors;
  if (cached_lex != lex || cached_priors.size() != syls.size()) {
    constexpr double kLogFreqNorm = 18.0;
    constexpr double kBoundaryPenalty = 2.0;
    cached_priors.assign(syls.size(), -kLogFreqNorm - kBoundaryPenalty);
    for (size_t i = 0; i < syls.size(); ++i) {
      double logf = 0.0;
      if (lex && lex->size() > 0) {
        auto ex = lex->lookup_exact(syls[i].text, 5);
        double sum = 0.0;
        for (const auto& c : ex) sum += c.score;
        if (sum > 0.0) logf = std::log(1.0 + sum);
      }
      double extra_pen = 0.0;
      if (syls[i].text.size() == 1) extra_pen = 2.5;  // discourage stray 'a'/'e'/'o' splits
      cached_priors[i] = (logf - kLogFreqNorm) - kBoundaryPenalty - extra_pen;
    }
    cached_lex = lex;
  }

  struct State {
    std::string py;
    double score;
  };
  constexpr size_t kBeamWidth = 24;
  std::vector<std::vector<State>> dp(n + 1);
  dp[0].push_back({"", 0.0});

  auto push_and_prune = [](std::vector<State>& bucket, std::string py, double score) {
    for (auto& st : bucket) {
      if (st.py == py) {
        if (score > st.score) st.score = score;
        return;
      }
    }
    bucket.push_back({std::move(py), score});
  };

  for (size_t pos = 0; pos < n; ++pos) {
    if (dp[pos].empty()) continue;
    // Prune current bucket before expanding.
    if (dp[pos].size() > kBeamWidth) {
      std::sort(dp[pos].begin(), dp[pos].end(),
                [](const State& a, const State& b) { return a.score > b.score; });
      dp[pos].resize(kBeamWidth);
    }
    const char d = digits[pos];
    const auto& group = by_digit[(size_t)(d - '0')];
    for (const auto& st : dp[pos]) {
      for (int idx : group) {
        const T9Syllable& s = syls[(size_t)idx];
        if (!allow_rare && is_rare_interjection(s.text)) continue;
        if (pos + s.code.size() > n) continue;
        if (digits.compare(pos, s.code.size(), s.code) != 0) continue;
        push_and_prune(dp[pos + s.code.size()], st.py + s.text,
                       st.score + cached_priors[(size_t)idx]);
      }
    }
  }

  struct Scored {
    std::string py;
    bool full;
    double score;
  };
  std::vector<Scored> fulls;
  std::vector<Scored> prefs;
  std::unordered_set<std::string> seen;

  // Complete segmentations from pos == n.
  auto& finals = dp[n];
  std::sort(finals.begin(), finals.end(),
            [](const State& a, const State& b) { return a.score > b.score; });
  if (finals.size() > 64) finals.resize(64);
  for (size_t i = 0; i < finals.size(); ++i) {
    double sc = finals[i].score;
    // Boost real dictionary words/phrases and check Viterbi sentence score on top 16.
    if (lex && lex->size() > 0) {
      const double f = pinyin_freq(lex, finals[i].py);
      if (f > 0.0) sc += f * 2.5;
      if (i < 16 && n >= 4) {
        auto comp = lex->lookup(finals[i].py, 1);
        if (!comp.empty() && comp.front().score > 0.0)
          sc += std::log(1.0 + comp.front().score) * 0.4;
      }
    }
    if (ud && i < 16) {
      std::vector<Candidate> u_ex, u_fz;
      ud->query_smart(finals[i].py, 1, &u_ex, &u_fz);
      if (!u_ex.empty()) sc += 40.0 + std::log(1.0 + u_ex.front().score) * 5.0;
      else if (!u_fz.empty()) sc += 25.0 + std::log(1.0 + u_fz.front().score) * 4.0;
    }
    if (seen.insert(finals[i].py).second) {
      fulls.push_back({finals[i].py, true, sc});
    }
  }

  // Prefix completions ONLY for tail positions (strictly after full segmentations).
  const size_t start_pos = n > 6 ? n - 6 : 0;
  for (size_t pos = start_pos; pos < n; ++pos) {
    if (dp[pos].empty()) continue;
    const size_t rem = n - pos;
    const auto& group = by_digit[(size_t)(digits[pos] - '0')];
    for (size_t si = 0; si < dp[pos].size() && si < 8; ++si) {
      const auto& st = dp[pos][si];
      for (int idx : group) {
        const T9Syllable& s = syls[(size_t)idx];
        if (!allow_rare && is_rare_interjection(s.text)) continue;
        if (s.code.size() <= rem) continue;
        if (digits.compare(pos, rem, s.code, 0, rem) != 0) continue;
        std::string py = st.py + s.text;
        if (!seen.insert(py).second) continue;
        const size_t extra = s.code.size() - rem;
        double sc = st.score + cached_priors[(size_t)idx] - 0.65 * (double)extra;
        if (lex && lex->size() > 0) {
          const double f = pinyin_freq(lex, py);
          if (f > 0.0) sc += f * 0.5;
        }
        prefs.push_back({std::move(py), false, sc});
        if (prefs.size() >= 64) break;
      }
      if (prefs.size() >= 64) break;
    }
    if (prefs.size() >= 64) break;
  }

  auto cmp = [](const Scored& a, const Scored& b) {
    if (a.score != b.score) return a.score > b.score;
    if (a.py.size() != b.py.size()) return a.py.size() < b.py.size();
    return a.py < b.py;
  };
  std::sort(fulls.begin(), fulls.end(), cmp);
  std::sort(prefs.begin(), prefs.end(), cmp);

  std::vector<std::string> out;
  out.reserve((size_t)max_n);
  for (auto& s : fulls) {
    if ((int)out.size() >= max_n) break;
    out.push_back(std::move(s.py));
  }
  for (auto& s : prefs) {
    if ((int)out.size() >= max_n) break;
    out.push_back(std::move(s.py));
  }
  return out;
}

// Strict single-syllable guesses for the T9 left pinyin strip:
//   1) Complete single syllables matching a prefix of `digits` (longest match first, then freq).
//   2) Single-syllable prefix completions when `digits` itself is still inside 1 syllable.
//   3) Single letters mapped to the FIRST digit `digits[0]` (e.g. '9' -> w, x, y, z).
// Never emits multi-syllable strings.
std::string t9_pinyins_json(const std::string& digits) {
  if (digits.empty()) return "[]";
  for (char c : digits)
    if (c < '2' || c > '9') return "[]";

  const auto& syls = t9_syllables();
  const auto& by_digit = t9_by_digit();
  const bool allow_rare = (digits.size() <= 2);

  struct SylHit {
    std::string text;
    size_t match_len;
    double freq;
  };
  std::vector<SylHit> exact_pre;
  std::vector<SylHit> cont_pre;
  std::unordered_set<std::string> seen;

  {
    std::lock_guard<std::mutex> lock(g_mu);
    const of::Lexicon* lex = g_bridge ? &g_bridge->lexicon : nullptr;
    const auto& group = by_digit[(size_t)(digits[0] - '0')];
    for (int idx : group) {
      const T9Syllable& s = syls[(size_t)idx];
      if (!allow_rare && is_rare_interjection(s.text)) continue;
      if (s.code.size() <= digits.size()) {
        // Complete single syllable matching a prefix of `digits`.
        if (digits.compare(0, s.code.size(), s.code) != 0) continue;
        if (!seen.insert(s.text).second) continue;
        const double f = pinyin_freq(lex, s.text);
        exact_pre.push_back({s.text, s.code.size(), f});
      } else {
        // Single syllable that starts with ALL of `digits` (still strictly 1 syllable!).
        if (s.code.compare(0, digits.size(), digits) != 0) continue;
        if (!seen.insert(s.text).second) continue;
        const double f = pinyin_freq(lex, s.text);
        cont_pre.push_back({s.text, digits.size(), f});
      }
    }
  }

  std::sort(exact_pre.begin(), exact_pre.end(), [](const SylHit& a, const SylHit& b) {
    if (a.match_len != b.match_len) return a.match_len > b.match_len;
    if (a.freq != b.freq) return a.freq > b.freq;
    return a.text < b.text;
  });
  std::sort(cont_pre.begin(), cont_pre.end(), [](const SylHit& a, const SylHit& b) {
    if (a.freq != b.freq) return a.freq > b.freq;
    if (a.text.size() != b.text.size()) return a.text.size() < b.text.size();
    return a.text < b.text;
  });

  std::vector<of::Json> arr;
  for (const auto& h : exact_pre) arr.push_back(of::detail::jstr(h.text));
  for (const auto& h : cont_pre) {
    if (arr.size() >= 24) break;
    arr.push_back(of::detail::jstr(h.text));
  }

  // Always append the single letters belonging to the FIRST digit `digits[0]`.
  static const char* const kDigitLetters[10] = {
      "", "", "abc", "def", "ghi", "jkl", "mno", "pqrs", "tuv", "wxyz"};
  const char* letters = kDigitLetters[(size_t)(digits[0] - '0')];
  for (const char* p = letters; *p; ++p) {
    std::string one(1, *p);
    if (seen.insert(one).second) arr.push_back(of::detail::jstr(std::move(one)));
  }

  return of::json_dump(of::detail::jarr(std::move(arr)));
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
      for (const auto& c : cands) arr.push_back(candidate_to_json(c));
      resp = of::json_dump(of::detail::jarr(std::move(arr)));
    }
  }
  return utf8_to_jstring(env, resp);
}

extern "C" JNIEXPORT jstring JNICALL Java_com_objectforest_ime_EngineBridge_nativeQueryT9(
    JNIEnv* env, jobject /*thiz*/, jstring j_context, jstring j_digits, jint j_top_k) {
  const std::string context = jstring_to_utf8(env, j_context);
  const std::string digits = jstring_to_utf8(env, j_digits);
  int top_k = (int)j_top_k;
  if (top_k <= 0) top_k = 5;
  if (top_k > 100) top_k = 100;

  std::string resp;
  {
    std::lock_guard<std::mutex> lock(g_mu);
    if (!g_bridge || digits.empty()) {
      resp = "[]";
    } else {
      auto cands = fuse_t9(*g_bridge, context, digits, top_k);
      std::vector<of::Json> arr;
      arr.reserve(cands.size());
      for (const auto& c : cands) arr.push_back(candidate_to_json(c));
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
  if (!g_bridge->user_dict->record_commit(pinyin, text, &err, &g_bridge->lexicon))
    OF_LOGE("record_commit failed: %s", err.c_str());
  if (!g_bridge->last_committed_word.empty())
    g_bridge->user_dict->record_bigram(g_bridge->last_committed_word, text);
  g_bridge->last_committed_word = text;
}

extern "C" JNIEXPORT void JNICALL Java_com_objectforest_ime_EngineBridge_nativeRecordNegative(
    JNIEnv* env, jobject /*thiz*/, jstring j_pinyin, jstring j_word) {
  const std::string pinyin = jstring_to_utf8(env, j_pinyin);
  const std::string word = jstring_to_utf8(env, j_word);
  if (pinyin.empty() || word.empty()) return;
  std::lock_guard<std::mutex> lock(g_mu);
  if (!g_bridge || !g_bridge->user_dict) return;
  std::string err;
  if (!g_bridge->user_dict->record_negative(pinyin, word, &err, &g_bridge->lexicon))
    OF_LOGE("record_negative failed: %s", err.c_str());
}

extern "C" JNIEXPORT void JNICALL Java_com_objectforest_ime_EngineBridge_nativeSetFuzzyFlags(
    JNIEnv* /*env*/, jobject /*thiz*/, jint j_flags) {
  std::lock_guard<std::mutex> lock(g_mu);
  if (g_bridge) g_bridge->lexicon.set_fuzzy_flags((uint32_t)j_flags);
}

extern "C" JNIEXPORT void JNICALL Java_com_objectforest_ime_EngineBridge_nativeRecordPuncAction(
    JNIEnv* env, jobject /*thiz*/, jstring j_app_id, jstring j_punct_type, jstring j_action) {
  const std::string app_id = jstring_to_utf8(env, j_app_id);
  const std::string punct_type = jstring_to_utf8(env, j_punct_type);
  const std::string action = jstring_to_utf8(env, j_action);
  std::lock_guard<std::mutex> lock(g_mu);
  if (g_bridge) g_bridge->punc_habit.record_action(app_id, punct_type, action);
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_objectforest_ime_EngineBridge_nativeShouldAutoPunct(
    JNIEnv* env, jobject /*thiz*/, jstring j_app_id, jstring j_punct_type) {
  const std::string app_id = jstring_to_utf8(env, j_app_id);
  const std::string punct_type = jstring_to_utf8(env, j_punct_type);
  std::lock_guard<std::mutex> lock(g_mu);
  const bool yes = g_bridge && g_bridge->punc_habit.should_auto_punct(app_id, punct_type);
  return yes ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT void JNICALL Java_com_objectforest_ime_EngineBridge_nativeSetMemoryPolicy(
    JNIEnv* /*env*/, jobject /*thiz*/, jint j_half_life_days, jint j_min_count) {
  std::lock_guard<std::mutex> lock(g_mu);
  if (!g_bridge || !g_bridge->user_dict) return;
  g_bridge->user_dict->set_memory_policy((double)j_half_life_days, (int)j_min_count);
}

extern "C" JNIEXPORT void JNICALL Java_com_objectforest_ime_EngineBridge_nativePinWord(
    JNIEnv* env, jobject /*thiz*/, jstring j_pinyin, jstring j_text, jboolean j_pinned) {
  const std::string pinyin = jstring_to_utf8(env, j_pinyin);
  const std::string text = jstring_to_utf8(env, j_text);
  if (pinyin.empty() || text.empty()) return;
  std::lock_guard<std::mutex> lock(g_mu);
  if (!g_bridge || !g_bridge->user_dict) return;
  std::string err;
  if (!g_bridge->user_dict->pin_word(pinyin, text, j_pinned == JNI_TRUE, &err, &g_bridge->lexicon))
    OF_LOGE("pin_word failed: %s", err.c_str());
}

extern "C" JNIEXPORT void JNICALL Java_com_objectforest_ime_EngineBridge_nativeForgetWord(
    JNIEnv* env, jobject /*thiz*/, jstring j_text) {
  const std::string text = jstring_to_utf8(env, j_text);
  if (text.empty()) return;
  std::lock_guard<std::mutex> lock(g_mu);
  if (!g_bridge || !g_bridge->user_dict) return;
  std::string err;
  if (!g_bridge->user_dict->forget_word(text, &err))
    OF_LOGE("forget_word failed: %s", err.c_str());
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
