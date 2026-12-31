#pragma once
// Minimal line-delimited JSON protocol (SPEC.md section 6). Header-only, no external deps.
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace of {

struct Candidate {
  std::string text;
  double score = 0.0;
  std::string source;  // "user" | "neural" | "lexicon"
  bool finished = true;  // neural only: beam ended on EOG (false = hit token cap)
  int consumed = 0;      // >0 when candidate only consumes a prefix of the input
};

// ---------------------------------------------------------------------------
// Minimal JSON value
// ---------------------------------------------------------------------------
struct Json {
  enum class Type { Null, Bool, Num, Str, Arr, Obj };
  Type type = Type::Null;
  bool boolean = false;
  double number = 0.0;
  std::string str;
  std::vector<Json> arr;
  std::vector<std::pair<std::string, Json>> obj;

  const Json* find(const std::string& key) const {
    for (const auto& kv : obj)
      if (kv.first == key) return &kv.second;
    return nullptr;
  }
  const std::string& as_str() const {
    static const std::string kEmpty;
    return type == Type::Str ? str : kEmpty;
  }
  double as_num(double dflt = 0.0) const { return type == Type::Num ? number : dflt; }
};

bool json_parse(const std::string& text, Json* out, std::string* err);
std::string json_dump(const Json& v);

// ---------------------------------------------------------------------------
// Requests
// ---------------------------------------------------------------------------
enum class Op { Ping, Query, Commit, Reset, Negative, SetFuzzy, Invalid };

struct QueryReq { int64_t req_id = 0; std::string context; std::string pinyin; int top_k = 5; };
struct CommitReq { std::string pinyin; std::string text; std::string context; };
struct NegativeReq { std::string pinyin; std::string text; };
struct SetFuzzyReq { uint32_t flags = 0; };

struct Request {
  Op op = Op::Invalid;
  QueryReq query;
  CommitReq commit;
  NegativeReq negative;
  SetFuzzyReq set_fuzzy;
  std::string error;  // non-empty when op == Invalid
};

inline Request parse_request(const std::string& line) {
  Request req;
  Json v;
  std::string err;
  if (!json_parse(line, &v, &err) || v.type != Json::Type::Obj) {
    req.error = err.empty() ? "malformed request" : err;
    return req;
  }
  const Json* op = v.find("op");
  if (!op || op->type != Json::Type::Str) {
    req.error = "missing \"op\"";
    return req;
  }
  if (op->str == "ping") { req.op = Op::Ping; return req; }
  if (op->str == "reset") { req.op = Op::Reset; return req; }
  if (op->str == "query") {
    req.op = Op::Query;
    if (const Json* j = v.find("req_id")) req.query.req_id = (int64_t)j->as_num();
    if (const Json* j = v.find("context")) req.query.context = j->as_str();
    if (const Json* j = v.find("pinyin")) req.query.pinyin = j->as_str();
    if (const Json* j = v.find("top_k"))
      if (j->type == Json::Type::Num && j->number >= 1) req.query.top_k = (int)j->number;
    return req;
  }
  if (op->str == "commit") {
    req.op = Op::Commit;
    if (const Json* j = v.find("pinyin")) req.commit.pinyin = j->as_str();
    if (const Json* j = v.find("text")) req.commit.text = j->as_str();
    if (const Json* j = v.find("context")) req.commit.context = j->as_str();
    return req;
  }
  if (op->str == "negative") {
    req.op = Op::Negative;
    if (const Json* j = v.find("pinyin")) req.negative.pinyin = j->as_str();
    if (const Json* j = v.find("text")) req.negative.text = j->as_str();
    return req;
  }
  if (op->str == "set_fuzzy") {
    req.op = Op::SetFuzzy;
    if (const Json* j = v.find("flags"))
      if (j->type == Json::Type::Num && j->number >= 0 && j->number <= 4294967295.0)
        req.set_fuzzy.flags = (uint32_t)j->number;
    return req;
  }
  req.error = "unknown op: " + op->str;
  return req;
}

// ---------------------------------------------------------------------------
// Responses
// ---------------------------------------------------------------------------
namespace detail {
inline Json jbool(bool b) { Json j; j.type = Json::Type::Bool; j.boolean = b; return j; }
inline Json jnum(double d) { Json j; j.type = Json::Type::Num; j.number = d; return j; }
inline Json jstr(std::string s) { Json j; j.type = Json::Type::Str; j.str = std::move(s); return j; }
inline Json jobj(std::vector<std::pair<std::string, Json>> m) {
  Json j; j.type = Json::Type::Obj; j.obj = std::move(m); return j;
}
inline Json jarr(std::vector<Json> a) { Json j; j.type = Json::Type::Arr; j.arr = std::move(a); return j; }

inline void append_utf8(std::string& out, uint32_t cp) {
  if (cp < 0x80) {
    out += (char)cp;
  } else if (cp < 0x800) {
    out += (char)(0xC0 | (cp >> 6));
    out += (char)(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    out += (char)(0xE0 | (cp >> 12));
    out += (char)(0x80 | ((cp >> 6) & 0x3F));
    out += (char)(0x80 | (cp & 0x3F));
  } else {
    out += (char)(0xF0 | (cp >> 18));
    out += (char)(0x80 | ((cp >> 12) & 0x3F));
    out += (char)(0x80 | ((cp >> 6) & 0x3F));
    out += (char)(0x80 | (cp & 0x3F));
  }
}

inline void append_number(std::string& out, double v) {
  char buf[32];
  auto res = std::to_chars(buf, buf + sizeof(buf), v);
  if (res.ec == std::errc()) out.append(buf, res.ptr);
  else out += "0";
}

inline std::string escape_string(const std::string& s) {
  std::string o;
  o.reserve(s.size() + 8);
  for (unsigned char c : s) {
    switch (c) {
      case '"': o += "\\\""; break;
      case '\\': o += "\\\\"; break;
      case '\b': o += "\\b"; break;
      case '\f': o += "\\f"; break;
      case '\n': o += "\\n"; break;
      case '\r': o += "\\r"; break;
      case '\t': o += "\\t"; break;
      default:
        if (c < 0x20) { char b[8]; std::snprintf(b, sizeof(b), "\\u%04x", c); o += b; }
        else o += (char)c;
    }
  }
  return o;
}
}  // namespace detail

inline std::string resp_ping_ok(bool model_loaded, size_t lexicon_entries) {
  return json_dump(detail::jobj({
      {"ok", detail::jbool(true)},
      {"model_loaded", detail::jbool(model_loaded)},
      {"lexicon_entries", detail::jnum((double)lexicon_entries)},
  }));
}

inline std::string resp_query_ok(int64_t req_id, const std::vector<Candidate>& candidates,
                                 double latency_ms) {
  std::vector<Json> cands;
  cands.reserve(candidates.size());
  for (const auto& c : candidates) {
    std::vector<std::pair<std::string, Json>> fields = {
        {"text", detail::jstr(c.text)},
        {"score", detail::jnum(c.score)},
        {"source", detail::jstr(c.source)},
    };
    if (c.consumed > 0) fields.emplace_back("consumed", detail::jnum((double)c.consumed));
    cands.push_back(detail::jobj(std::move(fields)));
  }
  return json_dump(detail::jobj({
      {"req_id", detail::jnum((double)req_id)},
      {"candidates", detail::jarr(std::move(cands))},
      {"latency_ms", detail::jnum(latency_ms)},
  }));
}

inline std::string resp_ok() {
  return json_dump(detail::jobj({{"ok", detail::jbool(true)}}));
}

inline std::string resp_error(const std::string& msg) {
  return json_dump(detail::jobj({
      {"ok", detail::jbool(false)},
      {"error", detail::jstr(msg)},
  }));
}

// ---------------------------------------------------------------------------
// Parser implementation
// ---------------------------------------------------------------------------
namespace detail {

struct Parser {
  const std::string& s;
  size_t p = 0;
  std::string* err;

  Parser(const std::string& str, std::string* e) : s(str), err(e) {}

  bool fail(const std::string& m) {
    if (err && err->empty()) *err = m;
    return false;
  }
  void skip_ws() {
    while (p < s.size() && (s[p] == ' ' || s[p] == '\t' || s[p] == '\n' || s[p] == '\r')) ++p;
  }
  bool expect(const char* lit) {
    size_t n = std::strlen(lit);
    if (s.compare(p, n, lit) != 0) return false;
    p += n;
    return true;
  }
  bool parse_value(Json& out);
  bool parse_string(std::string& out);
  bool parse_number(Json& out);
  bool parse_array(Json& out);
  bool parse_object(Json& out);
};

inline int hex_val(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

inline bool Parser::parse_value(Json& out) {
  skip_ws();
  if (p >= s.size()) return fail("unexpected end of input");
  char c = s[p];
  if (c == '{') return parse_object(out);
  if (c == '[') return parse_array(out);
  if (c == '"') {
    std::string t;
    if (!parse_string(t)) return false;
    out.type = Json::Type::Str;
    out.str = std::move(t);
    return true;
  }
  if (c == 't') {
    if (!expect("true")) return fail("bad literal");
    out.type = Json::Type::Bool;
    out.boolean = true;
    return true;
  }
  if (c == 'f') {
    if (!expect("false")) return fail("bad literal");
    out.type = Json::Type::Bool;
    out.boolean = false;
    return true;
  }
  if (c == 'n') {
    if (!expect("null")) return fail("bad literal");
    out.type = Json::Type::Null;
    return true;
  }
  if (c == '-' || (c >= '0' && c <= '9')) return parse_number(out);
  return fail("unexpected character");
}

inline bool Parser::parse_string(std::string& out) {
  if (p >= s.size() || s[p] != '"') return fail("expected string");
  ++p;
  out.clear();
  while (p < s.size()) {
    unsigned char c = (unsigned char)s[p++];
    if (c == '"') return true;
    if (c == '\\') {
      if (p >= s.size()) return fail("unterminated escape");
      char e = s[p++];
      switch (e) {
        case '"': out += '"'; break;
        case '\\': out += '\\'; break;
        case '/': out += '/'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'n': out += '\n'; break;
        case 'r': out += '\r'; break;
        case 't': out += '\t'; break;
        case 'u': {
          if (p + 4 > s.size()) return fail("short \\u escape");
          uint32_t cp = 0;
          for (int i = 0; i < 4; ++i) {
            int h = hex_val(s[p + i]);
            if (h < 0) return fail("bad \\u escape");
            cp = cp << 4 | (uint32_t)h;
          }
          p += 4;
          if (cp >= 0xD800 && cp <= 0xDBFF) {  // high surrogate: expect a low one
            if (p + 6 <= s.size() && s[p] == '\\' && s[p + 1] == 'u') {
              uint32_t lo = 0;
              bool ok = true;
              for (int i = 0; i < 4; ++i) {
                int h = hex_val(s[p + 2 + i]);
                if (h < 0) { ok = false; break; }
                lo = lo << 4 | (uint32_t)h;
              }
              if (ok && lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                p += 6;
              } else {
                cp = 0xFFFD;
              }
            } else {
              cp = 0xFFFD;
            }
          } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
            cp = 0xFFFD;  // lone low surrogate
          }
          append_utf8(out, cp);
          break;
        }
        default: return fail("bad escape");
      }
    } else if (c < 0x20) {
      return fail("raw control character in string");
    } else {
      out += (char)c;
    }
  }
  return fail("unterminated string");
}

inline bool Parser::parse_number(Json& out) {
  std::string num_str(s.substr(p));
  char* end = nullptr;
  errno = 0;
  double val = std::strtod(num_str.c_str(), &end);
  if (errno != 0 || end == num_str.c_str()) return fail("bad number");
  out.number = val;
  p += (size_t)(end - num_str.c_str());
  out.type = Json::Type::Num;
  return true;
}

inline bool Parser::parse_array(Json& out) {
  ++p;  // consume '['
  out.type = Json::Type::Arr;
  out.arr.clear();
  skip_ws();
  if (p < s.size() && s[p] == ']') { ++p; return true; }
  while (true) {
    Json v;
    if (!parse_value(v)) return false;
    out.arr.push_back(std::move(v));
    skip_ws();
    if (p >= s.size()) return fail("unterminated array");
    if (s[p] == ',') { ++p; continue; }
    if (s[p] == ']') { ++p; return true; }
    return fail("expected ',' or ']'");
  }
}

inline bool Parser::parse_object(Json& out) {
  ++p;  // consume '{'
  out.type = Json::Type::Obj;
  out.obj.clear();
  skip_ws();
  if (p < s.size() && s[p] == '}') { ++p; return true; }
  while (true) {
    skip_ws();
    if (p >= s.size() || s[p] != '"') return fail("expected object key");
    std::string key;
    if (!parse_string(key)) return false;
    skip_ws();
    if (p >= s.size() || s[p] != ':') return fail("expected ':'");
    ++p;
    Json v;
    if (!parse_value(v)) return false;
    out.obj.emplace_back(std::move(key), std::move(v));
    skip_ws();
    if (p >= s.size()) return fail("unterminated object");
    if (s[p] == ',') { ++p; continue; }
    if (s[p] == '}') { ++p; return true; }
    return fail("expected ',' or '}'");
  }
}

}  // namespace detail

inline bool json_parse(const std::string& text, Json* out, std::string* err) {
  if (err) err->clear();
  detail::Parser pr{text, err};
  Json v;
  if (!pr.parse_value(v)) return false;
  pr.skip_ws();
  if (pr.p != text.size()) return pr.fail("trailing data after JSON value");
  *out = std::move(v);
  return true;
}

inline std::string json_dump(const Json& v) {
  switch (v.type) {
    case Json::Type::Null: return "null";
    case Json::Type::Bool: return v.boolean ? "true" : "false";
    case Json::Type::Num: {
      std::string o;
      detail::append_number(o, v.number);
      return o;
    }
    case Json::Type::Str: {
      std::string o = "\"";
      o += detail::escape_string(v.str);
      o += '"';
      return o;
    }
    case Json::Type::Arr: {
      std::string o = "[";
      for (size_t i = 0; i < v.arr.size(); ++i) {
        if (i) o += ',';
        o += json_dump(v.arr[i]);
      }
      o += ']';
      return o;
    }
    case Json::Type::Obj: {
      std::string o = "{";
      for (size_t i = 0; i < v.obj.size(); ++i) {
        if (i) o += ',';
        o += '"';
        o += detail::escape_string(v.obj[i].first);
        o += "\":";
        o += json_dump(v.obj[i].second);
      }
      o += '}';
      return o;
    }
  }
  return "null";
}

}  // namespace of
