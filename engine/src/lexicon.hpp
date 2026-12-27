#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "protocol.hpp"

struct sqlite3;

namespace of {

// In-memory index over data/lexicon.tsv (pinyin \t word \t freq), supporting
// exact Quanpin, prefix completion and Jianpin (syllable initials) lookup.
class Lexicon {
 public:
  bool load(const std::string& path = "data/lexicon.tsv", std::string* err = nullptr);
  size_t size() const { return entries_.size(); }

  std::vector<Candidate> lookup_exact(const std::string& pinyin, int top_k) const;
  // Prefix completions only (strictly longer pinyins than `prefix`).
  std::vector<Candidate> lookup_prefix(const std::string& prefix, int top_k) const;
  // Accepts Quanpin ("nihao" -> "nh") or raw initials ("nh", "jttq").
  std::vector<Candidate> lookup_jianpin(const std::string& pinyin_or_initials, int top_k) const;
  // Exact hits first, filled up to top_k with prefix completions, sorted by score desc.
  std::vector<Candidate> lookup(const std::string& pinyin, int top_k) const;

  // T9 (9-key) digit mapping: a-c->2, d-f->3, g-i->4, j-l->5, m-o->6, p-s->7,
  // t-v->8, w-z->9; other chars are returned unchanged.
  static char pinyin_char_to_t9(char c);
  static std::string to_t9_digits(const std::string& pinyin);
  // Exact T9 digit matches sorted by freq desc, then prefix matches to fill top_k.
  std::vector<Candidate> lookup_t9(const std::string& digits, int top_k) const;
  // Distinct exact Quanpin strings for `digits`, ordered by top entry freq desc.
  std::vector<std::string> t9_pinyin_candidates(const std::string& digits, int max_n = 8) const;

  // Syllable initials: "nihao" -> "nh", "xian" -> "x". Unsegmentable input is returned as-is.
  static std::string initials_of(std::string_view pinyin);

  // Minimum syllable count if `pinyin` cleanly segments into full Quanpin
  // syllables (lowercase alpha only), else 0.
  int count_syllables(const std::string& pinyin) const;

  // Approximate syllable count handling apostrophes ("xi'an" -> 2) and trailing
  // incomplete syllable prefixes ("zhengtis" -> 3). Returns 0 if unparseable.
  int approx_syllables(const std::string& pinyin) const;

  // Progressive leading-syllable fallback candidates (e.g. "jiaonan" -> "交","叫",...
  // with Candidate::consumed = 4) for character-by-character selection.
  std::vector<Candidate> lookup_partial_prefixes(const std::string& pinyin, int top_k) const;

  // Progressive leading-digit T9 fallback candidates (e.g. "5426626" -> "交","叫",...
  // with Candidate::consumed = 4).
  std::vector<Candidate> lookup_t9_partial_prefixes(const std::string& digits, int top_k) const;

  // Full multi-word Viterbi composition wrapper (returns true if composed).
  bool compose(const std::string& pinyin, Candidate* out) const {
    return compose_sentence(pinyin, out);
  }

  // Resolves T9 digits, incomplete prefix, or Jianpin + committed `word` to its
  // canonical Quanpin in the lexicon when uniquely/best matched; otherwise returns
  // stripped lowercase alpha input (or empty string if `input` is raw T9 digits).
  std::string canonical_pinyin_for(const std::string& input, const std::string& word) const;

 private:
  struct Entry {
    std::string_view pinyin;
    std::string_view word;
    uint32_t freq;
  };

  std::vector<Candidate> top_by_freq(std::vector<uint32_t> idxs, int top_k) const;
  // Viterbi multi-word sentence composer for unspaced Quanpin input.
  bool compose_sentence(const std::string& pinyin, Candidate* out) const;
  // Half-open range in t9_idx_ whose T9 key equals `digits`.
  void t9_exact_range(const std::string& digits, size_t* lo, size_t* hi) const;

  std::string buf_;                                // owns pinyin/word bytes
  std::vector<Entry> entries_;                     // sorted by (pinyin, freq desc)
  std::vector<std::pair<uint64_t, uint32_t>> jp_;  // (packed initials, entry idx), sorted by key
  std::vector<uint32_t> t9_idx_;                   // entry idxs sorted by (t9 key, freq desc)
  std::vector<uint32_t> by_freq_;                  // entry idxs sorted by freq desc
};

// SQLite-backed user dictionary: count boost with 30-day half-life recency decay.
class UserDict {
 public:
  explicit UserDict(std::string db_path) : path_(std::move(db_path)) {}
  ~UserDict();
  UserDict(const UserDict&) = delete;
  UserDict& operator=(const UserDict&) = delete;

  bool open(std::string* err = nullptr);
  bool record_commit(const std::string& pinyin, const std::string& word,
                     std::string* err = nullptr, const Lexicon* lex = nullptr);
  std::vector<Candidate> query(const std::string& pinyin, int top_k) const;

  // Multi-mode user habit lookup: splits exact matches from prefix / Jianpin matches.
  void query_smart(const std::string& input, int top_k, std::vector<Candidate>* exact_out,
                   std::vector<Candidate>* fuzzy_out) const;

  // T9 user habit lookup: splits exact T9 digit matches from prefix T9 digit matches.
  void query_t9(const std::string& digits, int top_k, std::vector<Candidate>* exact_out,
                std::vector<Candidate>* prefix_out) const;

  // Adjust recency decay half-life (days) and minimum commit count before promotion.
  void set_memory_policy(double half_life_days, int min_count);
  double half_life_days() const { return half_life_days_; }
  int min_count() const { return min_count_; }

  // Explicitly pin/boost a word (immune to decay & min_count) or forget a word completely.
  bool pin_word(const std::string& pinyin, const std::string& word, bool pinned,
                std::string* err = nullptr, const Lexicon* lex = nullptr);
  bool forget_word(const std::string& word, std::string* err = nullptr);

  const std::string& path() const { return path_; }

 private:
  std::string path_;
  sqlite3* db_ = nullptr;
  double half_life_days_ = 30.0;
  int min_count_ = 1;
};

// True when `text` contains 4+ identical consecutive Unicode codepoints, or
// an n-gram of 2..4 codepoints repeated 3+ times consecutively.
bool has_repetition_loop(const std::string& text);

// True when `text` contains sentence punctuation (，。！？；：、 or ASCII marks).
bool has_unexpected_punct(const std::string& text);

// ~/.local/share/objectforest/user_dict.db (honours XDG_DATA_HOME).
std::string default_user_dict_path();

}  // namespace of
