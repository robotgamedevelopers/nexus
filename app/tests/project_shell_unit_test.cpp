// project_shell's face (app/broker/project_shell.h) and its place in the MCP server, against v1.0.80's own cases
// (drivers/rpc/test_project_tools.py ShellResult; served.py seconds). No process, file, clock or network.
#include "app/broker/mcp_server.h"
#include "app/broker/project_shell.h"
#include "core/tests/check.h"

#include <string>
#include <vector>

using namespace nexus::app::broker;

namespace {

JsonValue parsed(const std::string& text) {
    JsonValue v;
    std::string why;
    CHECK(parse_json(text, v, why));
    return v;
}

std::string refusal(const std::string& args) {
    ProjectShellAsk ask;
    std::string why;
    return read_project_shell_ask(parsed(args), ask, why) ? "" : why;
}

void test_what_a_call_may_ask() {
    ProjectShellAsk ask;
    std::string why;
    CHECK(read_project_shell_ask(parsed(R"({"command":"ls"})"), ask, why));
    CHECK(ask.command == "ls" && ask.seconds == 600 && ask.timeout_ms == 600000);
    CHECK(read_project_shell_ask(parsed(R"({"command":"ls","timeoutSeconds":86400,"cwd":"/"})"), ask, why));
    CHECK(ask.seconds == 86400 && ask.timeout_ms == 86400000);
    CHECK(read_project_shell_ask(parsed(R"({"command":"ls","timeoutSeconds":null})"), ask, why));
    // Any length: past what a clock counts it is the same as none.
    CHECK(read_project_shell_ask(parsed(R"({"command":"ls","timeoutSeconds":9000000000000000000})"), ask, why));
    CHECK(ask.timeout_ms == 2147483647000ULL && ask.seconds == 9000000000000000000ULL);
    for (const char* bad : {R"({})", R"({"command":""})", R"({"command":" \n\t"})", R"({"command":7})", R"({"command":"a\u0000b"})"}) {
        CHECK(refusal(bad) == "Supply a nonempty project command");
    }
    const std::string most(kProjectShellCommandBytes, 'x');
    CHECK(refusal("{\"command\":\"" + most + "\"}").empty());
    CHECK(refusal("{\"command\":\"" + most + "x\"}") == "Supply a nonempty project command");
    const std::string words = "timeoutSeconds is a whole number of seconds, 1 or more (any length you want; there is no upper limit). It was ";
    CHECK(refusal(R"({"command":"ls","timeoutSeconds":0})") == words + "0.");
    CHECK(refusal(R"({"command":"ls","timeoutSeconds":-3})") == words + "-3.");
    CHECK(refusal(R"({"command":"ls","timeoutSeconds":"9"})") == words + "'9'.");
    CHECK(refusal(R"({"command":"ls","timeoutSeconds":true})") == words + "True.");
}

std::string answer(int code, const std::string& output, bool cut = false, const std::string& after = "") {
    ProjectShellEnd end;
    end.exit_code = code;
    end.output = output;
    end.cut = cut;
    end.after = after;
    return project_shell_answer(ProjectShellAsk{}, end);
}

void test_what_it_answers() {
    CHECK(answer(0, "a\nb\n") == "Exit 0\na\nb\n");
    CHECK(answer(1, "no such file\n") == "Exit 1\nno such file\n");  // short: nothing repeated
    CHECK(answer(-9, "") == "Exit -9\n");
    std::string twenty, last;
    for (int i = 1; i <= 20; ++i) {
        twenty += "line " + std::to_string(i) + "\n";
        if (i >= 13) last += "line " + std::to_string(i) + "\n";
    }
    CHECK(answer(2, twenty) == "Exit 2\n[project_shell: the output's last lines]\n" + last +
                                   "[project_shell: the output from its start]\n" + twenty);
    CHECK(answer(0, twenty) == "Exit 0\n" + twenty);
    const std::string long_line = std::string(5000, 'x') + "END\n";
    CHECK(answer(2, long_line).find("last lines]\n" + std::string(1021, 'x') + "END\n[project_shell") != std::string::npos);
    // Cut: the last lines come of its last 4,096 bytes, never of the marker.
    const std::string tail = std::string(4090, 't') + "\nend\n\n";
    CHECK(answer(2, "head\n[marker]\n" + tail, true).find("last lines]\n" + std::string(1020, 't') + "\nend\n[project") !=
          std::string::npos);
    CHECK(answer(1, "a\xff\xc3", false).find("a\xEF\xBF\xBD\xEF\xBF\xBD") != std::string::npos);
    CHECK(answer(0, "no newline", false, "WALL x\n") == "Exit 0\nno newline\nWALL x\n");
    CHECK(answer(0, "", false, "WALL x\n") == "Exit 0\nWALL x\n");
    ProjectShellAsk ask;
    ask.seconds = 7;
    ProjectShellEnd end;
    end.timed_out = true;
    end.output = "so far\n";
    CHECK(project_shell_answer(ask, end) ==
          "Timed out after 7 s (the limit), killed: the command was stopped, its process group with it, when its "
          "timeoutSeconds ran out. Run it again with a higher timeoutSeconds if it needs longer (any length; there is no "
          "upper limit). Its output so far:\nso far\n");
}

struct Host final : ProjectShellHost {
    bool served = true;
    struct Got {
        std::string ai, request, command;
        Answer answer;
    };
    std::vector<Got> calls;
    std::vector<std::string> cancelled;
    bool serves(const CallerContext&) const override { return served; }
    void call(const CallerContext& caller, const std::string& request, const JsonValue& args, Answer a) override {
        Got g{caller.ai_name, request, "", std::move(a)};
        args.get_string("command", g.command);
        calls.push_back(std::move(g));
    }
    void cancel(const CallerContext& caller, const std::string& request) override {
        cancelled.push_back(caller.ai_name + " " + request);
    }
};

void test_in_the_server() {
    Host host;
    MemoryAuditSink audit(16u, 16u);
    BrokerConfig cfg;
    cfg.project_shell = &host;
    cfg.audit_sink = &audit;
    McpServer server(cfg);
    CallerContext caller;
    caller.ai_name = "emma";
    caller.owner = "pat";
    caller.workspace_org = "robotgamedevelopers";
    caller.session_id = "3";
    std::vector<std::string> replies;
    auto say = [&](const std::string& line) {
        return server.handle_json(caller, line, [&](std::string r) { replies.push_back(std::move(r)); });
    };
    CHECK(say(R"({"jsonrpc":"2.0","id":1,"method":"tools/list","params":{}})").find(R"("tools":[{"name":"project_shell")") !=
          std::string::npos);
    // Its arguments as an object, or as the JSON string Antigravity's sub-agents send.
    CHECK(say(R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"project_shell","arguments":{"command":"ls"}}})").empty());
    CHECK(say(R"({"jsonrpc":"2.0","id":"2","method":"tools/call","params":{"name":"project_shell","arguments":"{\"command\":\"pwd\"}"}})").empty());
    CHECK(host.calls.size() == 2 && host.calls[0].request == "i:2" && host.calls[1].request == "s:2");
    CHECK(host.calls[0].ai == "emma" && host.calls[0].command == "ls" && host.calls[1].command == "pwd");
    // Who calls is the connection's: a field that names another is refused before anything is asked of the host.
    CHECK(say(R"({"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"project_shell","arguments":{"command":"ls","as":"wren"}}})")
              .find("REFUSED") != std::string::npos);
    CHECK(host.calls.size() == 2);
    CHECK(say(R"({"jsonrpc":"2.0","method":"notifications/cancelled","params":{"requestId":2}})").empty());
    CHECK(say(R"({"jsonrpc":"2.0","method":"notifications/cancelled","params":{"requestId":"2"}})").empty());
    CHECK(say(R"({"jsonrpc":"2.0","method":"notifications/cancelled","params":[]})").empty());
    CHECK(host.cancelled == (std::vector<std::string>{"emma i:2", "emma s:2"}));
    BrokerInfraResult r;
    r.text = "Exit 1\nthe AI's own private output";
    host.calls[0].answer(r);
    CHECK(replies.size() == 1 && replies[0].find(R"("id":2,)") != std::string::npos &&
          replies[0].find(R"("isError":true)") != std::string::npos && replies[0].find("private output") != std::string::npos);
    for (const auto& rec : audit.snapshot()) CHECK(rec.reason.find("private output") == std::string::npos);
    // A harness with a shell of its own is not told of it, and its call is of no tool there is.
    host.served = false;
    CHECK(say(R"({"jsonrpc":"2.0","id":5,"method":"tools/list","params":{}})").find("project_shell") == std::string::npos);
    CHECK(say(R"({"jsonrpc":"2.0","id":6,"method":"tools/call","params":{"name":"project_shell","arguments":{"command":"ls"}}})")
              .find("unknown tool: project_shell") != std::string::npos);
    CHECK(host.calls.size() == 2);
    // On a connection that takes no later answer it says so rather than run.
    host.served = true;
    CHECK(server.handle_json(caller, R"({"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"project_shell","arguments":{"command":"ls"}}})")
              .find("deferred") != std::string::npos);
}

}  // namespace

int main() {
    test_what_a_call_may_ask();
    test_what_it_answers();
    test_in_the_server();
    return check::finish("project_shell_unit_test");
}
