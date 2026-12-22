// Row 1.7: nexus_tools against the v1 ws-tools cases, health/version assembled from
// server facts (no clock), and nexus_secrets exec. cases.json is the v1 record.
// overrides.json names each deliberate v2 difference. Grants in a case are the v1
// scenario only: this test never reads them, and v2 has no secrets.exec-name grant.
#include "app/broker/mcp_server.h"
#include "app/broker/policy.h"
#include "app/broker/ssh_github.h"
#include "app/broker/status_tools.h"
#include "app/broker/toolkit.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#ifndef NEXUS_TOOLS_REAL_ASSETS
#error NEXUS_TOOLS_REAL_ASSETS
#endif
#ifndef NEXUS_TOOLS_REAL_WS
#error NEXUS_TOOLS_REAL_WS
#endif
#ifndef NEXUS_TOOLS_REAL_SECRETS
#error NEXUS_TOOLS_REAL_SECRETS
#endif

namespace {

int g_fails = 0;

std::string snippet(std::string s) {
    for (char& c : s) {
        if (c == '\n') c = '|';
        if (c == '\t') c = ' ';
    }
    if (s.size() > 180) s.resize(180);
    return s;
}

void fail(const std::string& msg) {
    std::fprintf(stderr, "FAIL %s\n", msg.c_str());
    ++g_fails;
}

void expect(bool ok, const std::string& msg) {
    if (!ok) fail(msg);
}

void expect_eq(const std::string& got, const std::string& want, const std::string& what) {
    if (got != want) fail(what + " got [" + snippet(got) + "] want [" + snippet(want) + "]");
}

std::string read_file(const std::string& path, std::string& err) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        err = "cannot read " + path;
        return {};
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

bool load_json(const std::string& path, nexus::app::broker::JsonValue& out, std::string& err) {
    const std::string text = read_file(path, err);
    if (!err.empty()) return false;
    return nexus::app::broker::parse_json(text, out, err);
}

std::string jstr(const nexus::app::broker::JsonValue& obj, const char* key) {
    const nexus::app::broker::JsonValue* v = obj.find(key);
    return (v && v->is_string()) ? v->string_val : std::string();
}

bool jbool(const nexus::app::broker::JsonValue& obj, const char* key, bool fallback, bool* present) {
    const nexus::app::broker::JsonValue* v = obj.find(key);
    if (!v || !v->is_bool()) {
        if (present) *present = false;
        return fallback;
    }
    if (present) *present = true;
    return v->bool_val;
}

std::string base_name(const std::string& path) {
    const auto slash = path.find_last_of("/");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string subst_fleet(std::string s, const std::string& fleet) {
    const std::string token = "{fleet_root}";
    for (std::size_t at = 0; (at = s.find(token, at)) != std::string::npos; at += fleet.size()) {
        s.replace(at, token.size(), fleet);
    }
    return s;
}

std::map<std::string, std::string> env_map(const std::vector<std::string>& env) {
    std::map<std::string, std::string> out;
    for (const std::string& kv : env) {
        const auto eq = kv.find('=');
        if (eq == std::string::npos) out[kv] = "";
        else out[kv.substr(0, eq)] = kv.substr(eq + 1);
    }
    return out;
}

nexus::app::broker::CallerContext person(const std::string& ai, bool admin) {
    nexus::app::broker::CallerContext c;
    c.ai_name = ai;
    c.owner = ai;
    c.account = ai;
    c.session_id = "0";
    c.is_admin = admin;
    return c;
}

std::uint64_t frozen_ms() { return 1; }

struct RecordingRunner final : nexus::app::broker::ProcessRunner {
    struct Seen {
        nexus::app::broker::CommandSpec spec;
        int timeout = 0;
    };
    std::vector<Seen> seen;
    enum class Kind { Toolkit, Secrets };
    Kind kind = Kind::Secrets;

    nexus::app::broker::CommandOutput run(const nexus::app::broker::CommandSpec& spec, int timeout_seconds,
                                          std::string_view) override {
        seen.push_back(Seen{spec, timeout_seconds});
        nexus::app::broker::CommandOutput out;
        out.exit_code = 0;
        if (kind == Kind::Secrets) {
            out.stdout_text = "ran\n";
            return out;
        }
        const std::string base = base_name(spec.program);
        if (base == "nexus-sandbox") {
            const std::string action = spec.argv.size() > 1 ? spec.argv[1] : "";
            if (action == "probe") {
                out.exit_code = 3;
                out.stdout_text = "probe: wall missing\n";
            } else {
                out.stdout_text = "sandbox backend: stub-wall ok\n";
            }
            return out;
        }
        bool seat = false;
        bool version = false;
        for (const std::string& arg : spec.argv) {
            if (arg.find("seat.yml") != std::string::npos) seat = true;
            if (arg == "--version") version = true;
        }
        if (version) {
            out.stdout_text = "ansible-playbook [core 2.18.1]\n";
            return out;
        }
        if (seat) {
            out.exit_code = 4;
            out.stdout_text = "ERROR! seat: boom\n";
            return out;
        }
        out.stdout_text = "\nplaybook: health\n\n  play #1 (all): health\tTAGS: []\n    tasks:\n      ping\tTAGS: []\n";
        return out;
    }
};

struct MapVault final : nexus::app::broker::VaultSecretStore {
    std::map<std::string, std::string> have;
    bool serve = true;
    std::string error;
    std::string path;
    int reads = 0;

    bool write_secret(std::string_view, std::string_view, std::string_view, std::string& out_error) override {
        out_error = "write is not this test";
        return false;
    }

    bool read_secret(std::string_view vault_path, std::string_view key_name, std::string& out_value, bool& out_present,
                     std::string& out_error) override {
        ++reads;
        path = std::string(vault_path);
        out_value.clear();
        out_present = false;
        out_error.clear();
        if (!error.empty()) {
            out_error = error;
            return false;
        }
        if (!serve) return false;
        const auto it = have.find(std::string(key_name));
        if (it == have.end()) return true;
        out_value = it->second;
        out_present = true;
        return true;
    }
};

void test_assemble() {
    using namespace nexus::app::broker;
    expect_eq(format_waiting_mail(3, 2, 18), "Waiting 3 (2 in driver, oldest 18m)", "waiting mail");
    expect_eq(format_waiting_mail(1, 0, 9), "Waiting 1", "waiting mail no driver");
    expect_eq(format_waiting_mail(2, 1, -5), "Waiting 2 (1 in driver, oldest 0m)", "waiting mail clamp");

    SessionReadout none;
    WaitingMail mail;
    RunningStatus bare = assemble_running_status("1.0.73", "", "", none, false, mail, {});
    CallerContext caller = person("quill", false);
    apply_running_status(caller, bare);
    const std::string health = format_health_report(caller.health);
    expect(health.find("Bus: none for this AI.") != std::string::npos, "no session bus");
    expect(health.find("unknown has no setting") != std::string::npos, "no session harness");
    expect(health.find("answers no bus query") == std::string::npos, "no session does not claim the bus is unqueryable");
    expect_eq(format_version_report(caller.versions), "server: 1.0.73 (build none)\nclient: none connected", "version none");

    SessionReadout claude;
    claude.present = true;
    claude.harness = "claude";
    claude.subagent_labels = {"a"};
    claude.child_count = 3;
    claude.subagent_limit = 1024;
    mail.waiting = 2;
    mail.in_driver = 1;
    mail.oldest_minutes = 4;
    RunningStatus live = assemble_running_status("1.0.73", "abc", "def", claude, true, mail, {"win"});
    apply_running_status(caller, live);
    const std::string live_health = format_health_report(caller.health);
    expect(live_health.find("Bus: delivering; 2 messages waiting for this turn (1 in driver, oldest 4m).") !=
               std::string::npos,
           "query bus");
    expect(live_health.find("1 running, and 2 background programs; at most 1024") != std::string::npos, "slots");
    expect(live_health.find("answers no bus query") == std::string::npos, "a counted bus is a query");
    expect_eq(format_version_report(caller.versions),
              "server: 1.0.73 (build abc, commit def)\nclient: version not reported (win)", "version client");
    expect(format_version_report(caller.versions).find("before 1.0.27") == std::string::npos, "client version reported");

    WaitingMail one;
    one.waiting = 1;
    RunningStatus singular = assemble_running_status("1.0.73", "", "", claude, true, one, {});
    apply_running_status(caller, singular);
    expect(format_health_report(caller.health).find("1 message waiting") != std::string::npos, "one message");

    SessionReadout anti;
    anti.present = true;
    anti.harness = "antigravity";
    anti.subagent_limit = 8;
    RunningStatus anti_status = assemble_running_status("1.0.73", "", "", anti, false, mail, {});
    apply_running_status(caller, anti_status);
    expect(format_health_report(caller.health).find("antigravity has no setting") != std::string::npos, "antigravity limit");

    SessionReadout sender;
    sender.present = true;
    sender.harness = "grok";
    sender.subagent_limit = 1024;
    sender.native_bus_sender = true;
    RunningStatus sent = assemble_running_status("1.0.73", "", "", sender, false, mail, {});
    apply_running_status(caller, sent);
    const std::string sent_health = format_health_report(caller.health);
    expect(sent_health.find("you send over the message bus") != std::string::npos, "sender bus");
    expect(sent_health.find("answers no bus query") == std::string::npos, "sender is not the native lie");
}

void test_tool_catalog() {
    using namespace nexus::app::broker;
    McpServer server{BrokerConfig{}};
    bool found = false;
    for (const ToolSpec& tool : server.tools()) {
        if (tool.name != "nexus_tools") continue;
        found = true;
        expect(tool.description.find("HostNovaBridge") == std::string::npos, "schema is not the bridge sentence");
        const std::string schema = dump_json(tool.input_schema);
        expect(schema.find("\"catalog\"") != std::string::npos, "catalog action");
        expect(schema.find("\"probe\"") != std::string::npos, "probe action");
        expect(schema.find("\"additionalProperties\":false") != std::string::npos ||
                   schema.find("\"additionalProperties\": false") != std::string::npos,
               "additionalProperties false");
    }
    expect(found, "nexus_tools is advertised");
}

void test_ws_tools() {
    using namespace nexus::app::broker;
    const std::string root = NEXUS_TOOLS_REAL_WS;
    JsonValue doc;
    std::string err;
    if (!load_json(root + "/cases.json", doc, err)) {
        fail(err);
        return;
    }
    const JsonValue* cases = doc.find("cases");
    if (!cases || !cases->is_array()) {
        fail("ws-tools cases");
        return;
    }
    BrokerDirectory dir;
    dir.toolkit_assets = NEXUS_TOOLS_REAL_ASSETS;
    dir.nova_bin_dir = "/tmp/nexus-tools-real-release/bin";
    const std::string fleet = (std::filesystem::path(dir.nova_bin_dir).parent_path() / "drivers" / "fleet").string();
    DefaultPolicyEvaluator policy(dir);
    int skipped = 0;
    for (const JsonValue& item : cases->array_val) {
        const std::string tool = jstr(item, "tool");
        if (tool != "nexus_tools") {
            ++skipped;
            continue;
        }
        const std::string id = jstr(item, "id");
        const JsonValue* args = item.find("args");
        const JsonValue* exp = item.find("expect");
        if (!args || !exp) {
            fail(id + " missing args");
            continue;
        }
        RecordingRunner runner;
        runner.kind = RecordingRunner::Kind::Toolkit;
        const CallerContext caller = person(jstr(item, "caller").empty() ? "quill" : jstr(item, "caller"), false);
        const BrokerInfraResult result = handle_toolkit(caller, *args, policy, dir, runner);
        expect(result.text.find("HostNovaBridge") == std::string::npos, id + " bridge sentence");
        bool present = false;
        const bool is_error = jbool(*exp, "is_error", false, &present);
        if (present) expect(result.ok == !is_error, id + " is_error");
        if (const JsonValue* text = exp->find("text"); text && text->is_string()) {
            expect_eq(result.text, text->string_val, id + " text");
        }
        if (const JsonValue* file = exp->find("text_file"); file && file->is_string()) {
            std::string read_err;
            const std::string want = read_file(root + "/" + file->string_val, read_err);
            if (!read_err.empty()) fail(id + " " + read_err);
            else expect_eq(result.text, want, id + " file");
        }
        const JsonValue* calls = exp->find("calls");
        if (!calls || !calls->is_array()) continue;
        if (calls->array_val.size() != runner.seen.size()) {
            fail(id + " spawn count");
            continue;
        }
        for (std::size_t i = 0; i < calls->array_val.size(); ++i) {
            const JsonValue& want = calls->array_val[i];
            const RecordingRunner::Seen& got = runner.seen[i];
            const std::string program = jstr(want, "program");
            expect(base_name(got.spec.program) == program, id + " program " + base_name(got.spec.program));
            expect(got.spec.argv.empty() || got.spec.argv[0] == got.spec.program, id + " argv0");
            const JsonValue* argv = want.find("argv");
            if (!argv || !argv->is_array()) {
                fail(id + " argv");
                continue;
            }
            if (got.spec.argv.size() != argv->array_val.size() + 1) {
                fail(id + " argv length");
                continue;
            }
            for (std::size_t a = 0; a < argv->array_val.size(); ++a) {
                const std::string piece = argv->array_val[a].is_string() ? argv->array_val[a].string_val : std::string();
                expect_eq(got.spec.argv[a + 1], subst_fleet(piece, fleet), id + " argv " + std::to_string(a));
            }
            const auto env = env_map(got.spec.env);
            if (const JsonValue* want_env = want.find("env")) {
                for (const auto& kv : want_env->object_val) {
                    const auto it = env.find(kv.first);
                    if (kv.second.is_null()) {
                        expect(it == env.end(), id + " " + kv.first + " must be unset");
                    } else if (kv.second.is_string()) {
                        const std::string value = it == env.end() ? std::string("<unset>") : it->second;
                        expect_eq(value, subst_fleet(kv.second.string_val, fleet), id + " env " + kv.first);
                    }
                }
            }
            if (program == "python3.13") {
                expect(got.timeout == 10, id + " fleet timeout");
                expect(env.count("HOME") == 1 && env.at("HOME") == got.spec.cwd, id + " HOME");
                expect(env.count("TMPDIR") == 1 && env.at("TMPDIR") == got.spec.cwd, id + " TMPDIR");
            }
            if (program == "nexus-sandbox") {
                expect(got.timeout == 12, id + " sandbox timeout");
                expect(env.count("HOME") == 0, id + " sandbox HOME unset");
            }
        }
    }
    std::printf("ws-tools nexus_tools checked; left for their own ports: %d\n", skipped);
}

struct SecretOutcome {
    bool is_error = false;
    std::string text;
    bool spawned = false;
    int timeout = 0;
    std::map<std::string, std::string> env;
    int reads = 0;
    std::string path;
};

SecretOutcome run_secret(const nexus::app::broker::CallerContext& caller, const nexus::app::broker::JsonValue& args,
                         MapVault& vault, nexus::app::broker::BrokerDirectory dir, bool via_mcp,
                         RecordingRunner& runner) {
    using namespace nexus::app::broker;
    SecretOutcome out;
    runner.kind = RecordingRunner::Kind::Secrets;
    runner.seen.clear();
    if (via_mcp) {
        JsonValue arguments = args;
        JsonValue params = JsonValue::make_object();
        params.set("name", JsonValue::make_string("nexus_secrets"));
        params.set("arguments", std::move(arguments));
        JsonValue req = JsonValue::make_object();
        req.set("jsonrpc", JsonValue::make_string("2.0"));
        req.set("id", JsonValue::make_int(1));
        req.set("method", JsonValue::make_string("tools/call"));
        req.set("params", std::move(params));
        BrokerConfig cfg;
        cfg.directory = std::move(dir);
        cfg.process_runner = &runner;
        cfg.vault_store = &vault;
        cfg.clock_ms = frozen_ms;
        McpServer server(std::move(cfg));
        const std::string raw = server.handle_json(caller, dump_json(req));
        JsonValue resp;
        std::string err;
        if (!parse_json(raw, resp, err)) {
            out.text = err;
            out.is_error = true;
            return out;
        }
        const JsonValue* result = resp.find("result");
        if (!result) {
            out.text = raw;
            out.is_error = true;
            return out;
        }
        const JsonValue* flag = result->find("isError");
        out.is_error = flag && flag->is_bool() && flag->bool_val;
        const JsonValue* content = result->find("content");
        if (content && content->is_array() && !content->array_val.empty()) {
            const JsonValue* text = content->array_val[0].find("text");
            if (text && text->is_string()) out.text = text->string_val;
        }
    } else {
        DefaultPolicyEvaluator policy(dir);
        const BrokerInfraResult result = handle_secrets(caller, args, policy, dir, runner, {}, nullptr, &vault, nullptr);
        out.is_error = !result.ok;
        out.text = result.text;
    }
    out.spawned = !runner.seen.empty();
    if (!runner.seen.empty()) {
        out.timeout = runner.seen[0].timeout;
        out.env = env_map(runner.seen[0].spec.env);
    }
    out.reads = vault.reads;
    out.path = vault.path;
    return out;
}

void check_expect(const std::string& name, const SecretOutcome& got, const nexus::app::broker::JsonValue& exp) {
    bool present = false;
    const bool is_error = jbool(exp, "is_error", false, &present);
    if (present) expect(got.is_error == is_error, name + " is_error");
    present = false;
    const bool spawned = jbool(exp, "spawned", false, &present);
    if (present) expect(got.spawned == spawned, name + " spawned");
    if (const nexus::app::broker::JsonValue* timeout = exp.find("timeout_seconds"); timeout && timeout->is_int()) {
        expect(got.timeout == static_cast<int>(timeout->int_val), name + " timeout");
    }
    if (const nexus::app::broker::JsonValue* text = exp.find("text"); text && text->is_string()) {
        expect_eq(got.text, text->string_val, name + " text");
    }
    if (const nexus::app::broker::JsonValue* has = exp.find("text_has"); has && has->is_string()) {
        expect(got.text.find(has->string_val) != std::string::npos, name + " text_has " + snippet(got.text));
    }
    if (const nexus::app::broker::JsonValue* env = exp.find("env")) {
        for (const auto& kv : env->object_val) {
            if (!kv.second.is_string()) continue;
            const auto it = got.env.find(kv.first);
            const std::string value = it == got.env.end() ? std::string("<unset>") : it->second;
            expect_eq(value, kv.second.string_val, name + " env " + kv.first);
        }
    }
}

void test_secrets() {
    using namespace nexus::app::broker;
    const std::string root = NEXUS_TOOLS_REAL_SECRETS;
    JsonValue cases_doc;
    JsonValue over_doc;
    std::string err;
    if (!load_json(root + "/cases.json", cases_doc, err)) {
        fail(err);
        return;
    }
    err.clear();
    if (!load_json(root + "/overrides.json", over_doc, err)) {
        fail(err);
        return;
    }
    const JsonValue* cases = cases_doc.find("cases");
    const JsonValue* overs = over_doc.find("cases");
    if (!cases || !cases->is_array() || !overs || !overs->is_array()) {
        fail("secrets fixture shape");
        return;
    }
    std::map<std::string, const JsonValue*> overrides;
    for (const JsonValue& over : overs->array_val) {
        const std::string name = jstr(over, "name");
        const std::string reason = jstr(over, "reason");
        if (name.empty() || reason.empty()) {
            fail("override missing name or reason");
            continue;
        }
        overrides[name] = &over;
        std::printf("differ from v1: %s: %s\n", name.c_str(), reason.c_str());
    }
    std::map<std::string, int> names;
    for (const JsonValue& item : cases->array_val) names[jstr(item, "name")]++;
    for (const auto& kv : overrides) {
        if (names[kv.first] != 1) fail("override names no case: " + kv.first);
    }
    for (const JsonValue& item : cases->array_val) {
        const std::string name = jstr(item, "name");
        const JsonValue* caller_v = item.find("caller");
        const JsonValue* args = item.find("args");
        if (!caller_v || !args) {
            fail(name + " shape");
            continue;
        }
        bool admin_present = false;
        const CallerContext caller = person(jstr(*caller_v, "ai"), jbool(*caller_v, "admin", false, &admin_present));
        MapVault vault;
        if (const JsonValue* held = item.find("vault")) {
            for (const auto& kv : held->object_val) {
                if (kv.second.is_string()) vault.have[kv.first] = kv.second.string_val;
            }
        }
        RecordingRunner runner;
        BrokerDirectory dir;
        const bool via_mcp = jstr(item, "via") == "mcp";
        const SecretOutcome got = run_secret(caller, *args, vault, dir, via_mcp, runner);
        const auto over = overrides.find(name);
        const JsonValue* exp = item.find("expect");
        if (over != overrides.end()) {
            const JsonValue* replacement = over->second->find("expect");
            if (!replacement) {
                fail(name + " override has no expect");
                continue;
            }
            exp = replacement;
        }
        if (!exp) {
            fail(name + " no expect");
            continue;
        }
        check_expect(name, got, *exp);
        if (got.reads > 0) {
            expect_eq(got.path, "vault/" + caller.ai_name + "/" + caller.account, name + " vault path");
        }
        expect(got.text.find("secrets.exec-name") == std::string::npos, name + " mentions a per-name grant");
    }

    // Store that does not serve reads: the test map is the seam (broker f9). No grant is consulted.
    {
        MapVault vault;
        vault.serve = false;
        BrokerDirectory dir;
        dir.raw_secrets_for_tests["API_KEY_DEMO"] = "top-secret-demo-val";
        JsonValue args;
        std::string perr;
        expect(parse_json(
                   "{\"action\":\"exec\",\"command\":[\"/opt/nexus-tools-real/holder\"],\"only\":[\"API_KEY_DEMO\"]}",
                   args, perr),
               perr);
        RecordingRunner runner;
        const SecretOutcome got = run_secret(person("marlow", true), args, vault, dir, false, runner);
        expect(!got.is_error && got.spawned, "test map injects when the store does not serve reads");
        const auto demo = got.env.find("API_KEY_DEMO");
        expect(demo != got.env.end() && demo->second == "top-secret-demo-val", "test map value");
        expect(got.env.count("UNREQUESTED_SECRET") == 0, "unrequested secret stays out");
    }
    // A NUL in the vault is unusable. Nothing is spawned and the test map is not a fallback.
    {
        MapVault vault;
        vault.have["API_KEY"] = std::string("a\0b", 3);
        BrokerDirectory dir;
        dir.raw_secrets_for_tests["API_KEY"] = "from-map";
        JsonValue args;
        std::string perr;
        expect(parse_json("{\"action\":\"exec\",\"command\":[\"/opt/nexus-tools-real/holder\"],\"only\":[\"API_KEY\"]}",
                          args, perr),
               perr);
        RecordingRunner runner;
        const SecretOutcome got = run_secret(person("marlow", true), args, vault, dir, false, runner);
        expect(got.is_error && !got.spawned, "nul secret does not spawn");
        expect(got.text.find("reason=no-name") != std::string::npos, "nul secret is missing");
        expect(got.env.count("API_KEY") == 0, "nul secret is not injected");
    }
    {
        MapVault vault;
        vault.error = "disk failed";
        JsonValue args;
        std::string perr;
        expect(parse_json("{\"action\":\"exec\",\"command\":[\"/opt/nexus-tools-real/holder\"],\"only\":[\"API_KEY\"]}",
                          args, perr),
               perr);
        RecordingRunner runner;
        const SecretOutcome got = run_secret(person("marlow", true), args, vault, BrokerDirectory{}, false, runner);
        expect(!got.spawned, "store error does not spawn");
        expect_eq(got.text, "SECRETS EXEC REFUSED reason=other: disk failed", "store error");
    }
}

}  // namespace

int main() {
    test_assemble();
    test_tool_catalog();
    test_ws_tools();
    test_secrets();
    if (g_fails != 0) {
        std::fprintf(stderr, "%d failed\n", g_fails);
        return 1;
    }
    std::printf("tools real ok\n");
    return 0;
}
