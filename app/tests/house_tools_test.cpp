// nexus_asked, nexus_rough_edge and nexus_source through the broker, and nexus_source grep's regular expressions.
// v1's own words are held by the parity suites (tests/behaviour/v1-parity/{asked,rough-edge,source}); this holds what
// they do not: which tools are offered, that a source call leaves the loop, and what a pattern may be.
// No clock, socket, process or network. Files stay under the working directory.
#include "app/broker/json.h"
#include "app/broker/line_regex.h"
#include "app/broker/mcp_server.h"
#include "tests/check.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#if !defined(_WIN32)
#include <sys/stat.h>
#endif

namespace {

using namespace nexus::app::broker;
namespace fs = std::filesystem;

CallerContext caller() {
    CallerContext c;
    c.ai_name = "emma";
    c.owner = "olive";
    c.workspace_org = "example-org";
    c.session_id = "7";
    return c;
}

BrokerConfig config() {
    BrokerConfig cfg;
    cfg.directory.owner = "olive";
    cfg.clock_ms = []() { return static_cast<std::uint64_t>(1700000000000ULL); };
    return cfg;
}

std::string request(const std::string& tool, const JsonValue& args) {
    static int next_id = 1;
    return "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(next_id++) +
           ",\"method\":\"tools/call\",\"params\":{\"name\":\"" + tool + "\",\"arguments\":" + dump_json(args) + "}}";
}

JsonValue object(const std::vector<std::pair<std::string, std::string>>& fields) {
    JsonValue out = JsonValue::make_object();
    for (const auto& kv : fields) out.set(kv.first, JsonValue::make_string(kv.second));
    return out;
}

struct Answer {
    bool result = false, error = false;
    std::string text;
};

Answer read(const std::string& raw) {
    Answer a;
    JsonValue doc;
    std::string why;
    if (!parse_json(raw, doc, why)) return a;
    const JsonValue* result = doc.find("result");
    const JsonValue* content = result != nullptr ? result->find("content") : nullptr;
    if (content == nullptr || !content->is_array() || content->array_val.empty()) return a;
    a.result = true;
    result->get_bool("isError", a.error);
    content->array_val[0].get_string("text", a.text);
    return a;
}

Answer call(McpServer& srv, const std::string& tool, const std::vector<std::pair<std::string, std::string>>& args) {
    return read(srv.handle_json(caller(), request(tool, object(args))));
}

bool offered(const McpServer& srv, const std::string& name) {
    for (const auto& t : srv.tools()) {
        if (t.name == name) return true;
    }
    return false;
}

void write_file(const fs::path& path, const std::string& bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << bytes;
}

fs::path fresh(const std::string& name) {
    const fs::path dir = fs::current_path() / "house-tools-work" / name;
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    return dir;
}

void test_no_house_and_no_source() {
    McpServer srv(config());
    CHECK(offered(srv, "nexus_asked"));
    CHECK(offered(srv, "nexus_rough_edge"));
    CHECK(!offered(srv, "nexus_source"));  // this build holds no source
    const Answer mine = call(srv, "nexus_rough_edge", {{"action", "mine"}});
    CHECK(mine.error && mine.text == "This server keeps no house (its log says why).");
    CHECK(!call(srv, "nexus_source", {{"action", "about"}}).result);  // an unknown tool, as any not offered
}

// The house reads its own files again: what an AI reported outlives the server.
void test_house_outlives_the_server() {
    BrokerConfig cfg = config();
    cfg.house_dir = fresh("house").string();
    {
        McpServer srv(cfg);
        CHECK(!call(srv, "nexus_rough_edge", {{"did", "a"}, {"happened", "b"}, {"expected", "c"}}).error);
    }
    McpServer again(cfg);
    const Answer mine = call(again, "nexus_rough_edge", {{"action", "mine"}});
    CHECK(!mine.error && mine.text.find(nexus::app::house::edgeId("a", "b")) != std::string::npos);
    CallerContext other = caller();
    other.ai_name = "rowan";
    const Answer theirs = read(again.handle_json(other, request("nexus_rough_edge", object({{"action", "mine"}}))));
    CHECK(theirs.text.find(nexus::app::house::edgeId("a", "b")) == std::string::npos);
}

void test_source_runs_off_the_loop() {
    const fs::path root = fresh("source");
    write_file(root / "src" / "a.txt", "if (x) {\n\nbad \xff byte\n");
    BrokerConfig cfg = config();
    cfg.source_dir = root.string();
    BrokerConfig::ToolWork held;
    BrokerConfig::AsyncToolAnswer finish;
    cfg.run_off_loop = [&](const CallerContext& who, const std::string& tool, BrokerConfig::ToolWork work,
                           BrokerConfig::AsyncToolAnswer answer) {
        CHECK(who.ai_name == "emma" && tool == "nexus_source");
        held = std::move(work);
        finish = std::move(answer);
        return true;
    };
    McpServer srv(cfg);
    CHECK(offered(srv, "nexus_source"));
    const JsonValue args = object({{"action", "grep"}, {"pattern", "if \\(x\\) {"}});
    std::string late;
    const std::string now = srv.handle_json(caller(), request("nexus_source", args), [&](std::string r) { late = std::move(r); });
    CHECK(now.empty() && late.empty() && held.run);  // nothing was read on the loop
    CHECK(held.limit_ms == 2000 && held.timed_out == "grep timed out after 2000 ms; narrow the pattern or the path.");
    if (!held.run) return;
    std::atomic<bool> stop{false};
    finish(held.run(stop));
    CHECK(read(late).text == "src/a.txt:1: if (x) {");
    stop = true;
    CHECK(held.run(stop).text == "The grep was stopped.");

    // A transport that takes no later reply is answered at once. A bad byte is shown as U+FFFD, never passed on.
    const Answer bad = call(srv, "nexus_source", {{"action", "grep"}, {"pattern", "bad"}});
    CHECK(!bad.error && bad.text == "src/a.txt:3: bad \xEF\xBF\xBD byte");
#if !defined(_WIN32)
    CHECK(::mkfifo((root / "pipe").c_str(), 0600) == 0);  // opening it would block for ever
    CHECK(call(srv, "nexus_source", {{"action", "read"}, {"path", "pipe"}}).error);
    CHECK(call(srv, "nexus_source", {{"action", "grep"}, {"pattern", "x"}, {"path", "pipe"}}).error);
    CHECK(call(srv, "nexus_source", {{"action", "grep"}, {"pattern", "x"}}).text == "src/a.txt:1: if (x) {");
#endif
}

const std::atomic<bool> kGoOn{false};

// "yes" and "no" are Python's re.search on the same line (v1 greps with it), checked with Python 3 when written.
void test_regex() {
    struct Case { const char* pattern; const char* line; bool yes; };
    const Case cases[] = {
        {"abc", "xabcx", true}, {"abc", "ab", false}, {"^b", "ab", false}, {"b$", "ab", true}, {"^$", "", true},
        {"^$", "a", false}, {"a.c", "abc", true}, {"a.c", "ac", false}, {"a|bc", "xbc", true}, {"(a|b)c", "ac", true},
        {"(a|b)c", "ab", false}, {"ab*c", "ac", true}, {"ab+c", "ac", false}, {"ab?c", "abbc", false},
        {"a{2}", "aa", true}, {"^a{2}$", "aaa", false}, {"^a{2,}$", "aaaa", true}, {"^a{2,3}$", "aaaa", false},
        {"^a{,2}$", "aa", true}, {"^a{,2}$", "aaa", false}, {"^(ab){2}$", "abab", true}, {"^(ab){2}$", "ab", false},
        {"x{", "x{", true}, {"{a}", "{a}", true}, {"a{b", "a{b", true}, {"a+?b", "aab", true},
        {"\\d+", "a9", true}, {"\\D", "99", false}, {"\\w", "-_", true}, {"\\W", "ab", false}, {"\\s", "a b", true},
        {"\\bint\\b", "print", false}, {"\\bint\\b", "an int x", true}, {"\\Bint", "print", true}, {"\\Aab\\Z", "ab", true},
        {"[a-c]+", "xbx", true}, {"[^a-c]", "abc", false}, {"[]x]", "]", true}, {"[^]]", "]", false}, {"[a-]", "-", true},
        {"[\\d.]", "a.", true}, {"a\\.b", "axb", false}, {"\\(\\)", "f()", true}, {"\xC3\xA9+", "caf\xC3\xA9", true},
        {"[\xC3\xA0-\xC3\xBF]", "caf\xC3\xA9", true}, {"x()y", "xy", true}, {"x(|)y", "xy", true}, {"()*", "a", true},
        {"(^)*b", "ab", true}, {"(a*)*b", "aab", true}, {"(a*)+$", "b", true}, {"(?:ab|c)d", "cd", true}, {"", "a", true},
        {"\\x41\\u0042", "AB", true}, {"[\\x30-\\x39]", "x7", true}, {"(?i)hello", "say HeLLo", true},
        {"(?i)[a-c]X", "Bx", true}, {"(?i)[^a]", "A", false}, {"(?i)k{2}", "kK", true}, {"[a-cb-e]", "e", true},
        {"[a-cb-e]", "f", false}, {"[ca-b]", "c", true},
    };
    for (const Case& c : cases) {
        LineRegex regex;
        std::string why;
        std::uint64_t steps = 0;
        const bool good = regex.compile(c.pattern, why);
        const bool yes = good && regex.search(c.line, steps, 1u << 20, kGoOn) == LineRegex::Hit::Yes;
        const bool holds = std::string(c.line).find(regex.required()) != std::string::npos;
        if (!good || yes != c.yes || (yes && !holds)) {
            std::fprintf(stderr, "regex /%s/ on \"%s\": %s%s required \"%s\"\n", c.pattern, c.line,
                         good ? (yes ? "yes" : "no") : "refused: ", why.c_str(), regex.required().c_str());
        }
        CHECK(good && yes == c.yes);
        CHECK(!yes || holds);  // else the search would pass over a line that matches
    }
    LineRegex regex;
    std::string why;
    CHECK(regex.compile("(a|b)hello+ world", why) && regex.required() == " world");
    for (const char* bad : {"a(", "a)", "*a", "a**", "[a", "[z-a]", "a{3,2}", "(?=a)", "a(?i)b", "(?x)a", "\\x4", "\\1", "\\q", "\\", "a{2000}"}) {
        CHECK(!regex.compile(bad, why) && !why.empty());
    }
}

// What would stop a backtracking engine, a recursive one or this one's own memory.
void test_regex_is_bounded() {
    LineRegex regex;
    std::string why;
    const std::string line = std::string(40, 'a') + "!";
    std::uint64_t steps = 0;
    CHECK(regex.compile("(a+)+$", why) && regex.search(line, steps, 1u << 20, kGoOn) == LineRegex::Hit::No);
    CHECK(steps < 1000);
    steps = 0;
    CHECK(regex.search(line, steps, 20, kGoOn) == LineRegex::Hit::Budget);
    CHECK(!regex.compile(std::string(3000, '('), why));
    CHECK(!regex.compile(std::string(5000, 'a'), why));
    CHECK(regex.compile(std::string(4096, 'a'), why));
    std::string nested = "a", empty = "()";
    for (int i = 0; i < 50; ++i) {
        nested = "(" + nested + "){1000}";
        empty = "(" + empty + "){1000}";
    }
    CHECK(!regex.compile(nested, why) && why == "its repeats are too large");
    CHECK(!regex.compile(empty, why) && why == "its repeats are too large");
}

// A class of many ranges in a repeat of many: the ranges are kept once, joined, and each look through them is counted.
void test_a_class_costs_what_it_costs() {
    LineRegex regex;
    std::string why, many = "[<";
    for (int i = 0; i < 2000; ++i) many += "\\w";
    CHECK(regex.compile("(?:" + many + "]{1000}){19}", why));
    CHECK(regex.bytes() < 2u * 1024u * 1024u);
    // 600 ranges that do not touch: ten looks for a character, not one and not 600.
    std::string apart = "[";
    for (int c = 0x100; c < 0x100 + 1200; c += 2) {
        apart.push_back(static_cast<char>(0xC0 | (c >> 6)));
        apart.push_back(static_cast<char>(0x80 | (c & 0x3F)));
    }
    std::uint64_t few = 0, lots = 0;
    const std::string line(1000, 'a');
    CHECK(regex.compile("[b]", why) && regex.search(line, few, 1u << 20, kGoOn) == LineRegex::Hit::No);
    CHECK(regex.compile(apart + "]", why) && regex.search(line, lots, 1u << 20, kGoOn) == LineRegex::Hit::No);
    CHECK(lots >= few + 9 * line.size() && lots <= few + 11 * line.size());
}

// A stop is seen inside one long line, not only between files.
void test_stop_inside_a_line() {
    LineRegex regex;
    std::string why;
    CHECK(regex.compile("a+b", why));
    const std::string line(1u << 20, 'a');
    std::atomic<bool> stop{false};
    std::uint64_t whole = 0;
    CHECK(regex.search(line, whole, std::uint64_t(1) << 40, stop) == LineRegex::Hit::No);
    std::uint64_t steps = 0;
    stop = true;
    CHECK(regex.search(line, steps, std::uint64_t(1) << 40, stop) == LineRegex::Hit::Stopped && steps == 0);
    stop = false;
    // Set while the search runs. Whichever comes first, the search ends; it says Stopped unless it had already ended.
    LineRegex::Hit hit = LineRegex::Hit::Yes;
    std::atomic<bool> begun{false};
    std::thread searching([&] {
        begun = true;
        do {
            steps = 0;
            hit = regex.search(line, steps, std::uint64_t(1) << 40, stop);
        } while (hit == LineRegex::Hit::No);
    });
    while (!begun) std::this_thread::yield();
    stop = true;
    searching.join();
    CHECK(hit == LineRegex::Hit::Stopped);
}

}  // namespace

int main() {
    test_no_house_and_no_source();
    test_house_outlives_the_server();
    test_source_runs_off_the_loop();
    test_regex();
    test_regex_is_bounded();
    test_a_class_costs_what_it_costs();
    test_stop_inside_a_line();
    return check::finish("app_house_tools_test");
}
