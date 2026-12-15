// nexus application, layer A7: nexus_source served by the broker. The shared source cases of
// tests/driver/tool_cases.json, which v1's two drivers answer word for word (drivers/claude/test/unit/tool-cases.test.ts,
// drivers/rpc/test_tool_cases.py), answered the same through McpServer; v1's own-file cases
// (drivers/claude/test/unit/house.test.ts); and the regular expressions, against what Python's re answers, with the
// patterns that hold a backtracking matcher answered at once. No real time, sockets or network.
#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "app/broker/source_regex.h"
#include "app/broker/source_tool.h"
#include "tests/check.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

#ifndef NEXUS_REPO_ROOT
#error "NEXUS_REPO_ROOT names the repository root, for tests/driver/tool_cases.json and its fixture"
#endif

namespace {

using namespace nexus::app::broker;
namespace fs = std::filesystem;

std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void spill(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << text;
}

fs::path fresh_tmp(const std::string& tag) {
#if defined(_WIN32)
    const int pid = _getpid();
#else
    const int pid = static_cast<int>(::getpid());
#endif
    const fs::path dir = fs::temp_directory_path() / ("nx-source-" + tag + "-" + std::to_string(pid));
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

CallerContext caller() {
    CallerContext c;
    c.ai_name = "emma";
    c.owner = "glenn";
    c.workspace_org = "mas-bandwidth";
    c.session_id = "sess-source";
    return c;
}

struct Answer {
    bool rpc_error = false;
    bool is_error = false;
    std::string text;
};

// One tools/call of nexus_source through the server, as an AI's MCP client sends it.
Answer call(McpServer& srv, const JsonValue& arguments) {
    static int id = 0;
    JsonValue req = JsonValue::make_object();
    req.set("jsonrpc", JsonValue::make_string("2.0"));
    req.set("id", JsonValue::make_int(++id));
    req.set("method", JsonValue::make_string("tools/call"));
    JsonValue params = JsonValue::make_object();
    params.set("name", JsonValue::make_string("nexus_source"));
    params.set("arguments", arguments);
    req.set("params", std::move(params));
    JsonValue resp;
    std::string why;
    Answer a;
    if (!parse_json(srv.handle_json(caller(), dump_json(req)), resp, why, false, 4u << 20)) {
        a.rpc_error = true;
        a.text = "unparsable response: " + why;
        return a;
    }
    if (const JsonValue* err = resp.find("error")) {
        a.rpc_error = true;
        err->get_string("message", a.text);
        return a;
    }
    const JsonValue* result = resp.find("result");
    if (result == nullptr) return Answer{true, true, "no result"};
    result->get_bool("isError", a.is_error);
    const JsonValue* content = result->find("content");
    if (content != nullptr && content->is_array() && !content->array_val.empty())
        content->array_val.front().get_string("text", a.text);
    return a;
}

Answer call(McpServer& srv, const std::string& args_json) {
    JsonValue args;
    std::string why;
    CHECK(parse_json(args_json, args, why));
    return call(srv, args);
}

BrokerConfig config_for(const std::string& source, std::string build = {}, std::string version = {}) {
    BrokerConfig cfg;
    cfg.directory.owner = "glenn";
    cfg.source = SourceBinding{source, std::move(build), std::move(version)};
    return cfg;
}

bool lists_source(const McpServer& srv) {
    for (const auto& t : srv.tools())
        if (t.name == "nexus_source") return true;
    return false;
}

// The runner of tool_cases.json's "about": the fixture copied to <tmp>/source, 'outside' files in <tmp>, 'links'
// made, 'large' files written; returns the source folder.
fs::path make_source(const fs::path& tmp, const JsonValue& spec) {
    const fs::path source = tmp / "source";
    std::string fixture;
    spec.get_string("fixture", fixture);
    fs::copy(fs::path(NEXUS_REPO_ROOT) / fixture, source, fs::copy_options::recursive);
    if (const JsonValue* outside = spec.find("outside"))
        for (const auto& kv : outside->object_val) spill(tmp / kv.first, kv.second.string_val);
    if (const JsonValue* links = spec.find("links"))
        for (const auto& kv : links->object_val) fs::create_symlink(kv.second.string_val, source / kv.first);
    if (const JsonValue* large = spec.find("large")) {
        for (const auto& kv : large->object_val) {
            std::string text;
            while (static_cast<std::int64_t>(text.size()) < kv.second.int_val) text += "turn\n";
            spill(source / kv.first, text);
        }
    }
    return source;
}

void test_shared_cases_word_for_word() {
    JsonValue all;
    std::string why;
    CHECK(parse_json(slurp(fs::path(NEXUS_REPO_ROOT) / "tests/driver/tool_cases.json"), all, why));
    const JsonValue* spec = all.find("source");
    CHECK(spec != nullptr);
    if (spec == nullptr) return;
    const fs::path tmp = fresh_tmp("cases");
    const fs::path source = make_source(tmp, *spec);
    std::string build, version;
    if (const JsonValue* server = spec->find("server")) {
        server->get_string("build", build);
        server->get_string("version", version);
    }
    McpServer srv(config_for(source.string(), build, version));
    CHECK(lists_source(srv));
    for (const auto& t : srv.tools())  // v1's schema (drivers/rpc/nexus_rpc/tools.json), parsed whole
        if (t.name == "nexus_source") CHECK(t.input_schema.find("properties") != nullptr &&
                                            t.input_schema.find("properties")->find("pattern") != nullptr);
    const JsonValue* cases = spec->find("cases");
    CHECK(cases != nullptr && cases->array_val.size() == 27);
    for (const JsonValue& c : cases->array_val) {
        std::string name, want, error, error_starts;
        c.get_string("name", name);
        const Answer a = call(srv, *c.find("arguments"));
        if (c.get_string("want", want)) {
            check::report(!a.rpc_error && !a.is_error && a.text == want, name.c_str(), __FILE__, __LINE__,
                          "got: " + a.text + "\nwant: " + want);
        } else if (c.get_string("error", error)) {
            check::report(!a.rpc_error && a.is_error && a.text == error, name.c_str(), __FILE__, __LINE__,
                          "got: " + a.text + "\nwant error: " + error);
        } else {
            c.get_string("error_starts", error_starts);
            check::report(!a.rpc_error && a.is_error && a.text.rfind(error_starts, 0) == 0, name.c_str(), __FILE__,
                          __LINE__, "got: " + a.text + "\nwant error starting: " + error_starts);
        }
    }
    fs::remove_all(tmp);
}

void test_offered_only_with_a_source() {
    BrokerConfig cfg;
    cfg.directory.owner = "glenn";
    McpServer srv(std::move(cfg));
    CHECK(!lists_source(srv));
    const Answer a = call(srv, R"({"action":"about"})");
    CHECK(a.rpc_error && a.text.find("unknown tool: nexus_source") != std::string::npos);
}

// house.test.ts's "nexus_source on its own": about without a build, a folder reached by a link, a folder gone,
// bounded output.
void test_on_its_own() {
    const fs::path tmp = fresh_tmp("own");
    const fs::path root = tmp / "source";
    fs::copy(fs::path(NEXUS_REPO_ROOT) / "tests/driver/source_fixture", root, fs::copy_options::recursive);
    {
        McpServer srv(config_for(root.string()));
        CHECK(call(srv, R"({"action":"about"})").text.rfind("build: unknown\nversion: 0.2.17\n", 0) == 0);
    }
    fs::create_directory_symlink(root, tmp / "via");
    {
        McpServer srv(config_for((tmp / "via").string()));
        const Answer a = call(srv, R"({"action":"list","path":"src"})");
        CHECK(!a.is_error && a.text == "turn.cpp\nwide.txt");
    }
    {
        McpServer srv(config_for((tmp / "gone").string()));
        const Answer a = call(srv, R"({"action":"list"})");
        CHECK(a.is_error && a.text.find("source folder") != std::string::npos);
    }
    McpServer srv(config_for(root.string(), "b1", "9.9.9"));
    std::string long_text;
    for (int i = 0; i < 1999; ++i) long_text += std::string(1000, 'y') + "\n";
    spill(root / "src/long.txt", long_text);
    const Answer long_read = call(srv, R"({"action":"read","path":"src/long.txt","limit":2000})");
    CHECK(!long_read.is_error && long_read.text.size() <= (1u << 20));
    const std::string last = long_read.text.substr(long_read.text.rfind('\n') + 1);
    check::report(last.rfind("(lines 1-", 0) == 0 && last.find(" of 1999; read on with offset ") != std::string::npos, "long read says how to read on", __FILE__, __LINE__, last.substr(0, 200) + " size " + std::to_string(long_read.text.size()));
    for (int i = 0; i < 250; ++i) {
        std::string n = std::to_string(i);
        n.insert(0, 3 - n.size(), '0');
        spill(root / "many" / ("f" + n + ".txt"), "hit\n");
    }
    const Answer hits = call(srv, R"({"action":"grep","pattern":"hit","path":"many"})");
    std::size_t rows = 1;
    for (const char ch : hits.text) rows += ch == '\n';
    CHECK(rows == 201);
    CHECK(hits.text.substr(hits.text.rfind('\n') + 1) == "(stopped at 200 matches; narrow the pattern or the path)");
    CHECK(call(srv, R"({"action":"about"})").text.rfind("build: b1\nversion: 9.9.9\n", 0) == 0);
    // v1's refusals of arguments a schema-respecting client never sends.
    CHECK(call(srv, R"({"action":"read","path":"src/turn.cpp","offset":0})").text ==
          "offset and limit are whole numbers from 1.");
    CHECK(call(srv, R"({"action":"read","path":"src/turn.cpp","limit":2.5})").text ==
          "offset and limit are whole numbers from 1.");
    CHECK(call(srv, R"({"action":"list","path":3})").text == "path is text, relative to the repository root.");
    CHECK(call(srv, R"({"action":"grep","pattern":3})").text == "grep needs a pattern (a regular expression).");
    CHECK(call(srv, R"({"action":"rm"})").text == "Unknown action \"rm\": use about, list, read or grep.");
    CHECK(call(srv, R"({})").text == "Unknown action \"\": use about, list, read or grep.");
    spill(root / "src/empty.txt", "");
    CHECK(call(srv, R"({"action":"read","path":"src/empty.txt"})").text == "(empty file)");
    fs::create_directories(root / "hollow");
    CHECK(call(srv, R"({"action":"list","path":"hollow"})").text == "(empty directory)");
    spill(root / "src/crlf.txt", "one\r\ntwo\r\n");
    CHECK(call(srv, R"({"action":"read","path":"src/crlf.txt"})").text == "     1\tone\n     2\ttwo");
    spill(root / "NEXUS-SOURCE", "commit abc\nversion \nchanges none\nfiles 3\n");
    {
        McpServer bare(config_for(root.string()));
        CHECK(call(bare, R"({"action":"about"})").text.rfind("build: unknown\nversion: unknown\ncommit: abc\n", 0) == 0);
    }
    fs::remove(root / "NEXUS-SOURCE");
    const Answer no_facts = call(srv, R"({"action":"about"})");
    CHECK(no_facts.is_error &&
          no_facts.text == "The source has no NEXUS-SOURCE file, so it cannot say which commit it was built from.");
    fs::remove_all(tmp);
}

// house.test.ts's "grep bounds catastrophic regex backtracking": v1 cut the JavaScript matcher off by a timeout; here
// no pattern can backtrack, so the line is answered, and answered right.
void test_no_catastrophic_backtracking() {
    const fs::path tmp = fresh_tmp("redos");
    const fs::path root = tmp / "source";
    fs::copy(fs::path(NEXUS_REPO_ROOT) / "tests/driver/source_fixture", root, fs::copy_options::recursive);
    spill(root / "src/redos.txt", std::string(40, 'a') + "!\n");
    spill(root / "src/wide-redos.txt", std::string(100000, 'x') + "\n");
    McpServer srv(config_for(root.string()));
    CHECK(call(srv, R"({"action":"grep","pattern":"(a+)+$","path":"src/redos.txt"})").text == "No matches.");
    CHECK(call(srv, R"({"action":"grep","pattern":"(x+x+)+y","path":"src/wide-redos.txt"})").text == "No matches.");
    CHECK(call(srv, R"({"action":"grep","pattern":"(.*)*(.*)*z","path":"src/wide-redos.txt"})").text == "No matches.");
    CHECK(call(srv, R"({"action":"grep","pattern":"(x+x+)+$","path":"src/wide-redos.txt"})").text ==
          "src/wide-redos.txt:1: " + std::string(300, 'x') + "\xE2\x80\xA6");
    fs::remove_all(tmp);
}

void test_regex_as_python_answers() {
    struct Case {
        const char* pattern;
        std::string text;
        bool want;  // re.search(pattern, text) in Python 3
    };
    const std::vector<Case> cases = {
        {"turn", "a turn here", true}, {"^int [a-z]+", "int turn = 0;", true}, {"^int [a-z]+", " int x", false},
        {"(a+)+$", "aaaa", true}, {"colou?r", "color", true}, {"colou?r", "colour", true},
        {"colou?r", "colouur", false}, {"a{2,3}b", "aab", true}, {"a{2,3}b", "ab", false}, {"a{2}", "xaax", true},
        {"a{,2}c", "c", true}, {"x{}", "x{}", true}, {"a{1", "a{1", true}, {"\\bturn\\b", "return", false},
        {"\\bturn\\b", "a turn.", true}, {"\\Bturn", "return", true}, {"[^a-z]", "abc", false},
        {"[^a-z]", "abC", true}, {"[]a]", "]", true}, {"[a-]", "-", true}, {"[\\d.]+$", "1.5", true},
        {"\\w+", "!!", false}, {"\\s", "a\tb", true}, {"(?i)TURN", "a turn", true}, {"(?i)[A-Z]x", "bx", true},
        {"(?:ab|cd)+e", "xcdabe", true}, {"(?P<n>a)b", "ab", true}, {"a|", "zzz", true}, {"^$", "", true},
        {"x*", "", true}, {"\xC3\xA9+", "caf\xC3\xA9\xC3\xA9", true}, {"\\u00e9", "\xC3\xA9", true},
        {"\\x41", "A", true}, {"a.c", "abc", true}, {"a.c", "ac", false}, {"(a|ab)(c|bcd)(d*)", "abcd", true},
        {"\\.", "a.b", true}, {"\\.", "ab", false}, {"a\\Z", "ba", true}, {"\\Aa", "ba", false},
        {"(a*)*b", "aaaac", false}, {"(?#c)x", "x", true}, {"()", "q", true}, {"a+?b", "aab", true},
        {"\\d\\D", "1a", true}, {"[\\w-]+@", "foo-bar@", true}, {"\\t", "a\tb", true},
        // The compat review's cases (working/v2w/compat-p-source.md): "{}" is the literal "{}"; \d is Unicode
        // unless (?a); (?a) makes \w \d \s \b ASCII; a repeat after a comment repeats what came before it;
        // \N{...} names and aliases; verbose mode and scoped flags as Python reads them.
        {"Foo{}", "Foo{}", true}, {"Foo{}", "Fooo", false}, {"b{}", "abc", false}, {"{}", "{}", true},
        {"\\d{1,3}", "\xD9\xA3", true}, {"(?a)\\d", "\xD9\xA3", false}, {"(?a)\\w", "\xC3\xA9", false},
        {"\\w", "\xC3\xA9", true}, {"(?a)\\bx", "\xC3\xA9x", true}, {"\\bx", "\xC3\xA9x", false},
        {"X(?#c)??Y", "Y", true}, {"a(?#c)*b", "b", true}, {"\\N{EM DASH}", "\xE2\x80\x94", true},
        {"\\N{em dash}", "\xE2\x80\x94", true}, {"\\N{LINE FEED}x", "x", false}, {"\\N{BOM}", "\xEF\xBB\xBF", true},
        {"\\N{CJK UNIFIED IDEOGRAPH-4E00}", "\xE4\xB8\x80", true}, {"\\N{HANGUL SYLLABLE GA}", "\xEA\xB0\x80", true},
        {"(?x) a b # c", "ab", true}, {"(?x) a b # c", "a b", false}, {"(?i:a)B", "Ab", false},
        {"(?i:a)B", "AB", true}, {"(?i)\\u212a", "k", true}, {"(?i)s", "\xC5\xBF", true}, {"(?ai)s", "\xC5\xBF", false},
        {"\\b", "", false}, {"\\B", "", true}, {"(?i)[^k]", "\xE2\x84\xAA", false},
    };
    for (const Case& c : cases) {
        source_regex::Regex re;
        std::string why;
        const bool compiled = re.compile(c.pattern, why);
        const bool got = compiled && re.search(source_regex::decode_utf8(c.text));
        check::report(compiled && got == c.want, c.pattern, __FILE__, __LINE__,
                      compiled ? "text: " + c.text : "refused: " + why);
    }
    // Python's own words for its errors, and ours for what is not regular.
    const std::vector<std::pair<const char*, const char*>> refused = {
        {"turn(", "missing ), unterminated subpattern at position 4"},
        {"*a", "nothing to repeat at position 0"},
        {"a**", "multiple repeat at position 2"},
        {"[a", "unterminated character set at position 0"},
        {"\\q", "bad escape \\q at position 0"},
        {"a{3,2}", "min repeat greater than max repeat at position 2"},
        {")", "unbalanced parenthesis at position 0"},
        {"x\\", "bad escape (end of pattern) at position 1"},
        {"a(?i)b", "global flags not at the start of the expression at position 1"},
        {"[z-a]", "bad character range z-a at position 1"},
        {"(?<=a)b", "lookaround is not supported: nexus matches in linear time at position 0"},
        {"(a)\\1", "backreferences are not supported: nexus matches in linear time at position 3"},
        {"a{1001}", "a repeat count over 1000 is not supported at position 1"},
        {"a*+", "an atomic group or possessive repeat is not supported: nexus matches in linear time at position 1"},
        {"(?>a)", "an atomic group or possessive repeat is not supported: nexus matches in linear time at position 0"},
        {"(?au)x", "bad inline flags: flags 'a', 'u' and 'L' are incompatible at position 4"},
        {"(?P<n>a)(?P<n>b)", "redefinition of group name 'n' as group 2; was group 1 at position 12"},
        {"(?<n>a)", "unknown extension ?<n at position 1"},
        {"\\N{NOPE}", "undefined character name 'NOPE' at position 0"},
        {"(?a)(?u)x", "ASCII and UNICODE flags are incompatible"},
        {"(\\1)", "cannot refer to an open group at position 1"},
        {"(?<=a+)b", "look-behind requires fixed-width pattern"},
        {"\\1(a)", "invalid group reference 1 at position 1"},
    };
    for (const auto& [pattern, want] : refused) {
        source_regex::Regex re;
        std::string why;
        check::report(!re.compile(pattern, why) && why == want, pattern, __FILE__, __LINE__, "got: " + why);
    }
    source_regex::Regex big;
    std::string why;
    CHECK(!big.compile("(a{1000}){1000}", why) && why.rfind("the pattern is too large", 0) == 0);
    std::string deep(300, '(');
    deep += std::string(300, ')');
    CHECK(!big.compile(deep, why) && why.find("nests deeper") != std::string::npos);
    CHECK(source_regex::decode_utf8("a\xFF" "b\xE2\x82") == std::u32string({U'a', 0xFFFD, U'b', 0xFFFD}));
}

}  // namespace

int main() {
    test_shared_cases_word_for_word();
    test_offered_only_with_a_source();
    test_on_its_own();
    test_no_catastrophic_backtracking();
    test_regex_as_python_answers();
    return check::finish("app_broker_source_test");
}
