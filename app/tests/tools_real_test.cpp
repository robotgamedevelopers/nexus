// Part one: nexus_health, nexus_version, and nexus_tools from assets compiled into the
// broker. No clock, socket, process, or system temp directory. cases.json is the v1 record.
#include "app/broker/mcp_server.h"
#include "app/broker/policy.h"
#include "app/broker/status_tools.h"
#include "app/broker/toolkit.h"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#ifndef NEXUS_TOOLS_REAL_ASSETS
#error NEXUS_TOOLS_REAL_ASSETS
#endif
#ifndef NEXUS_TOOLS_REAL_WS
#error NEXUS_TOOLS_REAL_WS
#endif

namespace {

int g_fails = 0;
constexpr char kNl = 10;

const char* kNoProcess = "This build does not run the fleet controller or the sandbox.";
const char* kFirstTab =
    "These figures are the first tab for this AI, until row 1.3 carries the real session.";
const char* kToolsMissing = "Tools: missing (drops are not measured).";

std::string snippet(std::string s) {
    for (char& c : s) {
        if (c == kNl) c = '|';
        if (c == 9) c = ' ';
    }
    if (s.size() > 220) s.resize(220);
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

nexus::app::broker::CallerContext person(const std::string& ai, bool admin) {
    nexus::app::broker::CallerContext c;
    c.ai_name = ai;
    c.owner = ai;
    c.account = ai;
    c.session_id = "0";
    c.is_admin = admin;
    return c;
}

bool false_phrase(const std::string& text) {
    return text.find("the server login's store") != std::string::npos ||
           text.find("an AI granted secrets.exec may call it") != std::string::npos ||
           text.find("an AI granted the explicit secrets.exec capability") != std::string::npos;
}

void test_assemble() {
    using namespace nexus::app::broker;
    expect_eq(format_waiting_mail(3, 2, 18), "Waiting 3 (2 in driver, oldest 18m)", "waiting mail");
    expect_eq(format_waiting_mail(1, 0, 9), "Waiting 1", "waiting mail no driver");
    expect_eq(format_waiting_mail(2, 1, -5), "Waiting 2 (1 in driver, oldest 0m)", "waiting mail clamp");

    SessionReadout none;
    WaitingMail mail;
    RunningStatus bare = assemble_running_status("2.0.0", "missing", "missing", none, false, mail, {});
    CallerContext caller = person("quill", false);
    caller.health.drops.push_back({"cause", "detail"});
    apply_running_status(caller, bare);
    expect(caller.health.drops.size() == 1, "drops kept");
    expect(!caller.health.drops_measured, "drops not measured");
    expect(caller.health.first_tab_figures, "first tab flag");
    const std::string health = format_health_report(caller.health);
    expect(health.find(kToolsMissing) != std::string::npos, "tools missing");
    expect(health.find("Tools: up") == std::string::npos, "tools not claimed up");
    expect(health.find("last cause") == std::string::npos, "unmeasured drops are not a reading");
    expect(health.find("Bus: none for this AI.") != std::string::npos, "no session bus");
    expect(health.find("unknown has no setting") != std::string::npos, "no session harness");
    expect(health.find(kFirstTab) != std::string::npos, "first tab sentence");
    expect(health.find("answers no bus query") == std::string::npos, "no session does not claim the bus is unqueryable");
    const std::string version_none = std::string("server: 2.0.0 (build missing, commit missing)") + kNl +
                                     "client: none connected";
    expect_eq(format_version_report(caller.versions), version_none, "version none");
    expect(format_version_report(caller.versions).find("1.0.73") == std::string::npos, "not v1 version");

    SessionReadout claude;
    claude.present = true;
    claude.harness = "claude";
    claude.subagent_labels = {"a"};
    claude.child_count = 3;
    claude.subagent_limit = 1024;
    mail.waiting = 2;
    mail.in_driver = 1;
    mail.oldest_minutes = 4;
    RunningStatus live = assemble_running_status("2.0.0", "missing", "missing", claude, true, mail, {"win"});
    apply_running_status(caller, live);
    const std::string live_health = format_health_report(caller.health);
    expect(live_health.find("Bus: delivering; 2 messages waiting for this turn (1 in driver, oldest 4m).") !=
               std::string::npos,
           "query bus");
    expect(live_health.find(kToolsMissing) != std::string::npos, "live tools missing");
    expect(live_health.find("Tools: up") == std::string::npos, "live tools not up");
    expect(live_health.find(kFirstTab) != std::string::npos, "live first tab");
    expect(live_health.find("1 running, and 2 background programs; at most 1024") != std::string::npos, "slots");
    expect(live_health.find("answers no bus query") == std::string::npos, "a counted bus is a query");
    const std::string version_client = std::string("server: 2.0.0 (build missing, commit missing)") + kNl +
                                       "client: missing (win)";
    expect_eq(format_version_report(caller.versions), version_client, "version client");
    expect(format_version_report(caller.versions).find("version not reported") == std::string::npos,
           "client not a fake reading");
    expect(format_version_report(caller.versions).find("before 1.0.27") == std::string::npos, "client not the old unknown");
    expect(format_version_report(caller.versions).find("1.0.73") == std::string::npos, "client not v1");

    RunningStatus broken =
        assemble_running_status("2.0.0", "missing", "missing", claude, true, mail, {"win"}, true, "store unreadable");
    apply_running_status(caller, broken);
    const std::string broken_health = format_health_report(caller.health);
    expect(broken_health.find("Bus: not answering: store unreadable.") != std::string::npos, "bus error");
    expect(broken_health.find("delivering") == std::string::npos, "broken bus is not delivering");
    expect(broken_health.find(kToolsMissing) != std::string::npos, "broken tools missing");

    RunningStatus silent = assemble_running_status("2.0.0", "missing", "missing", claude, true, mail, {}, true, "");
    apply_running_status(caller, silent);
    expect(format_health_report(caller.health).find("Bus: not answering: the bus is not answering.") != std::string::npos,
           "bus unnamed");

    WaitingMail one;
    one.waiting = 1;
    RunningStatus singular = assemble_running_status("2.0.0", "missing", "missing", claude, true, one, {});
    apply_running_status(caller, singular);
    expect(format_health_report(caller.health).find("1 message waiting") != std::string::npos, "one message");

    SessionReadout anti;
    anti.present = true;
    anti.harness = "antigravity";
    anti.subagent_limit = 8;
    RunningStatus anti_status = assemble_running_status("2.0.0", "missing", "missing", anti, false, mail, {});
    apply_running_status(caller, anti_status);
    expect(format_health_report(caller.health).find("antigravity has no setting") != std::string::npos, "antigravity limit");

    SessionReadout sender;
    sender.present = true;
    sender.harness = "grok";
    sender.subagent_limit = 1024;
    sender.native_bus_sender = true;
    RunningStatus sent = assemble_running_status("2.0.0", "missing", "missing", sender, false, mail, {});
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
    DefaultPolicyEvaluator policy(dir);
    int skipped = 0;
    int checked = 0;
    for (const JsonValue& item : cases->array_val) {
        const std::string tool = jstr(item, "tool");
        if (tool != "nexus_tools") {
            ++skipped;
            continue;
        }
        ++checked;
        const std::string id = jstr(item, "id");
        const JsonValue* args = item.find("args");
        const JsonValue* exp = item.find("expect");
        if (!args || !exp) {
            fail(id + " missing args");
            continue;
        }
        const std::string who = jstr(item, "caller");
        const CallerContext caller = person(who.empty() ? "quill" : who, false);
        const BrokerInfraResult result = handle_toolkit(caller, *args, policy, dir);
        expect(result.text.find("HostNovaBridge") == std::string::npos, id + " bridge sentence");
        const std::string action = jstr(*args, "action");
        const bool no_process = action == "plan" || action == "check" || action == "probe";
        if (no_process) {
            expect(result.refused && !result.ok, id + " refused");
            expect_eq(result.text, kNoProcess, id + " no process");
            continue;
        }
        bool present = false;
        const bool is_error = jbool(*exp, "is_error", false, &present);
        if (present) expect(result.ok == !is_error, id + " is_error");
        if (const JsonValue* text = exp->find("text"); text && text->is_string()) {
            expect_eq(result.text, v2_toolkit_text(text->string_val), id + " text");
        }
        if (const JsonValue* file = exp->find("text_file"); file && file->is_string()) {
            std::string read_err;
            const std::string want = read_file(root + "/" + file->string_val, read_err);
            if (!read_err.empty()) fail(id + " " + read_err);
            else expect_eq(result.text, v2_toolkit_text(want), id + " file");
        }
        expect(!false_phrase(result.text), id + " secrets sentence");
        if (const JsonValue* calls = exp->find("calls"); calls && calls->is_array() && !calls->array_val.empty()) {
            fail(id + " would run a program");
        }
    }
    expect(checked == 34, "nexus_tools case count");
    std::printf("ws-tools nexus_tools checked %d; left for their own ports: %d\n", checked, skipped);
}

nexus::app::broker::JsonValue tool_args(const char* action, const char* tool, const char* name) {
    using namespace nexus::app::broker;
    JsonValue args = JsonValue::make_object();
    args.set("action", JsonValue::make_string(action));
    if (tool != nullptr && tool[0] != 0) args.set("tool", JsonValue::make_string(tool));
    if (name != nullptr && name[0] != 0) args.set("name", JsonValue::make_string(name));
    return args;
}

void test_embedded() {
    using namespace nexus::app::broker;
    const auto& paths = embedded_toolkit_asset_paths();
    expect(paths.size() > 20, "embedded asset count");
    bool ports = false;
    bool health = false;
    bool bad = false;
    for (const std::string_view path : paths) {
        if (path == "ports.json") ports = true;
        if (path == "fleet/health.yml") health = true;
        if (path.find("..") != std::string_view::npos) bad = true;
        for (unsigned char c : path) {
            if (c == 92) bad = true;
        }
    }
    expect(ports && health && !bad, "embedded names");

    auto cmp = [](const char* rel) {
        std::string emb;
        expect(copy_embedded_toolkit_asset(rel, emb), std::string("embed ") + rel);
        std::string err;
        const std::string disk = read_file(std::string(NEXUS_TOOLS_REAL_ASSETS) + "/" + rel, err);
        expect(err.empty(), err.empty() ? std::string("read ") + rel : err);
        expect_eq(emb, disk, std::string("bytes ") + rel);
    };
    cmp("plays.txt");
    cmp("fleet/health.yml");
    cmp("ports.json");

    BrokerDirectory files;
    files.toolkit_assets = NEXUS_TOOLS_REAL_ASSETS;
    BrokerDirectory embedded;
    DefaultPolicyEvaluator policy(files);
    const CallerContext caller = person("quill", false);
    const BrokerInfraResult plays_e = handle_toolkit(caller, tool_args("plays", "fleet", ""), policy, embedded);
    const BrokerInfraResult plays_f = handle_toolkit(caller, tool_args("plays", "fleet", ""), policy, files);
    expect(plays_e.ok && plays_f.ok, "plays ok");
    expect_eq(plays_e.text, plays_f.text, "plays embed matches directory");
    const BrokerInfraResult show_e = handle_toolkit(caller, tool_args("show", "fleet", "health"), policy, embedded);
    const BrokerInfraResult show_f = handle_toolkit(caller, tool_args("show", "fleet", "health"), policy, files);
    expect(show_e.ok && show_f.ok, "show health ok");
    expect_eq(show_e.text, show_f.text, "show health embed matches directory");
    expect(!false_phrase(plays_e.text) && !false_phrase(show_e.text), "embed secrets sentence");

    const BrokerInfraResult plan =
        handle_toolkit(caller, tool_args("plan", "fleet", "health"), policy, embedded);
    expect(plan.refused && !plan.ok, "plan refused without a directory");
    expect_eq(plan.text, kNoProcess, "plan does not run");

    for (const char* bad_name : {"../x", "..", "a/b"}) {
        const BrokerInfraResult rejected =
            handle_toolkit(caller, tool_args("show", "fleet", bad_name), policy, embedded);
        expect(rejected.refused, std::string("reject ") + bad_name);
        expect(rejected.text.find("a play name must not contain") != std::string::npos,
               std::string("reject text ") + bad_name);
    }
}

}  // namespace

int main() {
    test_assemble();
    test_tool_catalog();
    test_ws_tools();
    test_embedded();
    if (g_fails != 0) {
        std::fprintf(stderr, "%d failed\n", g_fails);
        return 1;
    }
    std::printf("tools real ok\n");
    return 0;
}
