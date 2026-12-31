#pragma once
#include <ctime>
#include <string>
#include <vector>

#include "protocol.hpp"

namespace of {

// Lightweight smart followers: date/time shortcuts and safe arithmetic.
std::vector<Candidate> match_followers(const std::string& input, std::time_t now);
std::vector<Candidate> match_followers(const std::string& input);

}  // namespace of
