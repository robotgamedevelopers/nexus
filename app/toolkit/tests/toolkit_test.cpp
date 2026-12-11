// nexus-tools unit tests. No clock, sockets, or network: the answers are the embedded catalog.
#include "app/toolkit/toolkit.h"
#include "app/broker/json.h"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

namespace {

int g_fails = 0;
int g_passes = 0;

void check(bool ok, const char* expr, const char* file, int line) {
    if (ok) {
        ++g_passes;
        return;
    }
    ++g_fails;
    std::fprintf(stderr, "%s:%d: FAILED: %s\n", file, line, expr);
}

#define CHECK(c) check((c), #c, __FILE__, __LINE__)

bool starts_with(const std::string& s, const char* prefix) {
    const std::string p(prefix);
    return s.size() >= p.size() && s.compare(0, p.size(), p) == 0;
}

nexus::app::toolkit::CallResult ask(const char* action, const char* tool, const char* name, bool full = false) {
    return nexus::app::toolkit::call_fields(action, tool, name, full);
}

void test_discovery() {
    struct Case {
        const char* action;
        const char* tool;
        const char* name;
        const char* want;
    };
    const Case cases[] = {
        {"catalog", "reserve", "set", "reserve.set"},
        {"catalog", "fleet", "up", "nexus_fleet up"},
        {"help", "secrets", "", "nova-secrets"},
        {"schema", "config", "", "CREATE"},
        {"show", "fleet", "audit", "---"},
        {"plays", "fleet", "", "audit"},
    };
    for (const Case& c : cases) {
        const auto out = ask(c.action, c.tool, c.name);
        CHECK(out.ok);
        CHECK(out.text.find(c.want) != std::string::npos);
    }
}

void test_refusals() {
    struct Case {
        const char* json;
        const char* want;
    };
    const Case cases[] = {
        {"{\"action\":\"show\",\"tool\":\"fleet\",\"name\":\"../schema.sql\"}", "unknown bundled fleet play or file"},
        {"{\"action\":\"up\",\"tool\":\"fleet\"}", "unsupported toolkit operation"},
        {"{\"action\":\"grant\",\"tool\":\"secrets\"}", "unsupported toolkit operation"},
        {"{\"action\":\"check\",\"tool\":\"sandbox\",\"name\":\"/bin/sh\"}", "unsupported toolkit operation"},
        {"{\"action\":\"probe\",\"tool\":\"sandbox\",\"name\":\"/bin/sh\"}", "unsupported toolkit operation"},
        {"{\"action\":\"probe\",\"tool\":\"sandbox\",\"path\":\"/bin/sh\"}", "invalid toolkit request"},
    };
    for (const Case& c : cases) {
        const auto out = nexus::app::toolkit::call_json(c.json);
        CHECK(!out.ok);
        CHECK(starts_with(out.text, c.want));
    }
}

void test_help_catalog() {
    const auto bare = ask("help", "", "");
    CHECK(bare.ok);
    const auto rows = ask("catalog", "", "", true);
    CHECK(rows.ok);
    // Every catalog row's family header and verb line is in bare help.
    std::size_t lines = 0;
    std::size_t at = 0;
    while (at < rows.text.size()) {
        std::size_t nl = rows.text.find('\n', at);
        if (nl == std::string::npos) nl = rows.text.size();
        const std::string line = rows.text.substr(at, nl - at);
        const std::size_t sp = line.find(' ');
        const std::size_t dash = line.find(" \xE2\x80\x94 ");
        if (sp != std::string::npos && dash != std::string::npos && sp < dash) {
            const std::string tool = line.substr(0, sp);
            const std::string verb = line.substr(sp + 1, dash - (sp + 1));
            const std::string header = tool + " (nova-" + tool + ")\n";
            CHECK(bare.text.find(header) != std::string::npos);
            CHECK(bare.text.find("  " + verb + ": ") != std::string::npos);
            const auto one = ask("help", tool.c_str(), "");
            CHECK(one.ok);
            CHECK(!one.text.empty());
            const auto verb_help = ask("help", tool.c_str(), verb.c_str());
            CHECK(verb_help.ok);
            CHECK(!verb_help.text.empty());
            ++lines;
        }
        if (nl == rows.text.size()) break;
        at = nl + 1;
    }
    CHECK(lines > 100u);
    const auto sprint = ask("help", "sprint", "");
    CHECK(sprint.ok);
    CHECK(sprint.text.find("nexus_sprint {\"action\":\"help\"}") != std::string::npos);
    CHECK(sprint.text.find("take: nexus_sprint take") != std::string::npos);
    const auto nope = ask("help", "nope", "");
    CHECK(!nope.ok);
    CHECK(nope.text.find("bus, cairn, config, fleet") != std::string::npos);
    CHECK(nope.text.find("sprint") != std::string::npos);
    const auto bad_verb = ask("help", "reserve", "nope");
    CHECK(!bad_verb.ok);
    CHECK(bad_verb.text.find("help, run, set, status") != std::string::npos);
    const auto rented = ask("help", "", "rented");
    CHECK(rented.ok);
    CHECK(rented.text.find("fleet rented: nexus_fleet rented") != std::string::npos);
}

void test_tools_json_enum() {
    const std::string path = std::string(NEXUS_REPO_ROOT) + "/drivers/rpc/nexus_rpc/tools.json";
    std::ifstream in(path);
    CHECK(in.good());
    std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    nexus::app::broker::JsonValue root;
    std::string why;
    CHECK(nexus::app::broker::parse_json(raw, root, why, true, 8u * 1024u * 1024u));
    const nexus::app::broker::JsonValue* tools = root.find("nexus_tools");
    CHECK(tools != nullptr);
    const nexus::app::broker::JsonValue* schema = tools != nullptr ? tools->find("inputSchema") : nullptr;
    const nexus::app::broker::JsonValue* props = schema != nullptr ? schema->find("properties") : nullptr;
    const nexus::app::broker::JsonValue* tool = props != nullptr ? props->find("tool") : nullptr;
    const nexus::app::broker::JsonValue* en = tool != nullptr ? tool->find("enum") : nullptr;
    CHECK(en != nullptr && en->is_array() && !en->array_val.empty());
    if (en == nullptr) return;
    const auto bare = ask("help", "", "");
    CHECK(bare.ok);
    for (const auto& v : en->array_val) {
        CHECK(v.is_string());
        const auto out = ask("help", v.string_val.c_str(), "");
        CHECK(out.ok);
        CHECK(!out.text.empty());
    }
}

void test_refusal_names_operations_and_parens() {
    for (const char* json : {"{\"action\":\"schema\"}", "{}"}) {
        const auto out = nexus::app::toolkit::call_json(json);
        CHECK(!out.ok);
        CHECK(out.text.find("schema with tool config") != std::string::npos);
        CHECK(out.text.find("help [tool] [name]") != std::string::npos);
    }
    const auto help = ask("help", "", "");
    CHECK(help.ok);
    std::size_t at = 0;
    while (at < help.text.size()) {
        std::size_t nl = help.text.find('\n', at);
        if (nl == std::string::npos) nl = help.text.size();
        const std::string line = help.text.substr(at, nl - at);
        int open = 0;
        int close = 0;
        for (char c : line) {
            if (c == '(') ++open;
            if (c == ')') ++close;
        }
        CHECK(open == close);
        if (nl == help.text.size()) break;
        at = nl + 1;
    }
    CHECK(help.text.find("schema: nexus_tools schema with tool config") != std::string::npos);
}

void test_default_answers_are_small() {
    constexpr std::size_t kCap = 16u * 1024u;
    const auto summary = ask("catalog", "", "");
    const auto all = ask("catalog", "", "", true);
    CHECK(summary.ok && all.ok);
    CHECK(summary.text.size() <= 4096u);
    CHECK(all.text.size() > kCap * 3u / 2u);
    for (const char* want : {"reserve:", "secrets:", "\"full\":true"}) {
        CHECK(summary.text.find(want) != std::string::npos);
    }
    const auto rows = ask("catalog", "reserve", "");
    CHECK(rows.ok);
    CHECK(rows.text.find("reserve.set") != std::string::npos);
    CHECK(rows.text.size() <= kCap);
    const auto cut = ask("show", "fleet", "README");
    const auto whole = ask("show", "fleet", "README", true);
    CHECK(cut.ok && whole.ok);
    CHECK(whole.text.size() > kCap);
    CHECK(cut.text.size() <= kCap + 256u);
    CHECK(cut.text.find("\"full\": true") != std::string::npos);
    CHECK(whole.text.compare(0, kCap / 2u, cut.text, 0, kCap / 2u) == 0);
    const auto small = ask("show", "fleet", "health");
    CHECK(small.ok);
    CHECK(!(small.text.find("full") != std::string::npos && small.text.size() <= kCap));
}

void test_fail_closed_no_spawn() {
    const auto plan = ask("plan", "fleet", "prompt");
    CHECK(!plan.ok);
    CHECK(starts_with(plan.text, "fleet controller refused"));
    const auto fleet_check = ask("check", "fleet", "");
    CHECK(!fleet_check.ok);
    CHECK(starts_with(fleet_check.text, "fleet controller refused"));
    const auto unknown = ask("plan", "fleet", "not-a-play");
    CHECK(!unknown.ok);
    CHECK(unknown.text == "unknown fleet operation or play");
    const auto probe = ask("probe", "sandbox", "");
    CHECK(!probe.ok);
    CHECK(starts_with(probe.text, "sandbox probe refused"));
    const auto sand = ask("check", "sandbox", "");
    CHECK(!sand.ok);
    CHECK(starts_with(sand.text, "sandbox check refused"));
    char arg0[] = "nexus-tools";
    char arg1[] = "mcp-call";
    char* argv[] = {arg0, arg1, nullptr};
    std::string out;
    std::string err;
    CHECK(nexus::app::toolkit::mcp_main(1, argv, "", out, err) == 2);
    const std::string body = "{\"action\":\"help\",\"tool\":\"reserve\"}";
    CHECK(nexus::app::toolkit::mcp_main(2, argv, body, out, err) == 0);
    CHECK(out.find("reserve (nova-reserve)") != std::string::npos);
    CHECK(err.empty());
    const std::string bad(4097, 'x');
    CHECK(nexus::app::toolkit::mcp_main(2, argv, bad, out, err) == 1);
    CHECK(starts_with(err, "invalid toolkit request"));
    const auto caps = nexus::app::toolkit::call_json("{\"Action\":\"catalog\",\"Tool\":\"reserve\",\"Name\":\"set\",\"Full\":false}");
    CHECK(caps.ok);
    CHECK(caps.text.find("reserve.set") != std::string::npos);
}

}  // namespace

int main() {
    test_discovery();
    test_refusals();
    test_help_catalog();
    test_tools_json_enum();
    test_refusal_names_operations_and_parens();
    test_default_answers_are_small();
    test_fail_closed_no_spawn();
    if (g_passes + g_fails == 0) {
        std::fprintf(stderr, "app_toolkit_test: no check ran\n");
        return 1;
    }
    std::printf("app_toolkit_test: %d checks, %d failed\n", g_passes + g_fails, g_fails);
    return g_fails == 0 ? 0 : 1;
}
