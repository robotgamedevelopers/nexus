// nexus application, layer A7: nexus_sandbox at v1 parity (app/broker/sandbox_tool.h). A fake runner records the
// helper's command line, standard input, environment and limit; a fake nexus-nova on the real runner shows the
// arguments reach it on standard input and its exit passes through. With NEXUS_TEST_NOVA and NEXUS_TEST_NOVA_SANDBOX
// set (built from tools/nova and tools/sandbox, as the nightly does for v1), a last part runs the real pair.
#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "app/broker/policy.h"
#include "app/broker/sandbox_tool.h"
#include "app/broker/ssh_github.h"
#include "tests/check.h"

#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>
#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace {

using namespace nexus::app::broker;

class RecordingRunner final : public ProcessRunner {
public:
    std::vector<CommandSpec> specs;
    std::vector<int> timeouts;
    std::vector<std::string> stdins;
    CommandOutput next;

    CommandOutput run(const CommandSpec& spec, int timeout_seconds, std::string_view stdin_data) override {
        specs.push_back(spec);
        timeouts.push_back(timeout_seconds);
        stdins.emplace_back(stdin_data);
        return next;
    }
};

class RefuseAll final : public PolicyEvaluator {
public:
    mutable std::vector<PolicyQuery> seen;
    PolicyDecision evaluate(const PolicyQuery& q) const override {
        seen.push_back(q);
        PolicyDecision d;
        d.allowed = false;
        d.capability = "bridge.nexus_sandbox." + q.action;
        d.reason = "POLICY REFUSED: hook says no";
        return d;
    }
};

CallerContext emma() { return CallerContext{"emma", "glenn", "mas-bandwidth", false, "sess-sb", false, {}, {}, ""}; }

JsonValue parse(const std::string& s) {
    JsonValue v;
    std::string why;
    CHECK(parse_json(s, v, why));
    return v;
}

SandboxToolPaths paths() { return SandboxToolPaths{"/opt/nexus/nexus-nova", "/opt/nexus/nexus-sandbox", "/work/emma"}; }

BrokerDirectory directory() {
    BrokerDirectory d;
    d.nova_bin_dir = "/opt/nexus";
    d.ai_work_root_base = "/work";
    d.enable_host_nova_bridge = true;
    return d;
}

// The helper's command line is v1's (nova.ts novaArgv): mcp-call sandbox, the packaged sandbox, the work directory.
// Every argument but timeoutSeconds goes to it on standard input, as the AI gave it.
void test_run_passes_every_argument_to_the_helper() {
    RecordingRunner r;
    r.next.exit_code = 0;
    r.next.stdout_text = "Linux\n";
    DefaultPolicyEvaluator policy(directory());
    const JsonValue args = parse(
        R"({"action":"run","read":["/work/emma/a"],"write":["/tmp/x"],"netDeny":true,"netAllow":["localhost:5432"],)"
        R"("gpu":true,"env":["TMPDIR"],"argv":["/usr/bin/uname","-a"],"timeoutSeconds":20000})");
    const BrokerInfraResult res = handle_sandbox(emma(), args, policy, paths(), r, {"PATH=/usr/bin", "NEXUS_WALL_READ=/work"});
    CHECK(res.ok && !res.refused);
    CHECK(res.text == "Exit 0\nLinux\n");
    CHECK(res.capability == "bridge.nexus_sandbox.run");
    CHECK(r.specs.size() == 1);
    if (r.specs.size() != 1) return;
    const std::vector<std::string> want = {"/opt/nexus/nexus-nova", "mcp-call", "sandbox", "/opt/nexus/nexus-sandbox", "/work/emma"};
    CHECK(r.specs[0].program == "/opt/nexus/nexus-nova");
    CHECK(r.specs[0].argv == want);
    // No --as: nova-sandbox takes none (the old bridge gave it one, and every call failed as malformed).
    for (const auto& a : r.specs[0].argv) CHECK(a != "--as");
    CHECK(r.specs[0].env == (std::vector<std::string>{"PATH=/usr/bin", "NEXUS_WALL_READ=/work"}));
    // Longer than the old bridge's 3600 s ceiling: any length.
    CHECK(r.timeouts[0] == 20000);
    const JsonValue body = parse(r.stdins[0]);
    CHECK(body.find("timeoutSeconds") == nullptr);
    std::string action;
    CHECK(body.get_string("action", action) && action == "run");
    bool b = false;
    CHECK(body.get_bool("netDeny", b) && b);
    CHECK(body.get_bool("gpu", b) && b);
    const JsonValue* allow = body.find("netAllow");
    CHECK(allow && allow->is_array() && allow->array_val.size() == 1 && allow->array_val[0].string_val == "localhost:5432");
    const JsonValue* env = body.find("env");
    CHECK(env && env->is_array() && env->array_val.size() == 1 && env->array_val[0].string_val == "TMPDIR");
    const JsonValue* argv = body.find("argv");
    CHECK(argv && argv->is_array() && argv->array_val.size() == 2 && argv->array_val[1].string_val == "-a");
    const JsonValue* rd = body.find("read");
    CHECK(rd && rd->is_array() && rd->array_val.size() == 1 && rd->array_val[0].string_val == "/work/emma/a");
    const JsonValue* wr = body.find("write");
    CHECK(wr && wr->is_array() && wr->array_val.size() == 1 && wr->array_val[0].string_val == "/tmp/x");
}

// timeoutSeconds: 10800 when the call names none; any whole number from 1 up; anything else refused with v1's words.
void test_timeout_seconds() {
    RecordingRunner r;
    r.next.exit_code = 0;
    DefaultPolicyEvaluator policy(directory());
    (void)handle_sandbox(emma(), parse(R"({"action":"check"})"), policy, paths(), r, {});
    CHECK(r.timeouts.size() == 1 && r.timeouts[0] == kSandboxDefaultTimeoutSeconds && kSandboxDefaultTimeoutSeconds == 10800);
    (void)handle_sandbox(emma(), parse(R"({"action":"check","timeoutSeconds":null})"), policy, paths(), r, {});
    CHECK(r.timeouts.size() == 2 && r.timeouts[1] == 10800);
    (void)handle_sandbox(emma(), parse(R"({"action":"check","timeoutSeconds":99999999999})"), policy, paths(), r, {});
    CHECK(r.timeouts.size() == 3 && r.timeouts[2] > 3600);
    for (const char* bad : {R"({"action":"check","timeoutSeconds":0})", R"({"action":"check","timeoutSeconds":-5})",
                            R"({"action":"check","timeoutSeconds":1.5})", R"({"action":"check","timeoutSeconds":"60"})"}) {
        const BrokerInfraResult res = handle_sandbox(emma(), parse(bad), policy, paths(), r, {});
        CHECK(!res.ok && res.refused);
        CHECK(res.text.find("timeoutSeconds is a whole number of seconds, 1 or more") == 0);
    }
    CHECK(r.specs.size() == 3);
}

// nova-sandbox's exits pass through: the command's own, 2 malformed, 125 the wall refused, 126, 127; an error when not 0.
void test_exit_codes_pass_through() {
    DefaultPolicyEvaluator policy(directory());
    for (const int code : {0, 1, 2, 125, 126, 127}) {
        RecordingRunner r;
        r.next.exit_code = code;
        r.next.stderr_text = "said\n";
        const BrokerInfraResult res = handle_sandbox(emma(), parse(R"({"action":"probe"})"), policy, paths(), r, {});
        CHECK(res.ok == (code == 0));
        CHECK(!res.refused);
        CHECK(res.text == "Exit " + std::to_string(code) + "\nsaid\n");
    }
}

void test_timed_out_says_the_limit() {
    RecordingRunner r;
    r.next.timed_out = true;
    r.next.stdout_text = "partial\n";
    DefaultPolicyEvaluator policy(directory());
    const BrokerInfraResult res =
        handle_sandbox(emma(), parse(R"({"action":"run","argv":["sleep","9"],"timeoutSeconds":7})"), policy, paths(), r, {});
    CHECK(!res.ok);
    CHECK(res.text.find("Exit timeout\nTimed out after 7 s (the limit), killed:") == 0);
    CHECK(res.text.find("partial\n") != std::string::npos);
}

void test_spawn_error_and_missing_builds() {
    DefaultPolicyEvaluator policy(directory());
    RecordingRunner r;
    r.next.spawn_error = "no such file";
    BrokerInfraResult res = handle_sandbox(emma(), parse(R"({"action":"check"})"), policy, paths(), r, {});
    CHECK(!res.ok && res.text == "Exit error\nnexus-nova: no such file\n");

    RecordingRunner none;
    SandboxToolPaths p = paths();
    p.sandbox.clear();
    res = handle_sandbox(emma(), parse(R"({"action":"check"})"), policy, p, none, {});
    CHECK(!res.ok && res.refused && res.text == "This nexus server has no packaged nexus-sandbox");
    p = paths();
    p.helper.clear();
    res = handle_sandbox(emma(), parse(R"({"action":"check"})"), policy, p, none, {});
    CHECK(!res.ok && res.refused && res.text == "nova tools unavailable");
    // No work directory: the helper gets none, and refuses a run naming no directory itself (tools/nova main.go).
    p = paths();
    p.work_dir.clear();
    RecordingRunner nowd;
    nowd.next.exit_code = 0;
    (void)handle_sandbox(emma(), parse(R"({"action":"check"})"), policy, p, nowd, {});
    CHECK(nowd.specs.size() == 1 && nowd.specs[0].argv.size() == 4);
    CHECK(none.specs.empty());
}

void test_policy_hook_refuses_before_any_run() {
    RefuseAll hook;
    RecordingRunner r;
    const BrokerInfraResult res = handle_sandbox(emma(), parse(R"({"action":"run","argv":["ls"]})"), hook, paths(), r, {});
    CHECK(!res.ok && res.refused && res.text == "POLICY REFUSED: hook says no");
    CHECK(r.specs.empty());
    CHECK(hook.seen.size() == 1 && hook.seen[0].tool == "nexus_sandbox" && hook.seen[0].action == "run" && hook.seen[0].writes);
}

void test_output_keeps_its_end() {
    RecordingRunner r;
    r.next.exit_code = 0;
    r.next.stdout_text = std::string(200000, 'a') + "THE END\n";
    DefaultPolicyEvaluator policy(directory());
    const BrokerInfraResult res = handle_sandbox(emma(), parse(R"({"action":"help"})"), policy, paths(), r, {});
    CHECK(res.text.find("Exit 0\n[earlier output cut]\n") == 0);
    CHECK(res.text.size() <= kSandboxKeepBytes + 64);
    CHECK(res.text.size() >= 7 && res.text.compare(res.text.size() - 8, 8, "THE END\n") == 0);

    RecordingRunner big;
    DefaultPolicyEvaluator p2(directory());
    const std::string huge = R"({"action":"run","argv":[")" + std::string(1100000, 'x') + R"("]})";
    JsonValue hv;
    std::string why;
    CHECK(parse_json(huge, hv, why, false, 4u * 1024u * 1024u));
    const BrokerInfraResult h = handle_sandbox(emma(), hv, p2, paths(), big, {});
    CHECK(!h.ok && h.text == "Tool request exceeds 1 MiB" && big.specs.empty());
}

void test_paths_come_from_the_server() {
    const SandboxToolPaths p = sandbox_tool_paths_for(directory(), emma());
    CHECK(p.helper == "/opt/nexus/nexus-nova");
    CHECK(p.sandbox == "/opt/nexus/nexus-sandbox");
    CHECK(p.work_dir == "/work/emma");
    const SandboxToolPaths none = sandbox_tool_paths_for(BrokerDirectory{}, emma());
    CHECK(none.helper.empty() && none.sandbox.empty() && none.work_dir.empty());
}

// Through the MCP server: tools/list shows v1's schema, and tools/call reaches the helper.
void test_mcp_server_serves_v1_tool() {
    RecordingRunner r;
    r.next.exit_code = 125;
    r.next.stdout_text = "nova-sandbox: --write /etc is outside the wall\n";
    BrokerConfig cfg;
    cfg.directory = directory();
    cfg.process_runner = &r;
    cfg.inherited_env = {"PATH=/usr/bin:/bin"};
    McpServer srv(std::move(cfg));

    bool found = false;
    for (const auto& t : srv.tools()) {
        if (t.name != "nexus_sandbox") continue;
        found = true;
        const JsonValue* props = t.input_schema.find("properties");
        CHECK(props != nullptr);
        if (props == nullptr) continue;
        for (const char* k : {"action", "topic", "read", "write", "netDeny", "netAllow", "gpu", "env", "argv", "timeoutSeconds"}) {
            CHECK(props->find(k) != nullptr);
        }
        CHECK(props->find("args") == nullptr);
        CHECK(t.description.find("125 the wall refused") != std::string::npos);
    }
    CHECK(found);

    const std::string rpc =
        R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"nexus_sandbox","arguments":)"
        R"({"action":"run","write":["/etc"],"argv":["touch","/etc/x"],"timeoutSeconds":5000}}})";
    JsonValue reply = parse(srv.handle_json(emma(), rpc));
    const JsonValue* result = reply.find("result");
    CHECK(result != nullptr);
    if (result == nullptr) return;
    bool is_error = false;
    CHECK(result->get_bool("isError", is_error) && is_error);
    const JsonValue* content = result->find("content");
    std::string text;
    if (content && content->is_array() && !content->array_val.empty()) content->array_val[0].get_string("text", text);
    CHECK(text == "Exit 125\nnova-sandbox: --write /etc is outside the wall\n");
    CHECK(r.specs.size() == 1 && r.specs[0].program == "/opt/nexus/nexus-nova");
    CHECK(r.timeouts.size() == 1 && r.timeouts[0] == 5000);
}

#if !defined(_WIN32)
std::string temp_dir(const char* tag) {
    std::error_code ec;
    const auto d = std::filesystem::temp_directory_path(ec) / (std::string("nexus-sandbox-tool-") + tag + "-" + std::to_string(::getpid()));
    std::filesystem::remove_all(d, ec);
    std::filesystem::create_directories(d, ec);
    return d.string();
}

// The real runner and a stand-in nexus-nova: the arguments arrive on its standard input and its exit comes back.
void test_real_runner_stand_in_helper() {
    const std::string dir = temp_dir("fake");
    const std::string helper = dir + "/nexus-nova";
    {
        std::FILE* f = std::fopen(helper.c_str(), "w");
        CHECK(f != nullptr);
        if (f == nullptr) return;
        std::fputs("#!/bin/sh\nprintf 'ARGS=%s\\n' \"$*\"\nprintf 'BODY='\ncat\nprintf '\\n'\nexit 125\n", f);
        std::fclose(f);
        std::filesystem::permissions(helper, std::filesystem::perms::owner_all);
    }
    HostProcessRunner runner;
    DefaultPolicyEvaluator policy(directory());
    const SandboxToolPaths p{helper, dir + "/nexus-sandbox", "/work/emma"};
    const BrokerInfraResult res = handle_sandbox(emma(), parse(R"({"action":"run","netDeny":true,"argv":["id"]})"), policy, p,
                                                 runner, {"PATH=/usr/bin:/bin"});
    CHECK(!res.ok);
    CHECK(res.text.find("Exit 125\n") == 0);
    CHECK(res.text.find("ARGS=mcp-call sandbox " + dir + "/nexus-sandbox /work/emma") != std::string::npos);
    CHECK(res.text.find(R"(BODY={"action":"run","netDeny":true,"argv":["id"]})") != std::string::npos);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

// The real nexus-nova and nexus-sandbox (built from tools/nova and tools/sandbox), when the bench gives them.
void test_real_helper_and_sandbox() {
    const char* nova = std::getenv("NEXUS_TEST_NOVA");
    const char* sandbox = std::getenv("NEXUS_TEST_NOVA_SANDBOX");
    if (nova == nullptr || sandbox == nullptr || *nova == '\0' || *sandbox == '\0') {
        std::printf("sandbox_tool_test: NEXUS_TEST_NOVA / NEXUS_TEST_NOVA_SANDBOX not set, real-pair part not run\n");
        return;
    }
    const std::string work = temp_dir("work");
    const std::string tmp = temp_dir("tmp");
    HostProcessRunner runner;
    DefaultPolicyEvaluator policy(directory());
    const SandboxToolPaths p{nova, sandbox, work};
    const char* home = std::getenv("HOME");
    const char* path = std::getenv("PATH");
    const std::vector<std::string> env = {std::string("PATH=") + (path ? path : "/usr/bin:/bin"),
                                          std::string("HOME=") + (home ? home : "/root"),
                                          "NEXUS_WALL_READ=" + work + ":/usr:/bin:/lib:/lib64:/etc", "NEXUS_WALL_WRITE=" + tmp};
    // help, check: the packaged sandbox answers.
    BrokerInfraResult res = handle_sandbox(emma(), parse(R"({"action":"help"})"), policy, p, runner, env);
    std::printf("help -> %s\n", res.text.substr(0, 200).c_str());
    CHECK(res.text.find("Exit ") == 0);
    // A run naming no directory runs read only in the work directory.
    res = handle_sandbox(emma(), parse(R"({"action":"run","netDeny":true,"argv":["/bin/sh","-c","pwd; echo hi > x"]})"),
                         policy, p, runner, env);
    std::printf("run cold -> %s\n", res.text.c_str());
    CHECK(res.text.find(work) != std::string::npos);
    CHECK(!res.ok);
    CHECK(!std::filesystem::exists(work + "/x"));
    // A granted write directory is writable.
    res = handle_sandbox(emma(), parse(R"({"action":"run","netDeny":true,"write":[")" + tmp +
                                       R"("],"argv":["/bin/sh","-c","echo hi > )" + tmp + R"(/y"]})"),
                         policy, p, runner, env);
    std::printf("run write -> %s\n", res.text.c_str());
    CHECK(res.ok && res.text.find("Exit 0\n") == 0);
    CHECK(std::filesystem::exists(tmp + "/y"));
    // Outside the wall: refused before nova-sandbox runs (exit 2, malformed).
    res = handle_sandbox(emma(), parse(R"({"action":"run","write":["/etc"],"argv":["/bin/true"]})"), policy, p, runner, env);
    std::printf("run /etc -> %s\n", res.text.c_str());
    CHECK(!res.ok && res.text.find("Exit 2\nnexus-nova: sandbox:") == 0);
    // Not found: 127.
    res = handle_sandbox(emma(), parse(R"({"action":"run","argv":["/no/such/program"]})"), policy, p, runner, env);
    std::printf("run missing -> %s\n", res.text.c_str());
    CHECK(!res.ok && res.text.find("Exit 127\n") == 0);
    // Unknown argument: the helper's own refusal, exit 2.
    res = handle_sandbox(emma(), parse(R"({"action":"check","bogus":1})"), policy, p, runner, env);
    CHECK(!res.ok && res.text.find("Exit 2\nnexus-nova: sandbox: invalid arguments") == 0);
    std::error_code ec;
    std::filesystem::remove_all(work, ec);
    std::filesystem::remove_all(tmp, ec);
}
#endif

}  // namespace

int main() {
    test_run_passes_every_argument_to_the_helper();
    test_timeout_seconds();
    test_exit_codes_pass_through();
    test_timed_out_says_the_limit();
    test_spawn_error_and_missing_builds();
    test_policy_hook_refuses_before_any_run();
    test_output_keeps_its_end();
    test_paths_come_from_the_server();
    test_mcp_server_serves_v1_tool();
#if !defined(_WIN32)
    test_real_runner_stand_in_helper();
    test_real_helper_and_sandbox();
#endif
    return check::finish("app_sandbox_tool_test");
}
