// nexus application, layer A7: nexus_bus_status name and show sessions, ported from v1 (Hub::busStatus; v1 PRs #1134,
// #1209, #1213). Mock directory host and process runner only: no time, sockets or network.
#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "app/broker/session_directory.h"
#include "tests/check.h"

#include <map>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::broker;

class RecordingProcessRunner final : public ProcessRunner {
public:
    std::vector<CommandSpec> specs;
    CommandOutput run(const CommandSpec& spec, int, std::string_view) override {
        specs.push_back(spec);
        CommandOutput out;
        out.exit_code = 0;
        out.stdout_text = "nova-bus answered";
        return out;
    }
};

class FakeDirectory final : public SessionDirectoryHost {
public:
    std::vector<SessionListing> rows;
    std::vector<std::string> ais = {"ada", "bo", "emma"};
    struct Named { std::string ai, session_id, name; };
    std::vector<Named> named;
    bool refuse_next = false;

    std::vector<SessionListing> open_sessions() const override { return rows; }
    bool is_nexus_ai(std::string_view name) const override {
        for (const auto& a : ais) if (a == name) return true;
        return false;
    }
    bool name_session(const std::string& ai, const std::string& session_id, const std::string& name,
                      std::string& why) override {
        if (refuse_next) { why = "store busy"; return false; }
        named.push_back({ai, session_id, name});
        for (auto& r : rows) if (r.ai == ai && std::to_string(r.id) == session_id) r.name = name;
        return true;
    }
};

std::string call(McpServer& srv, const CallerContext& caller, int id, const std::string& args, bool& is_err) {
    const std::string rpc = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) +
                            ",\"method\":\"tools/call\",\"params\":{\"name\":\"nexus_bus_status\",\"arguments\":" + args +
                            "}}";
    const std::string reply = srv.handle_json(caller, rpc);
    JsonValue doc;
    std::string why;
    is_err = true;
    if (!parse_json(reply, doc, why)) return "unparsed: " + reply;
    const JsonValue* res = doc.find("result");
    if (!res) return "no result: " + reply;
    is_err = false;
    res->get_bool("isError", is_err);
    const JsonValue* content = res->find("content");
    std::string txt;
    if (content && content->is_array() && !content->array_val.empty()) content->array_val[0].get_string("text", txt);
    return txt;
}

bool has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

void test_name_from_text() {
    CHECK(session_name_from_text("  Fix The BUILD \nsecond line") == "fix the build");
    CHECK(session_name_from_text("\n \t\r\n  Ada Lovelace") == "ada lovelace");
    CHECK(session_name_from_text(" \n\t ").empty());
    // At most 48 characters, cut between UTF-8 sequences with an ellipsis; non-ASCII left as it is.
    CHECK(session_name_from_text(std::string(60, 'A')) == std::string(48, 'a') + "…");
    std::string accents;
    for (int i = 0; i < 50; ++i) accents += "É";
    std::string want;
    for (int i = 0; i < 48; ++i) want += "É";
    CHECK(session_name_from_text(accents) == want + "…");
    CHECK(session_name_from_text(std::string(48, 'b')) == std::string(48, 'b'));
}

void test_format_show_sessions() {
    std::vector<SessionListing> rows;
    rows.push_back({7, "bo", "Tests", "opus (claude-opus-5-5)", "low"});
    rows.push_back({3, "ada", "", "", ""});
    rows.push_back({5, "ada", "two\twords\nhere", "sonnet", "high"});
    const std::string all = format_show_sessions(rows, "*", 0);
    CHECK(all == "ID\tAI\tTab name\tAddress\tModel\tEffort\n"
                 "3\tada\tnew session\tnexus-ada-3\tdefault\tdefault\n"
                 "5\tada\ttwo words here\tnexus-ada-5\tsonnet\thigh\n"
                 "7\tbo\tTests\tnexus-bo-7\topus (claude-opus-5-5)\tlow");
    CHECK(format_show_sessions(rows, "ada", 3) ==
          "ID\tAI\tTab name\tAddress\tModel\tEffort\n5\tada\ttwo words here\tnexus-ada-5\tsonnet\thigh");
    CHECK(format_show_sessions(rows, "*", 7) == "ID\tAI\tTab name\tAddress\tModel\tEffort");

    // 32 a page; the full page says where the next starts, and the next page goes on from there.
    std::vector<SessionListing> many;
    for (std::uint64_t id = 100; id > 60; --id) many.push_back({id, "emma", "s", "m", "e"});  // 61..100, unordered
    const std::string page1 = format_show_sessions(many, "*", 0);
    CHECK(has(page1, "\n61\temma\t"));
    CHECK(has(page1, "\n92\temma\t"));
    CHECK(!has(page1, "\n93\temma\t"));
    CHECK(has(page1, "\nMore sessions: repeat with after=92"));
    const std::string page2 = format_show_sessions(many, "*", 92);
    CHECK(has(page2, "\n93\temma\t") && has(page2, "\n100\temma\t"));
    CHECK(!has(page2, "More sessions"));
}

void test_mcp_name_and_show_sessions() {
    RecordingProcessRunner runner;
    FakeDirectory dir;
    dir.rows = {{2, "ada", "", "opus (claude-opus-5-5)", "low"}, {4, "bo", "build", "", ""}, {9, "ghost", "x", "", ""}};
    BrokerConfig cfg;
    cfg.process_runner = &runner;
    cfg.session_directory = &dir;
    McpServer srv(std::move(cfg));
    CallerContext ada{"ada", "glenn", "robotgamedevelopers", false, "2", false, {}, {}, ""};
    bool is_err = false;

    // The tool advertises both actions.
    const std::string list = srv.handle_json(ada, R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})");
    CHECK(has(list, "show sessions") && has(list, "\"after\""));
    CHECK(has(list, "Last session ID seen with show sessions."));
    CHECK(has(list, "a session /merge made is named \\\"merged\\\" until you name it."));

    // name: the caller's own session, cut and lowercased, answered as v1 answers it.
    std::string out = call(srv, ada, 2, R"({"action":"name","text":"  Port The SESSION Names\nmore"})", is_err);
    CHECK(!is_err);
    CHECK(out == "This session is named \"port the session names\": its AI's session menu shows it.");
    CHECK(dir.named.size() == 1 && dir.named[0].ai == "ada" && dir.named[0].session_id == "2" &&
          dir.named[0].name == "port the session names");

    // show sessions: every nexus AI's open tabs (ghost is no nexus AI), then one AI's, then after.
    out = call(srv, ada, 3, R"({"action":"show sessions"})", is_err);
    CHECK(!is_err);
    CHECK(out == "ID\tAI\tTab name\tAddress\tModel\tEffort\n"
                 "2\tada\tport the session names\tnexus-ada-2\topus (claude-opus-5-5)\tlow\n"
                 "4\tbo\tbuild\tnexus-bo-4\tdefault\tdefault");
    out = call(srv, ada, 4, R"({"action":"show sessions","name":"bo"})", is_err);
    CHECK(!is_err && has(out, "nexus-bo-4") && !has(out, "nexus-ada-2"));
    out = call(srv, ada, 5, R"({"action":"show sessions","after":"2"})", is_err);
    CHECK(!is_err && has(out, "nexus-bo-4") && !has(out, "nexus-ada-2"));
    out = call(srv, ada, 6, R"({"action":"show sessions","name":"nobody"})", is_err);
    CHECK(!is_err && out == "No such Nexus AI.");  // the server's answer, never an error (v1 bus-sender.ts)

    // Never the host nova-bus: these two actions are the broker's own.
    CHECK(runner.specs.empty());

    // Refusals, each before the host is asked.
    const std::size_t named_before = dir.named.size();
    const std::vector<std::string> bad_names = {
        R"({"action":"name"})",
        R"({"action":"name","text":"   \n  "})",
        R"({"action":"name","text":"Clear"})",
        R"({"action":"name","text":"x","after":"1"})",
        R"({"action":"name","text":"evil\u202ename"})",
        R"({"action":"name","text":"bell\u0007"})",
        std::string(R"({"action":"name","text":")") + std::string(1025, 'a') + "\"}",
        [] { std::string t; for (int i = 0; i < 1025; ++i) t += "\u00e9"; return R"({"action":"name","text":")" + t + "\"}"; }(),
    };
    int id = 10;
    for (const auto& bad : bad_names) {
        (void)call(srv, ada, ++id, bad, is_err);
        CHECK(is_err);
    }
    CHECK(dir.named.size() == named_before);
    out = call(srv, ada, 30, R"({"action":"name","text":"Clear"})", is_err);
    CHECK(!is_err && out == "Give the name as some words.");
    // after belongs to show sessions alone, whatever the action (v1 bus-sender.ts:45).
    out = call(srv, ada, 31, R"({"action":"who","after":"3"})", is_err);
    CHECK(is_err && out == "Only show sessions takes after.");
    out = call(srv, ada, 32, R"({"action":"name","text":"x","after":"3"})", is_err);
    CHECK(is_err && out == "Only show sessions takes after.");
    out = call(srv, ada, 33, R"({"action":"show sessions","after":"4a"})", is_err);
    CHECK(is_err && out == "List tabs with an optional AI name and last session ID.");
    // Twenty digits past 2^64-1: the server's own answer.
    out = call(srv, ada, 34, R"({"action":"show sessions","after":"99999999999999999999"})", is_err);
    CHECK(!is_err && out == "Invalid session ID.");
    for (const auto& bad : std::vector<std::string>{
             R"({"action":"show sessions","text":"x"})",
             R"({"action":"show sessions","name":"-bad"})",
             R"({"action":"show sessions","after":"x1"})",
             R"({"action":"show sessions","after":"123456789012345678901"})",
             R"({"action":"show sessions","after":-1})",
             R"({"action":"show sessions","after":3})",
         }) {
        (void)call(srv, ada, ++id, bad, is_err);
        CHECK(is_err);
    }
    // A tab inside the line is kept, as v1 kept it; show sessions shows it as a space.
    out = call(srv, ada, 40, R"({"action":"name","text":"two\tparts"})", is_err);
    CHECK(!is_err && dir.named.back().name == "two\tparts");
    CHECK(out == "This session is named \"two\tparts\": its AI's session menu shows it.");
    out = call(srv, ada, 42, R"({"action":"show sessions","name":"ada"})", is_err);
    CHECK(!is_err && has(out, "\tada\ttwo parts\tnexus-ada-2\t"));
    // 1024 UTF-16 units is the most text taken, counted as v1's driver counted it, not in bytes.
    std::string wide;
    for (int i = 0; i < 1024; ++i) wide += "\u00e9";
    out = call(srv, ada, 43, R"({"action":"name","text":")" + wide + "\"}", is_err);
    CHECK(!is_err && has(out, "This session is named"));

    // The host failing to keep it is said.
    dir.refuse_next = true;
    out = call(srv, ada, 41, R"({"action":"name","text":"kept?"})", is_err);
    CHECK(!is_err && out == "The name was not kept: store busy");
    CHECK(runner.specs.empty());
}

void test_mcp_without_host_or_bridge() {
    // No directory host: refused plainly, never passed to nova-bus (which would answer about its own streams).
    RecordingProcessRunner runner;
    BrokerConfig cfg;
    cfg.process_runner = &runner;
    McpServer srv(std::move(cfg));
    CallerContext ada{"ada", "glenn", "robotgamedevelopers", false, "2", false, {}, {}, ""};
    bool is_err = false;
    std::string out = call(srv, ada, 1, R"({"action":"show sessions"})", is_err);
    CHECK(is_err && out == "refused: session directory unavailable");
    out = call(srv, ada, 2, R"({"action":"name","text":"a"})", is_err);
    CHECK(is_err && out == "refused: session directory unavailable");
    CHECK(runner.specs.empty());

    // With the host and the host bridge off, both still answer.
    FakeDirectory dir;
    dir.rows = {{2, "ada", "", "", ""}};
    BrokerConfig off;
    off.process_runner = &runner;
    off.session_directory = &dir;
    off.directory.enable_host_nova_bridge = false;
    McpServer srv_off(std::move(off));
    out = call(srv_off, ada, 3, R"({"action":"show sessions","name":"ada","after":"0"})", is_err);
    CHECK(!is_err && has(out, "\nnexus-ada-2") == false && has(out, "\tnexus-ada-2\t"));
    // A child agent names and reads as its AI's session does (v1 did not tell them apart).
    CallerContext child = ada;
    child.is_child = true;
    out = call(srv_off, child, 4, R"({"action":"name","text":"From A Child"})", is_err);
    CHECK(!is_err && dir.named.size() == 1 && dir.named[0].name == "from a child");
    CHECK(runner.specs.empty());
}

}  // namespace

int main() {
    test_name_from_text();
    test_format_show_sessions();
    test_mcp_name_and_show_sessions();
    test_mcp_without_host_or_bridge();
    return check::finish("app_broker_session_directory_test");
}
