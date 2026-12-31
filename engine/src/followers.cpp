#include "followers.hpp"

#include <cmath>
#include <cstdio>
#include <ctime>
#include <string>
#include <vector>

namespace of {

namespace {

constexpr double kFollowerScore = 1000.0;

Candidate follower(const std::string& text) {
  return Candidate{text, kFollowerScore, "follower"};
}

std::string fmt_cn_date(const std::tm& tm) {
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%d年%d月%d日", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
  return buf;
}

std::string fmt_dash_date(const std::tm& tm) {
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1,
                tm.tm_mday);
  return buf;
}

std::string fmt_cn_month_day(const std::tm& tm) {
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%d月%d日", tm.tm_mon + 1, tm.tm_mday);
  return buf;
}

std::string fmt_hhmm(const std::tm& tm) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "%02d:%02d", tm.tm_hour, tm.tm_min);
  return buf;
}

class ExprParser {
 public:
  explicit ExprParser(const std::string& s) : s_(s) {}

  bool parse(double* out) {
    double v = expr();
    if (!ok_ || pos_ != s_.size() || !std::isfinite(v)) return false;
    *out = v;
    return true;
  }

 private:
  double expr() {
    double v = term();
    while (ok_ && pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) {
      char op = s_[pos_++];
      double rhs = term();
      if (!ok_) return 0.0;
      v = op == '+' ? v + rhs : v - rhs;
    }
    return v;
  }

  double term() {
    double v = factor();
    while (ok_ && pos_ < s_.size() && (s_[pos_] == '*' || s_[pos_] == '/')) {
      char op = s_[pos_++];
      double rhs = factor();
      if (!ok_) return 0.0;
      if (op == '*') {
        v *= rhs;
      } else {
        if (rhs == 0.0) {
          ok_ = false;
          return 0.0;
        }
        v /= rhs;
      }
    }
    return v;
  }

  double factor() {
    if (pos_ >= s_.size()) {
      ok_ = false;
      return 0.0;
    }
    char c = s_[pos_];
    if (c == '+') {
      ++pos_;
      return factor();
    }
    if (c == '-') {
      ++pos_;
      return -factor();
    }
    if (c == '(') {
      ++pos_;
      double v = expr();
      if (pos_ < s_.size() && s_[pos_] == ')')
        ++pos_;
      else
        ok_ = false;
      return v;
    }
    if ((c >= '0' && c <= '9') || c == '.') return number();
    ok_ = false;
    return 0.0;
  }

  double number() {
    double v = 0.0;
    bool any = false;
    while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') {
      v = v * 10.0 + (double)(s_[pos_] - '0');
      ++pos_;
      any = true;
    }
    if (pos_ < s_.size() && s_[pos_] == '.') {
      ++pos_;
      double place = 0.1;
      while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') {
        v += (double)(s_[pos_] - '0') * place;
        place *= 0.1;
        ++pos_;
        any = true;
      }
    }
    if (!any) {
      ok_ = false;
      return 0.0;
    }
    return v;
  }

  const std::string& s_;
  size_t pos_ = 0;
  bool ok_ = true;
};

std::string format_number(double v) {
  if (std::fabs(v) < 5e-11) v = 0.0;
  char buf[512];
  std::snprintf(buf, sizeof(buf), "%.10f", v);
  std::string s(buf);
  size_t dot = s.find('.');
  if (dot != std::string::npos) {
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
  }
  return s;
}

bool is_math_trigger(const std::string& expr) {
  if (expr.empty()) return false;
  bool has_digit = false, has_op = false;
  for (unsigned char c : expr) {
    if (c >= '0' && c <= '9') {
      has_digit = true;
    } else if (c == '+' || c == '-' || c == '*' || c == '/') {
      has_op = true;
    } else if (c != '.' && c != '(' && c != ')') {
      return false;
    }
  }
  return has_digit && has_op;
}

}  // namespace

std::vector<Candidate> match_followers(const std::string& input, std::time_t now) {
  std::vector<Candidate> out;
  std::tm today{};
  localtime_r(&now, &today);

  auto tm_shifted = [&today](int days) {
    std::tm t = today;
    t.tm_mday += days;
    std::mktime(&t);
    return t;
  };

  if (input == "jintian" || input == "jt" || input == "riqi" || input == "rq") {
    out.push_back(follower(fmt_cn_date(today)));
    out.push_back(follower(fmt_dash_date(today)));
    out.push_back(follower(fmt_cn_month_day(today)));
    return out;
  }
  if (input == "mingtian" || input == "mt") {
    std::tm t = tm_shifted(1);
    out.push_back(follower(fmt_cn_date(t)));
    out.push_back(follower(fmt_dash_date(t)));
    return out;
  }
  if (input == "zuotian" || input == "zt") {
    std::tm t = tm_shifted(-1);
    out.push_back(follower(fmt_cn_date(t)));
    out.push_back(follower(fmt_dash_date(t)));
    return out;
  }
  if (input == "shijian" || input == "sj" || input == "xianzai" || input == "xz") {
    out.push_back(follower(fmt_hhmm(today)));
    out.push_back(follower(fmt_dash_date(today) + " " + fmt_hhmm(today)));
    return out;
  }
  if (input == "xingqi" || input == "xq") {
    static const char* const kWeekdays[7] = {"星期日", "星期一", "星期二", "星期三",
                                              "星期四", "星期五", "星期六"};
    int wd = today.tm_wday;
    if (wd < 0 || wd > 6) wd = 0;
    out.push_back(follower(kWeekdays[wd]));
    return out;
  }

  std::string expr;
  if (!input.empty() && input[0] == 'v')
    expr = input.substr(1);
  else
    expr = input;
  if (is_math_trigger(expr)) {
    ExprParser parser(expr);
    double value = 0.0;
    if (parser.parse(&value)) out.push_back(follower(format_number(value)));
  }
  return out;
}

std::vector<Candidate> match_followers(const std::string& input) {
  return match_followers(input, std::time(nullptr));
}

}  // namespace of
