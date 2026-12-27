// Unit tests for Task 3a: JSON protocol, Lexicon index, UserDict persistence.
#include <sqlite3.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
#include <vector>

#include "lexicon.hpp"
#include "protocol.hpp"

using namespace of;

static int g_checks = 0;
static int g_failures = 0;

static void check(bool cond, const std::string& what) {
  ++g_checks;
  if (!cond) {
    ++g_failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}

static void check_str(const std::string& what, const std::string& got, const std::string& want) {
  ++g_checks;
  if (got != want) {
    ++g_failures;
    std::printf("FAIL %s: got [%s] want [%s]\n", what.c_str(), got.c_str(), want.c_str());
  }
}

// ---------------------------------------------------------------------------
// Protocol: request parsing
// ---------------------------------------------------------------------------
static void test_protocol_parse() {
  {
    Request r = parse_request(R"({"op":"ping"})");
    check(r.op == Op::Ping && r.error.empty(), "ping op");
  }
  {
    Request r = parse_request(R"({"op":"reset"})");
    check(r.op == Op::Reset, "reset op");
  }
  {
    // Chinese UTF-8, escaped quotes, escaped newline
    Request r = parse_request(
        "{\"op\":\"query\",\"req_id\":42,\"context\":\"他说\\\"你好\\\"\\n第二行\","
        "\"pinyin\":\"nihao\",\"top_k\":3}");
    check(r.op == Op::Query && r.error.empty(), "query op");
    check(r.query.req_id == 42, "query req_id");
    check_str("query context", r.query.context, "他说\"你好\"\n第二行");
    check_str("query pinyin", r.query.pinyin, "nihao");
    check(r.query.top_k == 3, "query top_k");
  }
  {
    Request r = parse_request(R"({"op":"query","pinyin":"x"})");
    check(r.op == Op::Query, "query defaults");
    check(r.query.req_id == 0 && r.query.top_k == 5, "query default req_id/top_k");
  }
  {
    Request r = parse_request(R"({"op":"commit","pinyin":"nihao","text":"你好"})");
    check(r.op == Op::Commit, "commit op");
    check_str("commit pinyin", r.commit.pinyin, "nihao");
    check_str("commit text", r.commit.text, "你好");
  }
  {
    Request r = parse_request(R"({"op":"frobnicate"})");
    check(r.op == Op::Invalid && !r.error.empty(), "unknown op -> invalid");
  }
  {
    Request r = parse_request(R"({"op":)");
    check(r.op == Op::Invalid && !r.error.empty(), "malformed json -> invalid");
  }
  {
    Request r = parse_request(R"([1,2,3])");
    check(r.op == Op::Invalid, "non-object request -> invalid");
  }
  {
    Request r = parse_request(R"({"op":"ping"} trailing)");
    check(r.op == Op::Invalid, "trailing data -> invalid");
  }
  {
    Request r = parse_request(R"({"op":"commit","pinyin":"aA","text":"x\/y"})");
    check_str("unicode escape", r.commit.pinyin, "aA");
    check_str("solidus escape", r.commit.text, "x/y");
  }
  {
    Request r = parse_request("{\"op\":\"ping\"}\r\n");
    check(r.op == Op::Ping, "CRLF tolerated");
  }
}

// ---------------------------------------------------------------------------
// Protocol: response serialization
// ---------------------------------------------------------------------------
static void test_protocol_serialize() {
  {
    std::string s = resp_ping_ok(true, 1234);
    Json j;
    std::string err;
    check(json_parse(s, &j, &err), "ping ok parseable: " + err);
    const Json* ok = j.find("ok");
    const Json* ml = j.find("model_loaded");
    const Json* n = j.find("lexicon_entries");
    check(ok && ok->type == Json::Type::Bool && ok->boolean, "ping ok true");
    check(ml && ml->type == Json::Type::Bool && ml->boolean, "ping model_loaded true");
    check(n && n->type == Json::Type::Num && n->number == 1234, "ping lexicon_entries");
  }
  {
    std::vector<Candidate> cands = {{"你好", 100.5, "lexicon"}, {"a\"b\nc", 2.25, "user"}};
    std::string s = resp_query_ok(7, cands, 1.5);
    Json j;
    std::string err;
    check(json_parse(s, &j, &err), "query response parseable: " + err);
    check(j.find("req_id") && j.find("req_id")->number == 7, "resp req_id");
    const Json* c = j.find("candidates");
    check(c && c->type == Json::Type::Arr && c->arr.size() == 2, "resp candidates");
    if (c && c->arr.size() == 2) {
      check_str("cand0 text", c->arr[0].find("text")->as_str(), "你好");
      check(c->arr[0].find("score")->number == 100.5, "cand0 score");
      check_str("cand0 source", c->arr[0].find("source")->as_str(), "lexicon");
      check_str("cand1 text", c->arr[1].find("text")->as_str(), "a\"b\nc");
      check(c->arr[1].find("score")->number == 2.25, "cand1 score");
      check_str("cand1 source", c->arr[1].find("source")->as_str(), "user");
    }
    check(j.find("latency_ms") && j.find("latency_ms")->number == 1.5, "resp latency_ms");
  }
  {
    Json j;
    std::string err;
    check(json_parse(resp_error("boom"), &j, &err), "error parseable");
    check(j.find("ok") && j.find("ok")->type == Json::Type::Bool && !j.find("ok")->boolean,
          "error ok false");
    check_str("error msg", j.find("error")->as_str(), "boom");
  }
  {
    Json j;
    std::string err;
    check(json_parse(resp_ok(), &j, &err), "ok parseable");
    check(j.find("ok") && j.find("ok")->boolean, "ok true");
  }
  {
    // control chars escape to \uXXXX and round-trip
    Json v;
    v.type = Json::Type::Str;
    v.str = std::string("a\x01z", 3);
    std::string s = json_dump(v);
    check_str("control escape", s, "\"a\\u0001z\"");
    Json j;
    std::string err;
    check(json_parse(s, &j, &err), "control roundtrip parse");
    check_str("control roundtrip", j.as_str(), v.str);
  }
  {
    // surrogate pair U+1F600
    Json j;
    std::string err;
    check(json_parse("\"\\ud83d\\ude00\"", &j, &err), "surrogate pair parse");
    check_str("surrogate pair utf8", j.as_str(), "\xf0\x9f\x98\x80");
  }
}

// ---------------------------------------------------------------------------
// Lexicon
// ---------------------------------------------------------------------------
static std::string write_temp_tsv() {
  static const char* kTsv =
      "nihao\t你好\t100\n"
      "nihao\t泥嚎\t5\n"
      "nihaoa\t你好啊\t50\n"
      "jintiantianqi\t今天天气\t9\n"
      "jintian\t今天\t20\n"
      "shanghai\t上海\t30\n"
      "xian\t西安\t7\n"
      "xian\t先\t40\n"
      "chifan\t吃饭\t15\n";
  std::string path = (std::filesystem::temp_directory_path() / "of_test_lexicon.tsv").string();
  std::ofstream f(path, std::ios::binary);
  f.write(kTsv, (std::streamsize)std::strlen(kTsv));
  return path;
}

static void check_cands(const std::vector<Candidate>& got,
                        const std::vector<std::string>& want_texts,
                        const std::vector<double>& want_scores, const std::string& what) {
  check(got.size() == want_texts.size(), what + " count");
  size_t n = std::min(got.size(), want_texts.size());
  for (size_t i = 0; i < n; ++i) {
    check_str(what + " text", got[i].text, want_texts[i]);
    check(std::fabs(got[i].score - want_scores[i]) < 1e-9, what + " score");
    check_str(what + " source", got[i].source, "lexicon");
  }
}

static void test_lexicon() {
  std::string path = write_temp_tsv();
  Lexicon lx;
  std::string err;
  check(lx.load(path, &err), "lexicon load: " + err);
  check(lx.size() == 9, "lexicon size");

  check_cands(lx.lookup_exact("nihao", 5), {"你好", "泥嚎"}, {100, 5}, "exact nihao");
  check_cands(lx.lookup_exact("zzz", 5), {}, {}, "exact miss");
  check_cands(lx.lookup_prefix("nihao", 10), {"你好啊"}, {50}, "prefix completions only");
  check_cands(lx.lookup("nihao", 5), {"你好", "你好啊", "泥嚎"}, {100, 50, 5},
              "lookup exact+prefix freq-sorted");
  check_cands(lx.lookup_jianpin("nh", 10), {"你好", "泥嚎"}, {100, 5}, "jianpin nh");
  check_cands(lx.lookup_jianpin("jttq", 10), {"今天天气"}, {9}, "jianpin jttq");
  check_cands(lx.lookup_jianpin("jt", 10), {"今天"}, {20}, "jianpin jt");
  check_cands(lx.lookup_jianpin("xian", 10), {"先", "西安"}, {40, 7}, "jianpin xian");
  check_cands(lx.lookup_jianpin("cf", 10), {"吃饭"}, {15}, "jianpin cf");

  check_str("initials nihao", Lexicon::initials_of("nihao"), "nh");
  check_str("initials xian", Lexicon::initials_of("xian"), "x");
  check_str("initials jintiantianqi", Lexicon::initials_of("jintiantianqi"), "jttq");
  check_str("initials zhongguo", Lexicon::initials_of("zhongguo"), "zg");
  check_str("initials shanghai", Lexicon::initials_of("shanghai"), "sh");
  check_str("initials fallback", Lexicon::initials_of("jttq"), "jttq");

  check(!lx.load("/nonexistent/nope.tsv", &err), "lexicon load failure");
  std::filesystem::remove(path);
}

static void test_lexicon_t9() {
  check(Lexicon::pinyin_char_to_t9('a') == '2' && Lexicon::pinyin_char_to_t9('c') == '2',
        "t9 map 2");
  check(Lexicon::pinyin_char_to_t9('d') == '3' && Lexicon::pinyin_char_to_t9('f') == '3',
        "t9 map 3");
  check(Lexicon::pinyin_char_to_t9('g') == '4' && Lexicon::pinyin_char_to_t9('i') == '4',
        "t9 map 4");
  check(Lexicon::pinyin_char_to_t9('j') == '5' && Lexicon::pinyin_char_to_t9('l') == '5',
        "t9 map 5");
  check(Lexicon::pinyin_char_to_t9('m') == '6' && Lexicon::pinyin_char_to_t9('o') == '6',
        "t9 map 6");
  check(Lexicon::pinyin_char_to_t9('p') == '7' && Lexicon::pinyin_char_to_t9('s') == '7',
        "t9 map 7");
  check(Lexicon::pinyin_char_to_t9('t') == '8' && Lexicon::pinyin_char_to_t9('v') == '8',
        "t9 map 8");
  check(Lexicon::pinyin_char_to_t9('w') == '9' && Lexicon::pinyin_char_to_t9('z') == '9',
        "t9 map 9");

  check_str("to_t9 nihao", Lexicon::to_t9_digits("nihao"), "64426");
  check_str("to_t9 zhongguo", Lexicon::to_t9_digits("zhongguo"), "94664486");
  check_str("to_t9 xian", Lexicon::to_t9_digits("xian"), "9426");
  check_str("to_t9 empty", Lexicon::to_t9_digits(""), "");

  static const char* kTsv =
      "nihao\t你好\t100\n"
      "nihao\t泥嚎\t5\n"
      "mihao\t米好\t7\n"
      "nihaoa\t你好啊\t50\n"
      "niuhao\t牛好\t9\n"
      "zhongguo\t中国\t80\n"
      "zhengzhou\t郑州\t30\n";
  std::string path =
      (std::filesystem::temp_directory_path() / "of_test_lexicon_t9.tsv").string();
  {
    std::ofstream f(path, std::ios::binary);
    f.write(kTsv, (std::streamsize)std::strlen(kTsv));
  }
  Lexicon lx;
  std::string err;
  check(lx.load(path, &err), "t9 lexicon load: " + err);

  check_cands(lx.lookup_t9("64426", 10), {"你好", "米好", "泥嚎", "你好啊"}, {100, 7, 5, 50},
              "t9 exact+prefix 64426");
  check_cands(lx.lookup_t9("64426", 2), {"你好", "米好"}, {100, 7}, "t9 top_k cap");
  check_cands(lx.lookup_t9("644262", 5), {"你好啊"}, {50}, "t9 exact nihaoa");
  check_cands(lx.lookup_t9("6442", 5), {"你好", "你好啊", "米好", "泥嚎"}, {100, 50, 7, 5},
              "t9 prefix-only 6442");
  check_cands(lx.lookup_t9("94664486", 3), {"中国"}, {80}, "t9 zhongguo");
  check_cands(lx.lookup_t9("943649468", 3), {"郑州"}, {30}, "t9 zhengzhou");
  check(lx.lookup_t9("2222", 5).empty(), "t9 miss");
  check(lx.lookup_t9("", 5).empty(), "t9 empty digits");
  check(lx.lookup_t9("64426", 0).empty(), "t9 top_k 0");

  std::vector<std::string> py = lx.t9_pinyin_candidates("64426", 8);
  check(py.size() == 2, "t9 pinyins 64426 count");
  if (py.size() == 2) {
    check_str("t9 pinyins 64426[0]", py[0], "nihao");
    check_str("t9 pinyins 64426[1]", py[1], "mihao");
  }
  std::vector<std::string> py1 = lx.t9_pinyin_candidates("64426", 1);
  check(py1.size() == 1 && py1[0] == "nihao", "t9 pinyins max_n cap");
  std::vector<std::string> py2 = lx.t9_pinyin_candidates("644262", 8);
  check(py2.size() == 1 && py2[0] == "nihaoa", "t9 pinyins nihaoa");
  check(lx.t9_pinyin_candidates("6442", 8).empty(), "t9 pinyins prefix-only miss");
  check(lx.t9_pinyin_candidates("", 8).empty(), "t9 pinyins empty digits");
  check(lx.t9_pinyin_candidates("64426", 0).empty(), "t9 pinyins max_n 0");

  std::filesystem::remove(path);
}

static void test_lexicon_composition() {
  static const char* kTsv =
      "jintian\t今天\t20\n"
      "tianqi\t天气\t15\n"
      "jin\t进\t100\n"
      "tian\t天\t80\n"
      "qi\t起\t70\n"
      "hao\t好\t50\n";
  std::string path = (std::filesystem::temp_directory_path() / "of_test_lexicon_dp.tsv").string();
  {
    std::ofstream f(path, std::ios::binary);
    f.write(kTsv, (std::streamsize)std::strlen(kTsv));
  }
  Lexicon lx;
  std::string err;
  check(lx.load(path, &err), "dp lexicon load: " + err);

  std::vector<Candidate> got = lx.lookup("jintiantianqi", 5);
  check(got.size() == 1, "dp jintiantianqi count");
  if (!got.empty()) {
    check_str("dp jintiantianqi text", got[0].text, "今天天气");
    check_str("dp jintiantianqi source", got[0].source, "lexicon");
  }

  std::vector<Candidate> got2 = lx.lookup("jintianhao", 5);
  check(got2.size() == 1, "dp jintianhao count");
  if (!got2.empty()) {
    check_str("dp jintianhao text", got2[0].text, "今天好");
    check_str("dp jintianhao source", got2[0].source, "lexicon");
  }

  check(lx.lookup("jtq", 5).empty(), "dp skips short input");
  check(lx.lookup("jintian tianqi", 5).empty(), "dp skips non-alpha input");
  std::filesystem::remove(path);
}

static void test_repetition_loop() {
  check(has_repetition_loop("这这这这"), "repetition 4 cjk");
  check(has_repetition_loop("哈哈哈哈"), "repetition 4 ha");
  check(has_repetition_loop("aaaa"), "repetition 4 ascii");
  check(has_repetition_loop("\xf0\x9f\x98\x80\xf0\x9f\x98\x80\xf0\x9f\x98\x80\xf0\x9f\x98\x80"),
        "repetition 4 emoji");
  check(has_repetition_loop("爱你爱你爱你"), "repetition 2-gram x3");
  check(has_repetition_loop("你爱你爱你爱"), "repetition 2-gram x3 shifted");
  check(has_repetition_loop("你好你好你好"), "repetition 2-gram x3 alt");
  check(has_repetition_loop("今天今天今天"), "repetition 2-gram x3 today");
  check(has_repetition_loop("abcabcabc"), "repetition 3-gram x3");
  check(has_repetition_loop("abcdabcdabcd"), "repetition 4-gram x3");
  check(!has_repetition_loop("你好啊"), "no repetition");
  check(!has_repetition_loop("哈哈哈"), "3 repeated codepoints not a loop");
  check(!has_repetition_loop("你好好好"), "3 identical after different char not a loop");
  check(!has_repetition_loop("开心开心"), "2-gram x2 not a loop");
  check(!has_repetition_loop("慢慢来"), "duplicate char pair not a loop");
  check(!has_repetition_loop(""), "empty has no loop");
}

static void test_count_syllables() {
  Lexicon lx;
  check(lx.count_syllables("ranhou") == 2, "syllables ranhou");
  check(lx.count_syllables("fangjinqu") == 3, "syllables fangjinqu");
  check(lx.count_syllables("jintiantianqizhenhao") == 6, "syllables jintiantianqizhenhao");
  check(lx.count_syllables("jttqzh") == 0, "syllables jianpin -> 0");
  check(lx.count_syllables("shiu") == 0, "syllables typo -> 0");
  check(lx.count_syllables("github") == 0, "syllables english -> 0");
  check(lx.count_syllables("") == 0, "syllables empty -> 0");
}

static void test_unexpected_punct() {
  check(has_unexpected_punct("解图，即图"), "punct fullwidth comma");
  check(has_unexpected_punct("和纳明星，阿根廷"), "punct mid sentence");
  check(has_unexpected_punct("玩：游"), "punct fullwidth colon");
  check(has_unexpected_punct("hello, world"), "punct ascii comma");
  check(has_unexpected_punct("“你好”"), "punct curly quotes");
  check(!has_unexpected_punct("截图"), "no punct cjk");
  check(!has_unexpected_punct("hello world"), "no punct ascii");
  check(!has_unexpected_punct(""), "empty no punct");
}

// ---------------------------------------------------------------------------
// UserDict
// ---------------------------------------------------------------------------
static std::string temp_db_path() {
  std::string name = "of_test_userdict_" + std::to_string((long)getpid()) + ".db";
  return (std::filesystem::temp_directory_path() / name).string();
}

static void test_userdict() {
  std::string path = temp_db_path();
  std::filesystem::remove(path);
  std::string err;
  {
    UserDict d(path);
    check(d.open(&err), "userdict open: " + err);
    check(d.record_commit("nihao", "你好", &err), "commit 1: " + err);
    check(d.record_commit("nihao", "你好", &err), "commit 2");
    check(d.record_commit("nihao", "你好", &err), "commit 3");
    check(d.record_commit("nihao", "泥嚎", &err), "commit 4");
    check(d.record_commit("jintian", "今天", &err), "commit 5");
    check(!d.record_commit("", "x", &err), "empty pinyin rejected");

    std::vector<Candidate> got = d.query("nihao", 5);
    check(got.size() == 2, "userdict nihao count");
    if (got.size() == 2) {
      check_str("userdict word0", got[0].text, "你好");
      check(std::fabs(got[0].score - 3.0) < 0.05, "boost by count");
      check_str("userdict word1", got[1].text, "泥嚎");
      check_str("userdict source", got[0].source, "user");
    }
    check(d.query("meiyou", 5).empty(), "userdict miss");
  }
  {
    // persistence across reopen
    UserDict d(path);
    check(d.open(&err), "userdict reopen: " + err);
    std::vector<Candidate> got = d.query("nihao", 5);
    check(got.size() == 2 && got[0].text == "你好" && got[1].text == "泥嚎",
          "userdict persistence");
  }
  {
    // recency decay: 泥嚎 count 3 backdated 100 days loses to fresh 你好 count 1
    UserDict d(path);
    check(d.open(&err), "userdict open2: " + err);
    sqlite3* raw = nullptr;
    check(sqlite3_open(path.c_str(), &raw) == SQLITE_OK, "raw sqlite open");
    check(sqlite3_exec(raw, "DELETE FROM user_words;", nullptr, nullptr, nullptr) == SQLITE_OK,
          "reset rows");
    sqlite3_close(raw);

    check(d.record_commit("nihao", "你好", &err), "recommit 你好");
    check(d.record_commit("nihao", "泥嚎", &err), "recommit 泥嚎 x1");
    check(d.record_commit("nihao", "泥嚎", &err), "recommit 泥嚎 x2");
    check(d.record_commit("nihao", "泥嚎", &err), "recommit 泥嚎 x3");

    check(sqlite3_open(path.c_str(), &raw) == SQLITE_OK, "raw sqlite open2");
    check(sqlite3_exec(raw, "UPDATE user_words SET last_used = last_used - 100 * 86400"
                            " WHERE word = '泥嚎';",
                       nullptr, nullptr, nullptr) == SQLITE_OK,
          "backdate 泥嚎");
    sqlite3_close(raw);

    std::vector<Candidate> got = d.query("nihao", 5);
    check(got.size() == 2, "decay count");
    if (got.size() == 2) {
      check_str("decay winner", got[0].text, "你好");
      check(std::fabs(got[0].score - 1.0) < 0.05, "decay fresh score");
      check_str("decay loser", got[1].text, "泥嚎");
      double want = 3.0 * std::pow(0.5, 100.0 / 30.0);
      check(std::fabs(got[1].score - want) < 1e-6, "decay backdated score");
    }
    check(d.record_commit("nihao", "你好", &err), "recommit 你好 again");
    std::vector<Candidate> got2 = d.query("nihao", 5);
    check(got2.size() == 2 && got2[0].text == "你好" &&
              std::fabs(got2[0].score - 2.0) < 0.05,
          "increment boost");
  }
  std::filesystem::remove(path);
}

static void test_mature_ime_features() {
  static const char* kTsv =
      "xi\t西\t500\n"
      "an\t安\t300\n"
      "xian\t先\t1000\n"
      "xian\t西安\t200\n"
      "jiao\t交\t600\n"
      "jiao\t叫\t550\n"
      "nan\t难\t400\n"
      "nan\t男\t350\n"
      "jiaonan\t较难\t120\n"
      "jiaonangxilie\t胶囊系列\t90\n"
      "zhengtishang\t整体上\t28035\n"
      "zhenhuishi\t真会是\t100\n";
  std::string tsv_path =
      (std::filesystem::temp_directory_path() / "of_test_mature.tsv").string();
  {
    std::ofstream f(tsv_path, std::ios::binary);
    f.write(kTsv, (std::streamsize)std::strlen(kTsv));
  }
  Lexicon lx;
  std::string err;
  check(lx.load(tsv_path, &err), "mature lexicon load: " + err);

  // 1) approx_syllables handles trailing incomplete consonant, apostrophes, and Jianpin.
  check(lx.approx_syllables("zhengtis") == 3, "approx_syllables zhengtis == 3");
  check(lx.approx_syllables("xi'an") == 2, "approx_syllables xi'an == 2");
  check(lx.approx_syllables("zts") == 3, "approx_syllables zts == 3");

  // 2) Apostrophe separator filters out 1-char "先" and returns "西安".
  auto xian_ap = lx.lookup_exact("xi'an", 5);
  check(xian_ap.size() == 1 && xian_ap[0].text == "西安", "xi'an -> 西安 (not 先)");

  // 3) Progressive leading-syllable fallback on "jiaonan" returns "交","叫" with consumed=4.
  auto partial = lx.lookup_partial_prefixes("jiaonan", 10);
  check(partial.size() >= 2 && partial[0].text == "交" && partial[0].consumed == 4 &&
            partial[1].text == "叫" && partial[1].consumed == 4,
        "partial prefixes jiaonan -> 交(4), 叫(4)");
  auto partial_ap = lx.lookup_partial_prefixes("jiao'nan", 10);
  check(!partial_ap.empty() && partial_ap[0].text == "交" && partial_ap[0].consumed == 5,
        "partial prefixes jiao'nan consumes apostrophe (5)");

  // 4) T9 partial prefix fallback on "5426626" ("jiaonan").
  auto t9_part = lx.lookup_t9_partial_prefixes("5426626", 10);
  check(!t9_part.empty() && t9_part[0].text == "交" && t9_part[0].consumed == 4,
        "t9 partial prefixes 5426626 -> 交(4)");

  // 5) Cross-mode UserDict learning: commit via T9 digits "943648474264" -> "整体上",
  // then query via 26-key prefix "zhengtis", Jianpin "zts", and T9 prefix "94364847".
  std::string db_path = temp_db_path() + ".mature";
  std::filesystem::remove(db_path);
  {
    UserDict ud(db_path);
    check(ud.open(&err), "mature userdict open: " + err);
    check(ud.record_commit("943648474264", "整体上", &err, &lx), "t9 commit 整体上 x1");
    check(ud.record_commit("zhengtis", "整体上", &err, &lx), "prefix commit 整体上 x2");
    check(ud.record_commit("zts", "整体上", &err, &lx), "jp commit 整体上 x3");

    auto ex_py = ud.query("zhengtishang", 5);
    check(ex_py.size() == 1 && ex_py[0].text == "整体上" && std::fabs(ex_py[0].score - 3.0) < 0.1,
          "all 3 commits merged into canonical zhengtishang");

    std::vector<Candidate> u_ex, u_fz;
    ud.query_smart("zhengtis", 5, &u_ex, &u_fz);
    check(u_ex.empty() && !u_fz.empty() && u_fz[0].text == "整体上",
          "query_smart prefix zhengtis -> 整体上");

    ud.query_smart("zts", 5, &u_ex, &u_fz);
    check(!u_fz.empty() && u_fz[0].text == "整体上", "query_smart jianpin zts -> 整体上");

    std::vector<Candidate> t9_ex, t9_pre;
    ud.query_t9("94364847", 5, &t9_ex, &t9_pre);
    check(!t9_pre.empty() && t9_pre[0].text == "整体上", "query_t9 prefix 94364847 -> 整体上");
  }

  // 6) Protocol serialization includes `consumed` only when > 0.
  {
    std::vector<Candidate> cs = {{"较难", 2.5, "lexicon", true, 0},
                                 {"交", 1.2, "lexicon", true, 4}};
    std::string s = resp_query_ok(9, cs, 0.5);
    Json j;
    check(json_parse(s, &j, &err), "consumed resp parse");
    const Json* arr = j.find("candidates");
    check(arr && arr->arr.size() == 2, "consumed resp count");
    if (arr && arr->arr.size() == 2) {
      check(arr->arr[0].find("consumed") == nullptr, "consumed=0 omitted");
      check(arr->arr[1].find("consumed") && arr->arr[1].find("consumed")->number == 4,
            "consumed=4 serialized");
    }
  }

  std::filesystem::remove(db_path);
  std::filesystem::remove(tsv_path);
}

int main() {
  test_protocol_parse();
  test_protocol_serialize();
  test_lexicon();
  test_lexicon_t9();
  test_lexicon_composition();
  test_repetition_loop();
  test_count_syllables();
  test_unexpected_punct();
  test_userdict();
  test_mature_ime_features();
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
