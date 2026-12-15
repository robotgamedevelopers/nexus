// nexus application, layer A7: nexus_sandbox, v1's tool on the v2 broker (sandbox_tool.h).
#include "app/broker/sandbox_tool.h"

#include <climits>
#include <cmath>
#include <string_view>
#include <utility>

namespace nexus::app::broker {
namespace {

constexpr const char* kTool = "nexus_sandbox";

BrokerInfraResult result(bool ok, bool refused, std::string text, const std::string& capability,
                         const std::string& action, AccessDomain domain) {
    BrokerInfraResult r;
    r.ok = ok;
    r.refused = refused;
    r.text = std::move(text);
    r.capability = capability;
    r.target = "nexus-sandbox";
    r.action = action;
    r.domain = domain;
    return r;
}

// served.ts timeoutWords: the words for a timeoutSeconds that is no whole number of seconds from 1 up.
std::string timeout_words() {
    return "timeoutSeconds is a whole number of seconds, 1 or more (any length you want; there is no upper limit).";
}

// served.ts servedSeconds: the default when the call names none (or null), the value when it is a whole number from 1
// up, of any size (held to what the runner's int holds), and false for anything else.
bool timeout_seconds(const JsonValue* v, int& out) {
    out = kSandboxDefaultTimeoutSeconds;
    if (v == nullptr || v->is_null()) return true;
    if (v->is_int()) {
        if (v->int_val < 1) return false;
        out = v->int_val > INT_MAX ? INT_MAX : static_cast<int>(v->int_val);
        return true;
    }
    if (v->is_number()) {
        const double d = v->as_double();
        if (!std::isfinite(d) || d < 1 || std::floor(d) != d) return false;
        out = d >= static_cast<double>(INT_MAX) ? INT_MAX : static_cast<int>(d);
        return true;
    }
    return false;
}

bool plain_word(const std::string& s) {
    if (s.empty() || s.size() > 64) return false;
    for (const char c : s) {
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
    }
    return true;
}

// nova.ts runNova: the result keeps the output's end, kSandboxKeepBytes of it, saying so when the start was cut. The cut
// starts on a character's first byte, never inside one.
std::string kept_output(std::string text) {
    if (text.size() <= kSandboxKeepBytes) return text;
    std::size_t from = text.size() - kSandboxKeepBytes;
    while (from < text.size() && (static_cast<unsigned char>(text[from]) & 0xC0u) == 0x80u) ++from;
    return "[earlier output cut]\n" + text.substr(from);
}

// What the helper runs with: what tools/nova commandEnv then sandboxEnv keep for nova-sandbox (the login's paths,
// names and locale) and the process wall's lists (wall.go), never the ssh agent, NOVA_* or anything else the broker
// holds. The last of each name wins, as the helper reads it.
std::vector<std::string> helper_env(const std::vector<std::string>& from) {
    static const char* const kKeep[] = {"HOME", "USER", "LOGNAME", "PATH", "LANG", "LC_ALL", "TMPDIR", "TERM",
                                        "NEXUS_WALL_READ", "NEXUS_WALL_WRITE", "NEXUS_WALL_DENY"};
    std::vector<std::string> out;
    for (const auto& kv : from) {
        const std::size_t eq = kv.find('=');
        if (eq == std::string::npos || kv.find('\0') != std::string::npos) continue;
        const std::string_view name(kv.data(), eq);
        for (const char* k : kKeep) {
            if (name == k) {
                out.push_back(kv);
                break;
            }
        }
    }
    return out;
}

}  // namespace

const char* sandbox_tool_description() {
    return "Run nova-sandbox (this server's packaged build): run one command inside a kernel-enforced wall (only the "
           "read and write directories named are reachable; netDeny closes the network), or check the backend, probe "
           "the wall, or read help. A run that names no read or write runs in your work directory, read only: uname, ls "
           "or a one-line python need nothing else. The result is nova-sandbox's exit (the command's own, 2 malformed, "
           "125 the wall refused, 126 not executable, 127 not found) and its output. The call is ended after "
           "timeoutSeconds (any length you want, there is no upper limit); the result then says it timed out, with the "
           "limit it had.";
}

const char* sandbox_tool_schema_json() {
    return R"json({"type":"object","required":["action"],"additionalProperties":false,"properties":{)json"
           R"json("action":{"type":"string","enum":["run","check","probe","help"]},)json"
           R"json("topic":{"type":"string","description":"help: a verb"},)json"
           R"json("read":{"type":"array","items":{"type":"string"},"description":"absolute directories, readable"},)json"
           R"json("write":{"type":"array","items":{"type":"string"},"description":"absolute directories, writable"},)json"
           R"json("netDeny":{"type":"boolean"},)json"
           R"json("netAllow":{"type":"array","items":{"type":"string"},"description":"with netDeny: a loopback host:port to reopen; on Linux that port opens on every address"},)json"
           R"json("gpu":{"type":"boolean"},)json"
           R"json("env":{"type":"array","items":{"type":"string"},"description":"environment names to pass"},)json"
           R"json("argv":{"type":"array","items":{"type":"string"},"description":"run: the command and its arguments"},)json"
           R"json("timeoutSeconds":{"type":"integer","minimum":1,"description":"How long the call may run before it is ended (default 10800; no upper limit)"}}})json";
}

SandboxToolPaths sandbox_tool_paths_for(const BrokerDirectory& dir, const CallerContext& caller) {
    SandboxToolPaths p;
    if (!dir.nova_bin_dir.empty()) {
        p.helper = dir.nova_bin_dir + "/nexus-nova";
        p.sandbox = dir.nova_bin_dir + "/nexus-sandbox";
    }
    if (!dir.ai_work_root_base.empty() && !caller.ai_name.empty()) p.work_dir = dir.ai_work_root_base + "/" + caller.ai_name;
    return p;
}

BrokerInfraResult handle_sandbox(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                                 const SandboxToolPaths& paths, ProcessRunner& runner,
                                 const std::vector<std::string>& env) {
    const AccessDomain domain = caller.access_domain();
    // The action names the capability and the audit line only; nexus-nova checks it (and every other argument) itself.
    std::string action;
    if (args.get_string("action", action) && !plain_word(action)) action.clear();
    const std::string capability = std::string("bridge.") + kTool + (action.empty() ? "" : "." + action);
    if (!args.is_object()) return result(false, true, "nexus_sandbox: arguments must be an object", capability, action, domain);

    int seconds = kSandboxDefaultTimeoutSeconds;
    if (!timeout_seconds(args.find("timeoutSeconds"), seconds)) return result(false, true, timeout_words(), capability, action, domain);

    // The helper never sees timeoutSeconds (nova.ts callNova): the rest goes to it as the AI gave it.
    JsonValue body_value = JsonValue::make_object();
    for (const auto& kv : args.object_val) {
        if (kv.first != "timeoutSeconds") body_value.object_val.push_back(kv);
    }
    const std::string body = dump_json(body_value);
    if (body.size() > kSandboxMaxRequestBytes) return result(false, true, "Tool request exceeds 1 MiB", capability, action, domain);

    const PolicyDecision dec = policy.evaluate(PolicyQuery{caller, kTool, action, "nexus-sandbox", action == "run", args});
    if (!dec.allowed) return result(false, true, dec.reason, dec.capability.empty() ? capability : dec.capability, action, dec.domain);

    if (paths.helper.empty()) return result(false, true, "nova tools unavailable", dec.capability, action, dec.domain);
    if (paths.sandbox.empty()) {
        return result(false, true, "This nexus server has no packaged nexus-sandbox", dec.capability, action, dec.domain);
    }

    // nova.ts novaArgv: the packaged sandbox, then the AI's work directory, where a run naming no directory runs read
    // only (tools/nova main.go; t-fa-sandbox-probe).
    CommandSpec spec;
    spec.program = paths.helper;
    spec.argv = {paths.helper, "mcp-call", "sandbox", paths.sandbox};
    if (!paths.work_dir.empty()) spec.argv.push_back(paths.work_dir);
    spec.env = helper_env(env);
    const CommandOutput out = runner.run(spec, seconds, body);

    if (!out.spawn_error.empty()) {
        return result(false, false, "Exit error\nnexus-nova: " + out.spawn_error + "\n", dec.capability, action, dec.domain);
    }
    const std::string text = kept_output(out.stdout_text + out.stderr_text);
    if (out.timed_out) {
        return result(false, false,
                      "Exit timeout\nTimed out after " + std::to_string(seconds) +
                          " s (the limit), killed: nexus-nova sandbox was ended when its timeoutSeconds ran out. Run it "
                          "again with a higher timeoutSeconds (any length; there is no upper limit).\n" + text,
                      dec.capability, action, dec.domain);
    }
    return result(out.exit_code == 0, false, "Exit " + std::to_string(out.exit_code) + "\n" + text, dec.capability, action,
                  dec.domain);
}

}  // namespace nexus::app::broker
