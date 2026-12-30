// v1 parity, nexus_sandbox: drives v2's MCP surface (McpServer::handle_json, tools/call) with every case of
// tests/fixtures/v1-parity/sandbox/cases.json and compares what v2 does with what v1 (main 01058c7a) does: whether
// nova-sandbox runs, its argv, working directory, environment and time limit, and the result's isError and text.
//
// nova-sandbox itself is a stand-in (FixtureRunner): no process starts, no clock is read, nothing touches the network.
// The AI's work directory is BrokerDirectory::ai_work_root_base/<ai>, v2's own per-AI root; the process wall
// (NEXUS_WALL_READ, NEXUS_WALL_WRITE, NEXUS_WALL_DENY) comes in the server's environment, as v1's driver got it.
// Every path in the fixture is under /v1parity-fx, which no host has.
//
// Expected to fail on v2 at e7a726da4: its nexus_sandbox takes action/args and runs `nova-sandbox <action> --as <ai>`
// with no read/write/netDeny/netAllow/gpu/env/argv fields, no process wall, no work-directory default, no root rule and
// no "Exit N" result. Usage: v1_parity_sandbox_test [cases.json] (default: the path CMake compiled in).
// At e7a726da4 + this test (amd-2, 2026-12-15): 55 cases, 197 checks, 106 failed; every case fails at least one.
#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "app/broker/policy.h"
#include "../common/v1_check.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

#ifndef NEXUS_V1_PARITY_SANDBOX_CASES
#define NEXUS_V1_PARITY_SANDBOX_CASES ""
#endif

namespace {

using namespace nexus::app::broker;
namespace fs = std::filesystem;

// Each fixture case is a case of its own (its name).
void expect(bool ok, const std::string& name, const std::string& what) {
    v1p::Case c(name);
    CHECK_V1(ok, what);
}

std::string shown(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '\n') out += "\\n";
        else if (c == '"') out += "\\\"";
        else if (static_cast<unsigned char>(c) < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\x%02x", c & 0xff); out += b; }
        else out += c;
    }
    return out + "\"";
}

std::string joined(const std::vector<std::string>& v) {
    std::string out = "[";
    for (std::size_t i = 0; i < v.size(); ++i) out += (i ? ", " : "") + shown(v[i]);
    return out + "]";
}

std::vector<std::string> strings_of(const JsonValue* v) {
    std::vector<std::string> out;
    if (v && v->is_array()) for (const auto& e : v->array_val) out.push_back(e.string_val);
    return out;
}

// The stand-in nova-sandbox: records what it was asked to run and answers as the case says.
class FixtureRunner final : public ProcessRunner {
public:
    std::vector<CommandSpec> specs;
    std::vector<int> timeouts;
    CommandOutput answer;

    CommandOutput run(const CommandSpec& spec, int timeout_seconds, std::string_view) override {
        specs.push_back(spec);
        timeouts.push_back(timeout_seconds);
        return answer;
    }
};

// A bin directory holding the packaged sandbox (a file only: nothing runs it), or none.
std::string bin_dir(const fs::path& root, bool packaged) {
    const fs::path dir = root / (packaged ? "bin-packaged" : "bin-empty");
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (packaged) {
        for (const char* name : {"nova-sandbox", "nexus-sandbox"}) {
            const fs::path p = dir / name;
            std::ofstream(p) << "#!/bin/sh\nexit 99\n";
            fs::permissions(p, fs::perms::owner_all, fs::perm_options::replace, ec);
        }
    }
    return dir.string();
}

void run_case(const JsonValue& defaults, const JsonValue& c, const fs::path& scratch, int id) {
    std::string name, layer;
    c.get_string("name", name);
    c.get_string("layer", layer);
    const JsonValue* ctx = c.find("context");
    const JsonValue* want = c.find("expect");
    const JsonValue* nova = c.find("novaSandbox");

    std::string ai, work;
    defaults.get_string("ai", ai);
    defaults.get_string("workDir", work);
    bool packaged = true;
    defaults.get_bool("packaged", packaged);
    std::vector<std::string> env = strings_of(defaults.find("env"));
    JsonValue arguments = *c.find("arguments");
    if (ctx) {
        if (const JsonValue* w = ctx->find("workDir")) work = w->is_null() ? "" : w->string_val;
        ctx->get_bool("packaged", packaged);
        if (const JsonValue* e = ctx->find("env")) env = strings_of(e);
        if (const JsonValue* big = ctx->find("bigArg")) {
            std::string ch;
            std::int64_t count = 0;
            big->get_string("char", ch);
            big->get_int("count", count);
            JsonValue* argv = arguments.mutable_find("argv");
            if (argv) argv->array_val.push_back(JsonValue::make_string(std::string(static_cast<std::size_t>(count), ch.empty() ? 'a' : ch[0])));
        }
    }

    FixtureRunner runner;
    if (nova) {
        std::int64_t code = 0;
        nova->get_int("exit", code);
        runner.answer.exit_code = static_cast<int>(code);
        nova->get_string("stdout", runner.answer.stdout_text);
        nova->get_string("stderr", runner.answer.stderr_text);
        nova->get_bool("timedOut", runner.answer.timed_out);
    }

    BrokerConfig cfg;
    cfg.directory.owner = "fixture-owner";
    cfg.directory.nova_bin_dir = bin_dir(scratch, packaged);
    cfg.directory.enable_host_nova_bridge = true;
    // v2's per-AI work dir is <ai_work_root_base>/<ai>; none when the case's driver gives no work directory.
    cfg.directory.ai_work_root_base = work.empty() ? std::string() : fs::path(work).parent_path().string();
    cfg.process_runner = &runner;
    cfg.inherited_env = env;
    McpServer srv(std::move(cfg));

    CallerContext caller;
    caller.ai_name = ai;
    caller.owner = "fixture-owner";
    caller.workspace_org = "robotgamedevelopers";
    caller.session_id = "sess-v1parity-sandbox";

    const std::string rpc = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) +
                            ",\"method\":\"tools/call\",\"params\":{\"name\":\"nexus_sandbox\",\"arguments\":" +
                            dump_json(arguments) + "}}";
    const std::string reply = srv.handle_json(caller, rpc);

    // The result: content[0].text and isError; a JSON-RPC error is a refusal with its message as the text.
    bool is_error = false;
    std::string text, why;
    JsonValue doc;
    if (parse_json(reply, doc, why, false, 64u * 1024u * 1024u)) {
        if (const JsonValue* res = doc.find("result")) {
            res->get_bool("isError", is_error);
            const JsonValue* content = res->find("content");
            if (content && content->is_array() && !content->array_val.empty()) content->array_val[0].get_string("text", text);
        } else if (const JsonValue* err = doc.find("error")) {
            is_error = true;
            err->get_string("message", text);
        }
    } else {
        is_error = true;
        text = "unparseable reply: " + why;
    }

    bool want_ran = false, want_error = false;
    want->get_bool("ran", want_ran);
    want->get_bool("isError", want_error);
    const bool ran = !runner.specs.empty();
    expect(ran == want_ran, name, std::string("nova-sandbox ") + (ran ? "ran" : "did not run") + ", want " +
           (want_ran ? "it run" : "refused before it runs") + " (layer " + layer + "; reply text " + shown(text) + ")");
    expect(is_error == want_error, name, std::string("isError ") + (is_error ? "true" : "false") + ", want " + (want_error ? "true" : "false"));
    std::string want_text;
    if (want->get_string("text", want_text)) expect(text == want_text, name, "text\n    got  " + shown(text) + "\n    want " + shown(want_text));
    if (!ran || !want_ran) return;

    const CommandSpec& spec = runner.specs.front();
    expect(runner.specs.size() == 1, name, "nova-sandbox ran " + std::to_string(runner.specs.size()) + " times, want once");
    const std::string program = fs::path(spec.argv.empty() ? spec.program : spec.argv.front()).filename().string();
    expect(program == "nova-sandbox" || program == "nexus-sandbox", name, "ran " + shown(program) + ", want the packaged sandbox");
    const std::vector<std::string> argv(spec.argv.empty() ? spec.argv.begin() : spec.argv.begin() + 1, spec.argv.end());
    const std::vector<std::string> want_argv = strings_of(want->find("argv"));
    expect(argv == want_argv, name, "argv\n    got  " + joined(argv) + "\n    want " + joined(want_argv));
    std::string want_cwd;
    if (want->get_string("cwd", want_cwd)) expect(spec.cwd == want_cwd, name, "cwd " + shown(spec.cwd) + ", want " + shown(want_cwd));
    if (const JsonValue* we = want->find("env")) {
        std::vector<std::string> got_env = spec.env, want_env = strings_of(we);
        std::sort(got_env.begin(), got_env.end());
        std::sort(want_env.begin(), want_env.end());
        expect(got_env == want_env, name, "env\n    got  " + joined(got_env) + "\n    want " + joined(want_env));
    }
    for (const auto& absent : strings_of(want->find("envAbsent"))) {
        const bool has = std::any_of(spec.env.begin(), spec.env.end(),
                                     [&](const std::string& kv) { return kv.rfind(absent + "=", 0) == 0; });
        expect(!has, name, "nova-sandbox's environment holds " + absent);
    }
    std::int64_t want_timeout = 0;
    if (want->get_int("timeoutSeconds", want_timeout))
        expect(runner.timeouts.front() == want_timeout, name,
               "time limit " + std::to_string(runner.timeouts.front()) + " s, want " + std::to_string(want_timeout) + " s");
}

}  // namespace

int main(int argc, char** argv) {
    v1p::card("v1_parity_sandbox_test");
    // nexus_sandbox does not refuse a forged --as or match v1s hint text (row 1.5).
    static const char kWhy[] = "nexus_sandbox does not refuse a forged as or match v1s hint text";
    const std::map<std::string, std::string> kExpectedFail = {
        {"check-ok-hint-rewritten", kWhy},
        {"check-failed-exit-1", kWhy},
        {"probe-ok", kWhy},
        {"probe-last-line-no-newline", kWhy},
        {"help-no-topic", kWhy},
        {"help-topic-hint-not-mapped", kWhy},
        {"check-empty-output", kWhy},
        {"run-cold-default-work-dir", kWhy},
        {"run-cold-default-python", kWhy},
        {"run-every-flag-in-order", kWhy},
        {"run-named-write-gets-no-default", kWhy},
        {"run-runs-in-first-read-when-no-write", kWhy},
        {"run-grant-cleaned", kWhy},
        {"run-net-deny-allow-with-default", kWhy},
        {"run-env-names-only-agent-and-nova-dropped", kWhy},
        {"run-argv-after-dashes-verbatim", kWhy},
        {"run-keep-out-denied-inside-grant", kWhy},
        {"exit-125-wall-refused", kWhy},
        {"exit-126-not-executable", kWhy},
        {"exit-127-not-found", kWhy},
        {"exit-2-nova-sandbox-malformed", kWhy},
        {"exit-command-own-status", kWhy},
        {"exit-137-killed-by-signal", kWhy},
        {"refuse-run-without-argv", kWhy},
        {"refuse-check-with-argv", kWhy},
        {"refuse-probe-with-read", kWhy},
        {"refuse-check-with-topic", kWhy},
        {"refuse-help-with-net-deny", kWhy},
        {"refuse-run-with-topic", kWhy},
        {"refuse-nul-byte", kWhy},
        {"refuse-value-over-64-kib", kWhy},
        {"refuse-read-home-outside-wall", kWhy},
        {"refuse-read-root", kWhy},
        {"refuse-write-read-only-root", kWhy},
        {"refuse-relative-grant", kWhy},
        {"refuse-dotdot-escape", kWhy},
        {"refuse-second-grant-checked", kWhy},
        {"refuse-keep-out", kWhy},
        {"refuse-floor-ssh", kWhy},
        {"refuse-no-wall-named", kWhy},
        {"refuse-no-wall-cold-default", kWhy},
        {"check-without-wall-runs", kWhy},
        {"refuse-no-work-dir", kWhy},
        {"root-ls-slash", kWhy},
        {"root-shell-find-slash", kWhy},
        {"root-dotdot-above-own", kWhy},
        {"root-tilde-home", kWhy},
        {"root-mdfind-anywhere", kWhy},
        {"root-cd-slash", kWhy},
        {"timeout-given-and-said", kWhy},
        {"request-over-1-mib", kWhy},
        {"no-packaged-sandbox", kWhy},
    };
    v1p::expected_fail(kExpectedFail);
    const std::string path = argc > 1 ? argv[1] : NEXUS_V1_PARITY_SANDBOX_CASES;
    int cases = 0;
    {
        std::ifstream in(path, std::ios::binary);
        SETUP(!path.empty() && in, "cannot read cases.json at " + shown(path));
        std::stringstream buf;
        buf << in.rdbuf();
        JsonValue doc;
        std::string why;
        SETUP(parse_json(buf.str(), doc, why) && doc.find("cases") && doc.find("defaults"),
              path + " is not a fixture: " + why);
        std::error_code ec;
        const fs::path scratch = fs::temp_directory_path(ec) / ("v1-parity-sandbox-" + std::to_string(static_cast<long long>(
            std::hash<std::string>{}(path) & 0xffffff)));
        fs::create_directories(scratch, ec);
        int id = 1;
        for (const auto& c : doc.find("cases")->array_val) {
            run_case(*doc.find("defaults"), c, scratch, id++);
            ++cases;
        }
        fs::remove_all(scratch, ec);
    }
    SETUP(cases > 0, "no case ran");
    std::printf("v1_parity_sandbox_test: %d cases\n", cases);
    return v1p::finish();
}
