#include "punc_habit.hpp"

#include <algorithm>

namespace of {

namespace {
bool is_valid_action(const std::string& a) {
  return a == "add" || a == "remove" || a == "keep";
}
}  // namespace

PunctuationHabit::PunctuationHabit(int window_size, int remove_threshold, int add_threshold)
    : window_size_(window_size > 0 ? window_size : 10),
      remove_threshold_(std::max(1, remove_threshold)),
      add_threshold_(std::max(1, add_threshold)) {}

const PunctuationHabit::State* PunctuationHabit::find(const std::string& app_id,
                                                      const std::string& punct_type) const {
  auto it = states_.find(Key{app_id, punct_type});
  return it == states_.end() ? nullptr : &it->second;
}

void PunctuationHabit::record_action(const std::string& app_id, const std::string& punct_type,
                                     const std::string& action) {
  if (!is_valid_action(action)) return;
  State& s = states_[Key{app_id, punct_type}];
  if (action == "add") {
    ++s.add;
  } else if (action == "remove") {
    ++s.remove;
  } else {
    ++s.keep;
  }

  s.recent_actions.push_back(action);
  while ((int)s.recent_actions.size() > window_size_)
    s.recent_actions.erase(s.recent_actions.begin());

  const std::string& last = s.recent_actions.back();
  int trailing = 0;
  for (auto it = s.recent_actions.rbegin(); it != s.recent_actions.rend(); ++it) {
    if (*it != last) break;
    ++trailing;
  }

  std::string pref;
  if (last == "remove" && trailing >= remove_threshold_)
    pref = "remove";
  else if (last == "add" && trailing >= add_threshold_)
    pref = "add";

  // Sudden-change rule: a reversal cluster inside the window flips the habit
  // even when the tail is a "keep" or a shorter opposing run; remove wins ties.
  if (s.add + s.remove + s.keep >= 3) {
    int rc = 0, ac = 0;
    for (const auto& a : s.recent_actions) {
      if (a == "remove") ++rc;
      else if (a == "add") ++ac;
    }
    if (rc >= 2) pref = "remove";
    else if (ac >= 2) pref = "add";
  }

  s.preference = pref;
  if (pref.empty()) {
    s.confidence = 0.0;
  } else {
    int agree = 0;
    for (const auto& a : s.recent_actions)
      if (a == pref) ++agree;
    s.confidence =
        std::min(1.0, (double)agree / (double)s.recent_actions.size());
  }
}

std::string PunctuationHabit::preference(const std::string& app_id,
                                         const std::string& punct_type) const {
  const State* s = find(app_id, punct_type);
  return s ? s->preference : std::string();
}

double PunctuationHabit::confidence(const std::string& app_id,
                                    const std::string& punct_type) const {
  const State* s = find(app_id, punct_type);
  return s ? s->confidence : 0.0;
}

bool PunctuationHabit::is_confident(const std::string& app_id,
                                    const std::string& punct_type) const {
  return confidence(app_id, punct_type) >= kConfidenceThreshold;
}

bool PunctuationHabit::should_auto_punct(const std::string& app_id,
                                         const std::string& punct_type) const {
  const State* s = find(app_id, punct_type);
  return s && s->preference == "add" && s->confidence >= kConfidenceThreshold;
}

PunctuationHabit::Stats PunctuationHabit::stats(const std::string& app_id,
                                                const std::string& punct_type) const {
  Stats out;
  if (const State* s = find(app_id, punct_type)) {
    out.add = s->add;
    out.remove = s->remove;
    out.keep = s->keep;
    out.window_size = s->recent_actions.size();
    out.preference = s->preference;
    out.confidence = s->confidence;
  }
  return out;
}

}  // namespace of
