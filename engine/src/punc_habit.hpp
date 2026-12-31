#pragma once
#include <cstddef>
#include <map>
#include <string>
#include <vector>

namespace of {

// Sliding-window punctuation preference tracker keyed by (app_id, punct_type).
// "remove" always outranks "add": a confident remove habit disables auto-punct.
class PunctuationHabit {
 public:
  static constexpr double kConfidenceThreshold = 0.4;

  struct Stats {
    int add = 0;
    int remove = 0;
    int keep = 0;
    size_t window_size = 0;
    std::string preference;
    double confidence = 0.0;
  };

  explicit PunctuationHabit(int window_size = 10, int remove_threshold = 2,
                            int add_threshold = 2);

  // `action` is "add", "remove" or "keep"; unknown values are ignored.
  void record_action(const std::string& app_id, const std::string& punct_type,
                     const std::string& action);

  std::string preference(const std::string& app_id, const std::string& punct_type) const;
  double confidence(const std::string& app_id, const std::string& punct_type) const;
  bool is_confident(const std::string& app_id, const std::string& punct_type) const;
  bool should_auto_punct(const std::string& app_id, const std::string& punct_type) const;
  Stats stats(const std::string& app_id, const std::string& punct_type) const;

 private:
  struct Key {
    std::string app_id;
    std::string punct_type;
    bool operator<(const Key& o) const {
      if (app_id != o.app_id) return app_id < o.app_id;
      return punct_type < o.punct_type;
    }
  };
  struct State {
    int add = 0;
    int remove = 0;
    int keep = 0;
    std::vector<std::string> recent_actions;
    std::string preference;
    double confidence = 0.0;
  };

  const State* find(const std::string& app_id, const std::string& punct_type) const;

  int window_size_;
  int remove_threshold_;
  int add_threshold_;
  std::map<Key, State> states_;
};

}  // namespace of
