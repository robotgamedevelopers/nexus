// nexus-tools unit tests. No clock, sockets, or network: the answers are the embedded catalog.
#include "app/toolkit/host_runner.h"
#include "app/toolkit/toolkit.h"
#include "app/broker/json.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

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

void test_edge_cases() {
    // Malformed, trailing, duplicate, case-colliding, wrong-typed, and boundary-sized requests fail closed.
    for (const char* bad_json : {
             "",
             "[]",
             "{\"action\":\"help\"} {}",
             "{\"action\":\"help\",\"action\":\"catalog\"}",
             "{\"action\":\"help\",\"Action\":\"catalog\"}",
             "{\"action\":123}",
             "{\"action\":\"help\",\"tool\":123}",
             "{\"action\":\"help\",\"name\":true}",
             "{\"action\":\"help\",\"full\":\"yes\"}",
         }) {
        const auto res = nexus::app::toolkit::call_json(bad_json);
        CHECK(!res.ok);
        CHECK(res.text == "invalid toolkit request");
    }
    // Exactly 4096 bytes is accepted; 4097 bytes is rejected.
    std::string exact_4096 = "{\"action\":\"help\",\"tool\":\"reserve\"}";
    exact_4096.resize(4096u, ' ');
    const auto ok_4096 = nexus::app::toolkit::call_json(exact_4096);
    CHECK(ok_4096.ok);
    CHECK(ok_4096.text.find("reserve (nova-reserve)") != std::string::npos);

    // Subcommand / argv validation and output clearing in mcp_main.
    char arg0[] = "nexus-tools";
    char wrong[] = "help";
    char* wrong_argv[] = {arg0, wrong, nullptr};
    std::string out = "stale";
    std::string err = "stale";
    CHECK(nexus::app::toolkit::mcp_main(2, wrong_argv, "", out, err) == 2);
    CHECK(out.empty() && err.empty());
    CHECK(nexus::app::toolkit::mcp_main(2, nullptr, "", out, err) == 2);

    // Remaining fail-closed and unknown-topic paths in call_fields.
    CHECK(!ask("plan", "fleet", "").ok && ask("plan", "fleet", "").text == "unknown fleet operation or play");
    CHECK(!ask("check", "fleet", "prompt").ok &&
          ask("check", "fleet", "prompt").text == "unknown fleet operation or play");
    CHECK(!ask("probe", "fleet", "").ok &&
          starts_with(ask("probe", "fleet", "").text, "unsupported toolkit operation"));
    CHECK(!ask("plan", "sandbox", "").ok &&
          starts_with(ask("plan", "sandbox", "").text, "sandbox plan refused"));
    CHECK(!ask("check", "sandbox", "extra").ok &&
          starts_with(ask("check", "sandbox", "extra").text, "unsupported toolkit operation"));
    CHECK(!ask("plays", "fleet", "extra").ok &&
          starts_with(ask("plays", "fleet", "extra").text, "unsupported toolkit operation"));
    CHECK(!ask("show", "fleet", "").ok &&
          starts_with(ask("show", "fleet", "").text, "unsupported toolkit operation"));
    CHECK(!ask("schema", "config", "extra").ok &&
          starts_with(ask("schema", "config", "extra").text, "unsupported toolkit operation"));
    CHECK(!ask("catalog", "nope", "").ok && ask("catalog", "nope", "").text == "unknown upstream tool or verb");
    CHECK(!ask("catalog", "reserve", "nope").ok &&
          ask("catalog", "reserve", "nope").text == "unknown upstream tool or verb");
}

void test_null_optional_fields() {
    const auto bare = ask("help", "", "");
    CHECK(bare.ok);

    for (const char* req : {
             "{\"action\":\"help\",\"tool\":null}",
             "{\"action\":\"help\",\"tool\":null,\"name\":null,\"full\":null}",
         }) {
        const auto res = nexus::app::toolkit::call_json(req);
        CHECK(res.ok);
        CHECK(res.text == bare.text);
    }

    const auto cat_one = nexus::app::toolkit::call_json(
        "{\"action\":\"catalog\",\"tool\":\"reserve\",\"name\":null,\"full\":null}");
    CHECK(cat_one.ok);
    CHECK(cat_one.text.find("reserve.set") != std::string::npos);

    const auto cat_full = nexus::app::toolkit::call_json(
        "{\"action\":\"catalog\",\"tool\":null,\"name\":null,\"full\":true}");
    CHECK(cat_full.ok);
    CHECK(cat_full.text.size() > 24u * 1024u);

    const auto null_action = nexus::app::toolkit::call_json("{\"action\":null}");
    CHECK(!null_action.ok);
    CHECK(starts_with(null_action.text, "unsupported toolkit operation"));

    for (const char* dup_req : {
             "{\"action\":\"help\",\"tool\":null,\"Tool\":\"reserve\"}",
             "{\"action\":\"help\",\"name\":null,\"Name\":\"set\"}",
             "{\"action\":\"help\",\"full\":null,\"Full\":true}",
             "{\"action\":null,\"Action\":\"help\"}",
         }) {
        const auto res = nexus::app::toolkit::call_json(dup_req);
        CHECK(!res.ok);
        CHECK(res.text == "invalid toolkit request");
    }
}

class FakeHostRunner final : public nexus::app::toolkit::HostRunner {
public:
    std::string exe_path = "/opt/stage/bin/nexus-tools";
    bool exe_ok = true;
    bool temp_ok = true;
    mutable int next_tmp_id = 0;
    mutable std::set<std::string> live_temps;
    mutable std::vector<std::string> created_temps;
    mutable std::vector<nexus::app::toolkit::HostCommand> ran;
    nexus::app::toolkit::HostOutput reply;

    bool executable_path(std::string& out, std::string& error) const override {
        if (!exe_ok) {
            error = "no exe";
            return false;
        }
        out = exe_path;
        return true;
    }

    bool make_temp_dir(std::string_view prefix, std::string& out, std::string& error) const override {
        if (!temp_ok) {
            error = "no tmp";
            return false;
        }
        out = "/tmp/" + std::string(prefix) + std::to_string(++next_tmp_id);
        live_temps.insert(out);
        created_temps.push_back(out);
        return true;
    }

    void remove_dir(const std::string& path) const override { live_temps.erase(path); }

    nexus::app::toolkit::HostOutput run(const nexus::app::toolkit::HostCommand& cmd) const override {
        ran.push_back(cmd);
        return reply;
    }
};

void test_host_runner_fleet_and_sandbox() {
    FakeHostRunner fake;
    fake.reply.exit_code = 0;
    fake.reply.combined_output = "ansible-playbook [core 2.21.6]\n";

    // Fleet check runs python3.13 -IB -m ansible.cli.playbook --version with isolated env and cleans temp dir.
    const auto fcheck = nexus::app::toolkit::call_fields("check", "fleet", "", false, &fake);
    CHECK(fcheck.ok);
    CHECK(fcheck.text.find("2.21.6") != std::string::npos);
    CHECK(fake.ran.size() == 1u);
    CHECK(fake.live_temps.empty());
    CHECK(fake.created_temps.size() == 1u);
    {
        const auto& c = fake.ran.back();
        const std::string& tmp = fake.created_temps.back();
        CHECK(c.program.find("drivers") != std::string::npos && c.program.find("python3.13") != std::string::npos);
        CHECK(c.argv.size() == 5u && c.argv[1] == "-IB" && c.argv[2] == "-m" &&
              c.argv[3] == "ansible.cli.playbook" && c.argv[4] == "--version");
        CHECK(c.cwd == tmp);
        CHECK(c.timeout_seconds == 10);
        CHECK(std::find(c.env.begin(), c.env.end(), "HOME=" + tmp) != c.env.end());
        CHECK(std::find(c.env.begin(), c.env.end(), "TMPDIR=" + tmp) != c.env.end());
        CHECK(std::find(c.env.begin(), c.env.end(), "PATH=/usr/bin:/bin") != c.env.end());
        CHECK(std::find(c.env.begin(), c.env.end(), "LANG=C.UTF-8") != c.env.end());
        CHECK(std::find(c.env.begin(), c.env.end(), "ANSIBLE_NOCOLOR=1") != c.env.end());
    }

    // Fleet plan on a known play passes --list-tasks, -i inventory.ini, and plays/<name>.yml.
    fake.reply.combined_output = "playbook: prompt.yml\n  tasks:\n    1\n";
    const auto fplan = nexus::app::toolkit::call_fields("plan", "fleet", "prompt", false, &fake);
    CHECK(fplan.ok);
    CHECK(fplan.text.find("tasks:") != std::string::npos);
    CHECK(fake.ran.size() == 2u);
    CHECK(fake.live_temps.empty());
    {
        const auto& c = fake.ran.back();
        CHECK(c.argv.size() == 8u && c.argv[4] == "--list-tasks" && c.argv[5] == "-i");
        CHECK(c.argv[6].find("inventory.ini") != std::string::npos);
        CHECK(c.argv[7].find("prompt.yml") != std::string::npos);
    }

    // Invalid fleet play/action fails before creating temp dirs or running anything.
    const std::size_t before = fake.ran.size();
    CHECK(!nexus::app::toolkit::call_fields("plan", "fleet", "not-a-play", false, &fake).ok);
    CHECK(!nexus::app::toolkit::call_fields("check", "fleet", "prompt", false, &fake).ok);
    CHECK(fake.ran.size() == before);

    // Fleet failure & timeout still clean up the temp directory and format like Go.
    fake.reply.exit_code = 2;
    fake.reply.combined_output = " bad inventory \n";
    const auto ffail = nexus::app::toolkit::call_fields("check", "fleet", "", false, &fake);
    CHECK(!ffail.ok);
    CHECK(ffail.text == "fleet controller: exit status 2 bad inventory");
    CHECK(fake.live_temps.empty());

    fake.reply.exit_code = -1;
    fake.reply.timed_out = true;
    fake.reply.combined_output.clear();
    const auto ftimeout = nexus::app::toolkit::call_fields("check", "fleet", "", false, &fake);
    CHECK(!ftimeout.ok);
    CHECK(ftimeout.text == "fleet controller: timed out");
    CHECK(fake.live_temps.empty());

    // Sandbox check, probe, and plan run <exe_dir>/nexus-sandbox <action>.
    fake.reply = nexus::app::toolkit::HostOutput{0, false, "landlock abi 6\n", ""};
    for (const char* act : {"check", "probe", "plan"}) {
        const auto sb = nexus::app::toolkit::call_fields(act, "sandbox", "", false, &fake);
        CHECK(sb.ok);
        CHECK(sb.text == "landlock abi 6\n");
        const auto& c = fake.ran.back();
        CHECK(c.program.find("nexus-sandbox") != std::string::npos);
        CHECK(c.argv.size() == 2u && c.argv[1] == act);
        CHECK(c.env.size() == 1u && c.env[0] == "PATH=/usr/bin:/bin");
        CHECK(c.timeout_seconds == 12);
    }

    fake.reply = nexus::app::toolkit::HostOutput{125, false, "SANDBOX REFUSED: old kernel\n", ""};
    const auto sbfail = nexus::app::toolkit::call_fields("probe", "sandbox", "", false, &fake);
    CHECK(!sbfail.ok);
    CHECK(sbfail.text == "sandbox probe failed: SANDBOX REFUSED: old kernel (exit status 125)");

    // Sandbox with non-empty name is refused without running.
    const std::size_t sb_before = fake.ran.size();
    CHECK(!nexus::app::toolkit::call_fields("check", "sandbox", "extra", false, &fake).ok);
    CHECK(fake.ran.size() == sb_before);

    // mcp_main with runner executes host diagnostics; mcp_main without runner (in-process) stays fail-closed.
    fake.reply = nexus::app::toolkit::HostOutput{0, false, "ok-probe\n", ""};
    char arg0[] = "nexus-tools";
    char arg1[] = "mcp-call";
    char* argv[] = {arg0, arg1, nullptr};
    std::string out;
    std::string err;
    CHECK(nexus::app::toolkit::mcp_main(2, argv, "{\"action\":\"probe\",\"tool\":\"sandbox\"}", out, err, &fake) == 0);
    CHECK(out == "ok-probe\n" && err.empty());
    CHECK(nexus::app::toolkit::mcp_main(2, argv, "{\"action\":\"probe\",\"tool\":\"sandbox\"}", out, err) == 1);
    CHECK(starts_with(err, "sandbox probe refused"));

    // StandaloneHostRunner real OS process & temp-dir smoke test.
    nexus::app::toolkit::StandaloneHostRunner real_runner;
    std::string exe;
    std::string rerr;
    CHECK(real_runner.executable_path(exe, rerr) && !exe.empty());
    std::string tmp;
    CHECK(real_runner.make_temp_dir("nexus-tk-test-", tmp, rerr) && !tmp.empty());
    real_runner.remove_dir(tmp);
#if !defined(_WIN32)
    {
        nexus::app::toolkit::HostCommand ok_cmd;
        ok_cmd.program = "/bin/sh";
        ok_cmd.argv = {"/bin/sh", "-c", "echo out1; echo err2 >&2"};
        ok_cmd.env = {"PATH=/usr/bin:/bin"};
        ok_cmd.timeout_seconds = 5;
        const auto ro = real_runner.run(ok_cmd);
        CHECK(ro.error.empty() && !ro.timed_out && ro.exit_code == 0);
        CHECK(ro.combined_output.find("out1") != std::string::npos);
        CHECK(ro.combined_output.find("err2") != std::string::npos);

        nexus::app::toolkit::HostCommand nz_cmd;
        nz_cmd.program = "/bin/sh";
        nz_cmd.argv = {"/bin/sh", "-c", "exit 7"};
        nz_cmd.env = {"PATH=/usr/bin:/bin"};
        nz_cmd.timeout_seconds = 5;
        const auto nz = real_runner.run(nz_cmd);
        CHECK(nz.error.empty() && !nz.timed_out && nz.exit_code == 7);

        nexus::app::toolkit::HostCommand miss_cmd;
        miss_cmd.program = "/nonexistent/nexus-toolkit-missing-bin";
        miss_cmd.argv = {miss_cmd.program};
        miss_cmd.timeout_seconds = 5;
        const auto ms = real_runner.run(miss_cmd);
        CHECK(!ms.error.empty());

        nexus::app::toolkit::HostCommand slow_cmd;
        slow_cmd.program = "/bin/sh";
        slow_cmd.argv = {"/bin/sh", "-c", "sleep 5"};
        slow_cmd.env = {"PATH=/usr/bin:/bin"};
        slow_cmd.timeout_seconds = 1;
        const auto sl = real_runner.run(slow_cmd);
        CHECK(sl.timed_out);
    }
#endif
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
    test_edge_cases();
    test_null_optional_fields();
    test_host_runner_fleet_and_sandbox();
    if (g_passes + g_fails == 0) {
        std::fprintf(stderr, "app_toolkit_test: no check ran\n");
        return 1;
    }
    std::printf("app_toolkit_test: %d checks, %d failed\n", g_passes + g_fails, g_fails);
    return g_fails == 0 ? 0 : 1;
}
