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

  // Syllable initials: "nihao" -> "nh", "xian" -> "x". Unsegmentable input is returned as-is.
  static std::string initials_of(std::string_view pinyin);

  // Minimum syllable count if `pinyin` cleanly segments into full Quanpin
  // syllables (lowercase alpha only), else 0.
  int count_syllables(const std::string& pinyin) const;

 private:
  struct Entry {
    std::string_view pinyin;
    std::string_view word;
    uint32_t freq;
  };

  std::vector<Candidate> top_by_freq(std::vector<uint32_t> idxs, int top_k) const;
  // Viterbi multi-word sentence composer for unspaced Quanpin input.
  bool compose_sentence(const std::string& pinyin, Candidate* out) const;

  std::string buf_;                                // owns pinyin/word bytes
  std::vector<Entry> entries_;                     // sorted by (pinyin, freq desc)
  std::vector<std::pair<uint64_t, uint32_t>> jp_;  // (packed initials, entry idx), sorted by key
};

// SQLite-backed user dictionary: count boost with 30-day half-life recency decay.
class UserDict {
 public:
  explicit UserDict(std::string db_path) : path_(std::move(db_path)) {}
  ~UserDict();
  UserDict(const UserDict&) = delete;
  UserDict& operator=(const UserDict&) = delete;

  bool open(std::string* err = nullptr);
  bool record_commit(const std::string& pinyin, const std::string& word, std::string* err = nullptr);
  std::vector<Candidate> query(const std::string& pinyin, int top_k) const;

  const std::string& path() const { return path_; }

 private:
  std::string path_;
  sqlite3* db_ = nullptr;
};

// True when `text` contains 4+ identical consecutive Unicode codepoints, or
// an n-gram of 2..4 codepoints repeated 3+ times consecutively.
bool has_repetition_loop(const std::string& text);

// True when `text` contains sentence punctuation (，。！？；：、 or ASCII marks).
bool has_unexpected_punct(const std::string& text);

// ~/.local/share/objectforest/user_dict.db (honours XDG_DATA_HOME).
std::string default_user_dict_path();

}  // namespace of
