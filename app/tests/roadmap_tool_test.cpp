// nexus application, layer A7: nexus_roadmap at v1 parity (roadmap_tool.h). A recording runner proves the call the
// broker makes; with NEXUS_TEST_NOVA_ROADMAP naming a built tools/roadmap helper, the same module runs it for real.
#include "app/broker/json.h"
#include "app/broker/roadmap_tool.h"
#include "app/broker/ssh_github.h"
#include "tests/check.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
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
    std::vector<std::string> stdins;
    std::vector<int> timeouts;
    CommandOutput next;
    CommandOutput run(const CommandSpec& spec, int timeout_seconds, std::string_view stdin_data) override {
        specs.push_back(spec);
        stdins.emplace_back(stdin_data);
        timeouts.push_back(timeout_seconds);
        return next;
    }
};

class AllowAll final : public PolicyEvaluator {
public:
    mutable std::vector<PolicyQuery> seen;
    PolicyDecision evaluate(const PolicyQuery& q) const override {
        seen.push_back(q);
        PolicyDecision d;
        d.allowed = true;
        d.capability = "bridge." + q.tool + "." + q.action;
        return d;
    }
};

class DenyAll final : public PolicyEvaluator {
public:
    PolicyDecision evaluate(const PolicyQuery&) const override {
        PolicyDecision d;
        d.reason = "POLICY REFUSED by test";
        d.capability = "bridge.nexus_roadmap";
        return d;
    }
};

JsonValue parse(const std::string& text) {
    JsonValue v;
    std::string why;
    check::report(parse_json(text, v, why), "parse_json", __FILE__, __LINE__, why);
    return v;
}

CallerContext emma() { return CallerContext{"emma", "glenn", "mas-bandwidth", false, "sess-rm", false, {}, {}, ""}; }

BrokerDirectory work_dir(const std::string& base) {
    BrokerDirectory d;
    d.ai_work_root_base = base;
    return d;
}

// v1's served schema (drivers/rpc/nexus_rpc/tools.json "nexus_roadmap"), so tools/list shows what v1 showed.
void test_schema_is_v1s() {
    const JsonValue s = parse(roadmap_tool_schema());
    const JsonValue* props = s.find("properties");
    CHECK(props != nullptr && props->is_object());
    if (props == nullptr) return;
    std::vector<std::string> names;
    for (const auto& kv : props->object_val) names.push_back(kv.first);
    CHECK((names == std::vector<std::string>{"action", "topic", "data", "page", "dataPath", "pagePath", "source",
                                             "evidence"}));
    const JsonValue* action = props->find("action");
    const JsonValue* en = action != nullptr ? action->find("enum") : nullptr;
    CHECK(en != nullptr && en->is_array() && en->array_val.size() == 5);
    if (en != nullptr && en->array_val.size() == 5) {
        CHECK(en->array_val[0].string_val == "example" && en->array_val[1].string_val == "render" &&
              en->array_val[2].string_val == "check" && en->array_val[3].string_val == "help" &&
              en->array_val[4].string_val == "version");
    }
    const JsonValue* req = s.find("required");
    CHECK(req != nullptr && req->is_array() && req->array_val.size() == 1 && req->array_val[0].string_val == "action");
    bool closed = true;
    CHECK(s.get_bool("additionalProperties", closed) && !closed);
    CHECK(std::string(roadmap_tool_description()).find("Without pagePath, render returns the Markdown") !=
          std::string::npos);
}

// The call v1's driver makes: `nova-roadmap mcp-call <project>`, the arguments as JSON on standard input, 15 s. The v2
// bridge before this ran `nova-roadmap check --as emma` and dropped data, page, evidence and source.
void test_call_is_v1s_mcp_call() {
    RecordingRunner runner;
    runner.next.exit_code = 0;
    runner.next.stdout_text = "Up to date";
    AllowAll policy;
    const JsonValue args = parse(
        R"J({"action":"check","data":"(:schema 1)","page":"# R\n","source":"docs/roadmap.sexp",)J"
        R"J("evidence":{"b.sexp":"(b)","a.sexp":"(a)"}})J");
    const BrokerInfraResult r =
        handle_roadmap(emma(), args, policy, work_dir("/state/work/"), runner, "/opt/nova/bin", {"NOVA_AI=emma"});
    CHECK(r.ok && !r.refused && r.text == "Up to date");
    CHECK(runner.specs.size() == 1);
    if (runner.specs.size() != 1) return;
    const CommandSpec& spec = runner.specs[0];
    CHECK(spec.program == "/opt/nova/bin/nova-roadmap");
    CHECK((spec.argv == std::vector<std::string>{"/opt/nova/bin/nova-roadmap", "mcp-call", "/state/work/emma"}));
    for (const auto& a : spec.argv) CHECK(a != "--as" && a != "check");
    CHECK((spec.env == std::vector<std::string>{"NOVA_AI=emma"}));
    CHECK(runner.timeouts[0] == kRoadmapTimeoutSeconds && kRoadmapTimeoutSeconds == 15);
    // Every argument reaches the helper unchanged.
    const JsonValue sent = parse(runner.stdins[0]);
    std::string s;
    CHECK(sent.get_string("action", s) && s == "check");
    CHECK(sent.get_string("data", s) && s == "(:schema 1)");
    CHECK(sent.get_string("page", s) && s == "# R\n");
    CHECK(sent.get_string("source", s) && s == "docs/roadmap.sexp");
    const JsonValue* ev = sent.find("evidence");
    CHECK(ev != nullptr && ev->is_object() && ev->object_val.size() == 2);
    if (ev != nullptr) CHECK(ev->get_string("a.sexp", s) && s == "(a)");
    CHECK(policy.seen.size() == 1 && policy.seen[0].tool == "nexus_roadmap" && policy.seen[0].action == "check" &&
          !policy.seen[0].writes && policy.seen[0].target == "nova-roadmap");
}

void test_writes_and_project() {
    RecordingRunner runner;
    runner.next.exit_code = 0;
    AllowAll policy;
    (void)handle_roadmap(emma(), parse(R"({"action":"render","dataPath":"docs/roadmap.sexp","pagePath":"ROADMAP.md"})"),
                         policy, work_dir("/state/work"), runner, "/b", {});
    (void)handle_roadmap(emma(), parse(R"({"action":"render","data":"x"})"), policy, work_dir("/state/work"), runner,
                         "/b", {});
    (void)handle_roadmap(emma(), parse(R"({"action":"check","pagePath":"ROADMAP.md"})"), policy,
                         work_dir("/state/work"), runner, "/b", {});
    CHECK(policy.seen.size() == 3);
    if (policy.seen.size() == 3) CHECK(policy.seen[0].writes && !policy.seen[1].writes && !policy.seen[2].writes);
    // No per-AI root: no project, and the helper says to give contents (v1 without a project).
    (void)handle_roadmap(emma(), parse(R"({"action":"example"})"), policy, BrokerDirectory{}, runner, "/b", {});
    CHECK(runner.specs.size() == 4 && runner.specs.back().argv.size() == 2 && runner.specs.back().argv[1] == "mcp-call");
    // A name that is no single path component never becomes a project.
    CallerContext odd = emma();
    odd.ai_name = "../rowan";
    CHECK(roadmap_project_dir(odd, work_dir("/state/work")).empty());
    odd.ai_name = "..";
    CHECK(roadmap_project_dir(odd, work_dir("/state/work")).empty());
}

void test_refusals() {
    RecordingRunner runner;
    AllowAll policy;
    const char* bad[] = {
        R"({})",                                        // action is required
        R"({"action":"check --as rowan"})",             // no verb smuggling
        R"({"action":"frobnicate"})",
        R"({"action":"help","topic":"secrets"})",
        R"({"action":"check","args":["--as","rowan"]})",  // the old bridge's args are not v1's
        R"({"action":"check","as":"rowan"})",
        R"({"action":"check","timeoutSeconds":600})",
        R"({"action":"check","data":7})",
        R"({"action":"check","evidence":["a"]})",
        R"({"action":"check","evidence":{"a.sexp":1}})",
    };
    for (const char* b : bad) {
        const BrokerInfraResult r = handle_roadmap(emma(), parse(b), policy, work_dir("/w"), runner, "/b", {});
        check::report(!r.ok && r.refused && !r.text.empty(), b, __FILE__, __LINE__, r.text);
    }
    CHECK(runner.specs.empty() && policy.seen.empty());
    const BrokerInfraResult unk =
        handle_roadmap(emma(), parse(R"({"action":"check","pages":"x"})"), policy, work_dir("/w"), runner, "/b", {});
    CHECK(unk.text.find("takes action, topic, data, dataPath, page, pagePath, source and evidence") != std::string::npos);
    // v1's 1 MiB request bound, said as v1 says it; nothing runs.
    JsonValue big = JsonValue::make_object();
    big.set("action", JsonValue::make_string("render"));
    big.set("data", JsonValue::make_string(std::string(kRoadmapRequestLimitBytes, ';')));
    const BrokerInfraResult over = handle_roadmap(emma(), big, policy, work_dir("/w"), runner, "/b", {});
    CHECK(!over.ok && over.text == "Tool request exceeds 1 MiB" && runner.specs.empty());
    big.set("data", JsonValue::make_string(std::string(kRoadmapRequestLimitBytes - 64, ';')));
    runner.next.exit_code = 0;
    const BrokerInfraResult under = handle_roadmap(emma(), big, policy, work_dir("/w"), runner, "/b", {});
    CHECK(under.ok && runner.specs.size() == 1);
    runner.specs.clear();
    policy.seen.clear();
    DenyAll deny;
    const BrokerInfraResult d =
        handle_roadmap(emma(), parse(R"({"action":"check"})"), deny, work_dir("/w"), runner, "/b", {});
    CHECK(!d.ok && d.refused && d.text == "POLICY REFUSED by test" && runner.specs.empty());
}

// v1's answers (drivers/rpc/nexus_rpc/tool_helper.py call).
void test_answers() {
    CommandOutput ok;
    ok.exit_code = 0;
    ok.stdout_text = "OK: wrote ROADMAP.md (12 bytes)\n";
    ok.stderr_text = "noise";
    RoadmapAnswer a = roadmap_answer(ok, 15);
    CHECK(a.ok && a.text == "OK: wrote ROADMAP.md (12 bytes)\n");
    CommandOutput drift;
    drift.exit_code = 2;
    drift.stdout_text = "ignored";
    drift.stderr_text = "DRIFT: core\n";
    a = roadmap_answer(drift, 15);
    CHECK(!a.ok && a.text == "DRIFT: core");
    CommandOutput slow;
    slow.timed_out = true;
    a = roadmap_answer(slow, 15);
    CHECK(!a.ok && a.text == "Timed out after 15 s (the limit), killed: nova-roadmap did not answer in time.");
}

std::string read_file(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

JsonValue str_args(std::initializer_list<std::pair<const char*, std::string>> kv) {
    JsonValue o = JsonValue::make_object();
    for (const auto& p : kv) o.set(p.first, JsonValue::make_string(p.second));
    return o;
}

// The real helper, when the bench built one: every v1 action and both document forms, end to end.
void test_real_helper() {
    const char* helper = std::getenv("NEXUS_TEST_NOVA_ROADMAP");
    if (helper == nullptr || *helper == '\0') {
        std::printf("roadmap_tool_test: NEXUS_TEST_NOVA_ROADMAP unset, real-helper section skipped\n");
        return;
    }
#if !defined(_WIN32)
    const std::filesystem::path h(helper);
    const std::string bin_dir = h.parent_path().string();
    CHECK(h.filename() == "nova-roadmap");
    const std::filesystem::path base =
        std::filesystem::temp_directory_path() / ("nexus-roadmap-test-" + std::to_string(::getpid()));
    std::filesystem::remove_all(base);
    std::filesystem::create_directories(base / "emma" / "docs");
    HostProcessRunner runner;
    AllowAll policy;
    const BrokerDirectory dir = work_dir(base.string());
    const std::vector<std::string> env = {"PATH=/usr/bin:/bin", "HOME=" + base.string()};
    auto call = [&](const JsonValue& args) { return handle_roadmap(emma(), args, policy, dir, runner, bin_dir, env); };

    const BrokerInfraResult ver = call(str_args({{"action", "version"}}));
    CHECK(ver.ok && ver.text.rfind("nova-roadmap ", 0) == 0);
    const BrokerInfraResult help = call(str_args({{"action", "help"}}));
    CHECK(help.ok && help.text.find("render") != std::string::npos);
    const BrokerInfraResult form = call(str_args({{"action", "help"}, {"topic", "form"}}));
    CHECK(form.ok && !form.text.empty() && form.text != help.text);
    const BrokerInfraResult ex = call(str_args({{"action", "example"}}));
    CHECK(ex.ok && ex.text.find("(:schema") != std::string::npos);
    if (!ex.ok) {
        std::fprintf(stderr, "example: %s\n", ex.text.c_str());
        return;
    }
    // Contents: render with no page starts one; check of that page is up to date; a changed page drifts.
    const BrokerInfraResult page = call(str_args({{"action", "render"}, {"data", ex.text}}));
    CHECK(page.ok && page.text.find("nova-work:") != std::string::npos);
    const BrokerInfraResult same = call(str_args({{"action", "check"}, {"data", ex.text}, {"page", page.text}}));
    CHECK(same.ok && same.text == "Up to date");
    std::string stale = page.text;
    const std::size_t tick = stale.find("\xE2\x9C\x85");  // a done cell
    CHECK(tick != std::string::npos);
    if (tick != std::string::npos) stale.replace(tick, 3, "\xE2\x9D\x8C");
    const BrokerInfraResult drift = call(str_args({{"action", "check"}, {"data", ex.text}, {"page", stale}}));
    CHECK(!drift.ok && drift.text.rfind("DRIFT:", 0) == 0);
    const BrokerInfraResult nopage = call(str_args({{"action", "check"}, {"data", ex.text}}));
    CHECK(!nopage.ok && nopage.text == "DRIFT: the roadmap page is missing");
    const BrokerInfraResult src =
        call(str_args({{"action", "render"}, {"data", ex.text}, {"source", "../data/roadmap.sexp"}}));
    CHECK(src.ok && src.text.find("../data/roadmap.sexp") != std::string::npos);
    const BrokerInfraResult baddata = call(str_args({{"action", "render"}, {"data", "#.(eval)"}}));
    CHECK(!baddata.ok && !baddata.text.empty());

    // Paths in the AI's own work dir: render writes the page there, check reads it.
    { std::ofstream(base / "emma" / "docs" / "roadmap.sexp", std::ios::binary) << ex.text; }
    const BrokerInfraResult wrote =
        call(str_args({{"action", "render"}, {"dataPath", "docs/roadmap.sexp"}, {"pagePath", "ROADMAP.md"}}));
    CHECK(wrote.ok && wrote.text.rfind("OK: wrote ROADMAP.md (", 0) == 0);
    CHECK(read_file(base / "emma" / "ROADMAP.md") == page.text);
    const BrokerInfraResult chk =
        call(str_args({{"action", "check"}, {"dataPath", "docs/roadmap.sexp"}, {"pagePath", "ROADMAP.md"}}));
    CHECK(chk.ok && chk.text == "Up to date");
    const BrokerInfraResult twice = call(
        str_args({{"action", "check"}, {"data", ex.text}, {"dataPath", "docs/roadmap.sexp"}, {"pagePath", "ROADMAP.md"}}));
    CHECK(!twice.ok && twice.text.find("give each document once") != std::string::npos);
    const BrokerInfraResult escape =
        call(str_args({{"action", "check"}, {"dataPath", "../rowan/roadmap.sexp"}, {"pagePath", "ROADMAP.md"}}));
    CHECK(!escape.ok && !escape.text.empty());
    const BrokerInfraResult git = call(str_args({{"action", "render"}, {"data", ex.text}, {"pagePath", ".git/x.md"}}));
    CHECK(!git.ok && !std::filesystem::exists(base / "emma" / ".git"));

    // Evidence: an overlay moves a task, applied before render.
    JsonValue ev_args = str_args({{"action", "render"}, {"data", ex.text}});
    JsonValue ev = JsonValue::make_object();
    ev.set("zz-bad.sexp", JsonValue::make_string("(:id \"no-such-task\" :state :done :evidence (\"x\"))"));
    ev_args.set("evidence", ev);
    const BrokerInfraResult evr = call(ev_args);
    CHECK(!evr.ok && !evr.text.empty());

    // The old bridge's argv against the real helper is refused: what this port replaces.
    CommandSpec old;
    old.program = helper;
    old.argv = {helper, "check", "--as", "emma"};
    old.env = env;
    const CommandOutput o = runner.run(old, 15, {});
    CHECK(o.exit_code != 0);
    std::filesystem::remove_all(base);
#endif
}

}  // namespace

int main() {
    test_schema_is_v1s();
    test_call_is_v1s_mcp_call();
    test_writes_and_project();
    test_refusals();
    test_answers();
    test_real_helper();
    return check::finish("roadmap_tool_test");
}
