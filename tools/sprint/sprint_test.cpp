// Deterministic unit tests for standalone C++17 tools/sprint (nexus-sprint).
// Zero real SSH, zero network, zero external tools.
#include "hints.hpp"
#include "json.hpp"
#include "shape.hpp"
#include "sprint.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

using namespace nexus::sprint_tool;
namespace fs = std::filesystem;

int g_checks = 0;
int g_failed = 0;

void check_impl(bool cond, const char* expr, int line) {
    ++g_checks;
    if (!cond) {
        ++g_failed;
        std::cerr << "FAIL line " << line << ": " << expr << "\n";
    }
}

#define CHECK(expr) check_impl(static_cast<bool>(expr), #expr, __LINE__)

struct FakeRunner {
    std::vector<Result> answers;
    std::vector<RunSpec> calls;
    std::size_t idx = 0;

    bool run(const RunSpec& spec, Result& res, std::string& /*err*/) {
        calls.push_back(spec);
        if (idx < answers.size()) {
            res = answers[idx++];
        } else {
            res = Result{};
        }
        return true;
    }

    Runner fn() {
        return [this](const RunSpec& spec, Result& res, std::string& err) {
            return run(spec, res, err);
        };
    }
};

Launcher test_launcher() {
    Launcher l;
    l.prefix = {"/usr/local/bin/nova-secrets", "exec", "--"};
    l.sprint = "/usr/local/bin/nova-sprint";
    l.env = {"NOVA_BUS_REDIS=127.0.0.1:6379", "PATH=/usr/bin:/bin"};
    l.dir = "/srv";
    return l;
}

bool contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

bool has_item(const std::vector<std::string>& v, const std::string& s) {
    return std::find(v.begin(), v.end(), s) != v.end();
}

std::string big_snapshot(int cards) {
    std::ostringstream b;
    b << "UNSEEN 2 messages: nova-sprint next\n{\n"
      << "  \"Seq\": 912,\n"
      << "  \"Epoch\": 3,\n"
      << "  \"Policy\": 2,\n"
      << "  \"Stopped\": false,\n"
      << "  \"StopReason\": \"\",\n"
      << "  \"Identity\": {\"name\": \"sprint-bot\", \"email\": \"bot@example.invalid\"},\n"
      << "  \"Streams\": {\"nexus\": {\"name\": \"nexus\", \"pos\": 1}, \"schema\": {\"name\": \"schema\", \"pos\": 0, \"held\": true}},\n"
      << "  \"Rows\": {\"stella\": {\"name\": \"stella\", \"state\": \"up\", \"role\": \"worker\"}, \"emma\": {\"name\": \"emma\", \"state\": \"up\", \"role\": \"coordinator\"}},\n"
      << "  \"Judgements\": {\"j1\": {\"id\": \"j1\", \"state\": \"open\"}, \"j2\": {\"id\": \"j2\", \"state\": \"answered\"}},\n"
      << "  \"Cards\": {\n";
    const char* states[3] = {"ready", "working", "landed"};
    const std::string brief(2000, 'x');
    for (int i = 0; i < cards; ++i) {
        b << "    \"c" << i << "\": {\"id\": \"c" << i << "\", \"stream\": \"nexus\", \"state\": \""
          << states[i % 3] << "\", \"brief\": \"" << brief << "\"},\n"
          << "    \"c" << i << ".r\": {\"id\": \"c" << i << ".r\", \"of\": \"c" << i
          << "\", \"stream\": \"nexus\", \"state\": \"done\"}"
          << ((i + 1 < cards) ? ",\n" : "\n");
    }
    b << "  }\n}\nnext: nova-sprint next --as stella\n";
    return b.str();
}

std::string big_queue(int n) {
    std::ostringstream b;
    for (int i = 0; i < n; ++i) {
        const char* stream = (i % 2 == 0) ? "nexus" : "schema";
        const char* state = ((i % 3) / 2 == 0) ? "ready" : "waiting";
        b << "c" << i << " stream=" << stream << " state=" << state
          << " priority=normal tier=pro needs=- holders=-\n";
    }
    b << "next: nova-sprint show <card>\n";
    return b.str();
}

Result shown_row_out(const std::string& name, const std::string& role, const std::string& session) {
    Result r;
    r.output = std::string("UNSEEN 2 judgements open, oldest 3h: ") + kUnseenUpstreamFix +
               "\n{\n  \"name\": \"" + name + "\",\n  \"state\": \"idle\",\n  \"session\": \"" +
               session + "\",\n  \"role\": \"" + role + "\",\n  \"held\": false\n}\nnext: nova-sprint next --as " +
               name + "\n";
    return r;
}

void test_request_validation() {
    std::string err;
    Request r;
    r.verb = "take";
    CHECK(r.check(err));
    r.verb = "stream add";
    CHECK(r.check(err));
    r.verb = "work add";
    CHECK(r.check(err));

    // Service verbs refused
    for (const char* sv : {"run", "worker", "dash", "run fast"}) {
        Request bad;
        bad.verb = sv;
        CHECK(!bad.check(err));
        CHECK(contains(err, "server's own service"));
    }
    // Invalid verb shapes
    for (const char* bv : {"", "Take", "a b c d", "foo_bar", "-flag", "take;rm"}) {
        Request bad;
        bad.verb = bv;
        CHECK(!bad.check(err));
    }
    // Refused flags: --as, -AS=, --, --internal*, NUL
    for (const char* flag : {"--as", "-as", "--AS=bob", "-aS=bob", "--", "--internal", "-internal-foo"}) {
        Request bad;
        bad.verb = "take";
        bad.args = {flag};
        CHECK(!bad.check(err));
    }
    {
        Request bad;
        bad.verb = "take";
        std::string nul = "abc";
        nul.push_back('\0');
        nul.push_back('d');
        bad.args = {nul};
        CHECK(!bad.check(err));
        CHECK(contains(err, "NUL"));
    }
    // Stdin only for wake
    {
        Request bad;
        bad.verb = "take";
        bad.stdin_data = "msg";
        CHECK(!bad.check(err));
        Request ok;
        ok.verb = "wake";
        ok.stdin_data = "msg";
        CHECK(ok.check(err));
    }
}

void test_parse_context() {
    Caller c;
    std::string svc, err;
    CHECK(parse_context({"stella", "/srv/services.json"}, c, svc, err));
    CHECK(!c.admin && c.name == "stella" && svc == "/srv/services.json" && c.project.empty());

    CHECK(parse_context({"--admin", "rowan", "/srv/services.json", "/w/rowan"}, c, svc, err));
    CHECK(c.admin && c.name == "rowan" && svc == "/srv/services.json" && c.project == "/w/rowan");

    CHECK(!parse_context({"stella", "relative.json"}, c, svc, err));
    CHECK(!parse_context({"stella", "/srv/services.json", "rel-dir"}, c, svc, err));
    CHECK(!parse_context({"stella"}, c, svc, err));
    CHECK(!parse_context({"stella", "/a", "/b", "/c"}, c, svc, err));
}

void test_sprint_launcher() {
    Launcher l;
    std::string err;
    const std::string good = R"({
      "services": [
        {"name": "disabled-sprint", "enabled": false, "argv": ["/bin/nova-sprint", "run"]},
        {"name": "other", "enabled": true, "argv": ["/bin/other", "run"]},
        {"name": "sprint", "enabled": true,
         "argv": ["/usr/local/bin/nova-secrets", "exec", "--", "/usr/local/bin/nova-sprint", "run", "--addr", "127.0.0.1"],
         "env": {"NOVA_SPRINT_AS": "should-drop", "NOVA_BUS_REDIS": "127.0.0.1:6379", "A": "1"},
         "cwd": "/srv/sprint"}
      ]
    })";
    CHECK(sprint_launcher(good, l, err));
    CHECK(l.sprint == "/usr/local/bin/nova-sprint");
    CHECK(l.prefix.size() == 3 && l.prefix[0] == "/usr/local/bin/nova-secrets" && l.prefix[2] == "--");
    CHECK(l.dir == "/srv/sprint");
    CHECK(l.env.size() == 2 && l.env[0] == "A=1" && l.env[1] == "NOVA_BUS_REDIS=127.0.0.1:6379");

    // Relative path refused
    const std::string rel = R"({"services": [{"name": "s", "argv": ["nova-sprint", "run"]}]})";
    CHECK(!sprint_launcher(rel, l, err));
    CHECK(contains(err, "relative path"));

    // No enabled service refused
    const std::string none = R"({"services": [{"name": "s", "enabled": false, "argv": ["/bin/nova-sprint", "run"]}]})";
    CHECK(!sprint_launcher(none, l, err));
    CHECK(contains(err, "no enabled service"));
}

void test_confine() {
    const fs::path base = fs::temp_directory_path() / ("nexus-sprint-test-" + std::to_string(::getpid()));
    const fs::path own_dir = base / "ai";
    const fs::path outside_dir = base / "outside";
    fs::remove_all(base);
    fs::create_directories(own_dir / "sub");
    fs::create_directories(outside_dir);
    {
        std::ofstream(own_dir / "brief.md") << "hi";
        std::ofstream(outside_dir / "secret.md") << "no";
    }
    fs::create_symlink(outside_dir / "secret.md", own_dir / "escape.md");

    Caller c;
    c.name = "stella";
    c.project = own_dir.string();

    std::vector<std::string> out;
    std::string err;

    // Relative --brief-file resolves inside own dir
    CHECK(confine(c, "card add", {"--brief-file", "brief.md", "new.md"}, out, err));
    CHECK(out.size() == 3 && contains(out[1], "brief.md") && contains(out[2], "new.md"));

    // Escape via .. refused
    CHECK(!confine(c, "card add", {"--brief-file", "../outside/secret.md"}, out, err));
    CHECK(contains(err, "outside your directory"));

    // Symlink escape refused
    CHECK(!confine(c, "card add", {"--brief-file", "escape.md"}, out, err));
    CHECK(contains(err, "outside your directory"));

    // Tilde refused
    CHECK(!confine(c, "card add", {"--brief-file=~/x"}, out, err));
    CHECK(contains(err, "without ~"));

    // Remote --repo allowed, local --repo outside refused, local --repo inside allowed
    CHECK(confine(c, "stream add", {"--repo", "robotgamedevelopers/nexus"}, out, err));
    CHECK(out[1] == "robotgamedevelopers/nexus");
    CHECK(!confine(c, "stream add", {"--repo", outside_dir.string()}, out, err));
    CHECK(confine(c, "stream add", {"--repo=sub"}, out, err));
    CHECK(contains(out[0], "--repo="));

    // file:// URL outside refused, inside allowed and stays file://
    CHECK(!confine(c, "stream add", {"--repo", "file://" + (outside_dir / "secret.md").string()}, out, err));
    CHECK(confine(c, "stream add", {"--repo", "file://" + (own_dir / "brief.md").string()}, out, err));
    CHECK(out[1].rfind("file://", 0) == 0);

    // Text flags (--reason) may start with / without being treated as paths
    CHECK(confine(c, "hold", {"kim", "--reason", "/not/a/path"}, out, err));
    CHECK(out[2] == "/not/a/path");

    // policy check with version string passes; with path outside fails
    CHECK(confine(c, "policy check", {"v2"}, out, err));
    CHECK(out[0] == "v2");
    CHECK(!confine(c, "policy check", {"/etc/passwd"}, out, err));

    // Admin bypasses confinement
    Caller admin = c;
    admin.admin = true;
    CHECK(confine(admin, "card add", {"--brief-file", "/etc/passwd"}, out, err));
    CHECK(out[1] == "/etc/passwd");

    // Work board bypasses confinement
    CHECK(confine(c, "work add", {"/some/label"}, out, err));
    CHECK(out[0] == "/some/label");

    fs::remove_all(base);
}

void test_unseen_and_hints() {
    const std::string in = std::string("UNSEEN 84 judgements open, oldest 3h2m1s: ") + kUnseenUpstreamFix +
                           "\n{\n  \"id\": \"c1\"\n}\nnext: nova-sprint next --as rowan\n";
    const std::string out = in_nexus(in);
    CHECK(!contains(out, "harness's wake tool"));
    CHECK(contains(out, "UNSEEN 84 judgements open, oldest 3h2m1s: "));
    CHECK(contains(out, "nexus_sprint next"));
    CHECK(contains(out, "nexus_sprint judge"));
    CHECK(contains(out, "NEEDS YOU"));
    CHECK(contains(out, "next: nexus_sprint {\"action\":\"next\"}\n"));

    // Untouched cases
    CHECK(in_nexus("HELD kim\n") == "HELD kim\n");
    const std::string mention = std::string("note: ") + kUnseenUpstreamFix + "\n";
    CHECK(in_nexus(mention) == mention);
    CHECK(in_nexus("") == "");

    // Hint families & shell metacharacter refusal
    std::string call;
    CHECK(hint_call("sprint", "show <card> --as emma", call));
    CHECK(call == "nexus_sprint {\"action\":\"show\",\"args\":[\"<card>\"]}");
    CHECK(hint_call("fleet", "rented", call));
    CHECK(call == "nexus_fleet {\"action\":\"rented\"}");
    CHECK(hint_call("sandbox", "probe", call));
    CHECK(call == "nexus_sandbox {\"action\":\"probe\"}");
    CHECK(!hint_call("sandbox", "probe extra", call));
    CHECK(hint_call("config", "list --pg=foo", call));
    CHECK(call == "nexus_registry {\"args\":[\"list\"]}");
    CHECK(!hint_call("sprint", "next | head", call));
}

void test_show_and_queue_shaping() {
    const std::string snap = big_snapshot(500);
    const std::string queue = big_queue(3000);
    CHECK(snap.size() > (1u << 20));
    CHECK(queue.size() > (200u << 10));

    // show summary
    {
        FakeRunner f;
        f.answers = {{snap, 0}};
        Result r;
        std::string err;
        CHECK(call_sprint({"stella", "", false}, R"({"action":"show"})", test_launcher(), f.fn(), r, err));
        CHECK(r.code == 0 && r.output.size() <= kSummaryCap);
        CHECK(contains(r.output, "UNSEEN 2 messages"));
        CHECK(contains(r.output, "sprint epoch=3 seq=912"));
        CHECK(contains(r.output, "identity: sprint-bot <bot@example.invalid>"));
        CHECK(contains(r.output, "streams (2): schema(held) nexus"));
        CHECK(contains(r.output, "rows (2): emma:coordinator/up stella:worker/up"));
        CHECK(contains(r.output, "cards (1000): producers ready=167 working=167 landed=166; consumers done=500"));
        CHECK(contains(r.output, "judgements (2): answered=1 open=1"));
        CHECK(contains(r.output, "full: true"));
        CHECK(contains(r.output, "next: nexus_sprint {\"action\":\"next\"}"));
    }
    // show full: true returns whole
    {
        FakeRunner f;
        f.answers = {{snap, 0}};
        Result r;
        std::string err;
        CHECK(call_sprint({"stella", "", false}, R"({"action":"show","full":true})", test_launcher(), f.fn(), r, err));
        CHECK(r.code == 0 && r.output == nexus_hints(snap));
    }
    // queue summary
    {
        FakeRunner f;
        f.answers = {{queue, 0}};
        Result r;
        std::string err;
        CHECK(call_sprint({"stella", "", false}, R"({"action":"queue"})", test_launcher(), f.fn(), r, err));
        CHECK(r.code == 0 && r.output.size() <= kSummaryCap);
        CHECK(contains(r.output, "queue: 3000 producers"));
        CHECK(contains(r.output, "by state: ready=2000 waiting=1000"));
        CHECK(contains(r.output, "by stream: nexus=1500 schema=1500"));
        CHECK(contains(r.output, "first 40 in deal order:"));
        CHECK(contains(r.output, "c39 stream=schema"));
        CHECK(!contains(r.output, "c40 stream="));
        CHECK(contains(r.output, "next: nexus_sprint {\"action\":\"show\",\"args\":[\"<card>\"]}"));
    }
    // queue at 40 vs 41 producers
    {
        FakeRunner f;
        const std::string q40 = big_queue(40);
        f.answers = {{q40, 0}};
        Result r;
        std::string err;
        CHECK(call_sprint({"stella", "", false}, R"({"action":"queue"})", test_launcher(), f.fn(), r, err));
        CHECK(r.output == nexus_hints(q40));
    }
    {
        FakeRunner f;
        f.answers = {{big_queue(41), 0}};
        Result r;
        std::string err;
        CHECK(call_sprint({"stella", "", false}, R"({"action":"queue"})", test_launcher(), f.fn(), r, err));
        CHECK(contains(r.output, "queue: 41 producers") && !contains(r.output, "c40 stream="));
    }
    // Single huge record capped; non-show/queue verbs never shaped
    {
        std::string huge = "{\n";
        for (int i = 0; i < 5000; ++i) huge += "  \"x\": 1,\n";
        huge += "}\n";
        FakeRunner f;
        f.answers = {{huge, 0}};
        Result r;
        std::string err;
        CHECK(call_sprint({"stella", "", false}, R"({"action":"show","args":["c1"]})", test_launcher(), f.fn(), r, err));
        CHECK(r.output.size() <= kSummaryCap + 200 && contains(r.output, "full: true returns all of it"));

        FakeRunner f2;
        f2.answers = {{huge, 0}};
        CHECK(call_sprint({"stella", "", false}, R"({"action":"check"})", test_launcher(), f2.fn(), r, err));
        CHECK(r.output == huge);
    }
}

void test_identity_and_hook_refusals() {
    const Result refused{"SPRINT REFUSED identity: hook in first: nova-sprint hook --as stella --role worker\n", 1};
    const Result help{"nova-sprint identity [--name <n> --email <e> --reason <why>]\nwho: coordinator\n", 0};

    // Cold identity read from show (worker)
    {
        FakeRunner f;
        f.answers = {refused, {big_snapshot(3), 0}};
        Result r;
        std::string err;
        CHECK(call_sprint({"stella", "", false}, R"({"action":"identity"})", test_launcher(), f.fn(), r, err));
        CHECK(r.code == 0 && r.output.rfind("IDENTITY sprint-bot <bot@example.invalid>\n", 0) == 0);
        CHECK(f.calls.size() == 2 && !has_item(f.calls[1].argv, "hook") && has_item(f.calls[1].argv, "show"));
    }
    // Setting identity as worker refused as coordinator's verb without hook prompt
    {
        FakeRunner f;
        f.answers = {refused, help};
        Result r;
        std::string err;
        CHECK(call_sprint({"stella", "", false},
                          R"({"action":"identity","args":["--name","x","--email","x@y.z","--reason","r"]})",
                          test_launcher(), f.fn(), r, err));
        CHECK(r.code == 1 && contains(r.output, "coordinator's verb") && !contains(r.output, "hook in first"));
    }
    // Worker acting verb refused with hookFix (never auto-hooked)
    {
        FakeRunner f;
        f.answers = {{"SPRINT REFUSED take: hook in first: nova-sprint hook --as stella --role worker\n", 1},
                     {"who: worker or coordinator\n", 0}};
        Result r;
        std::string err;
        CHECK(call_sprint({"stella", "", false}, R"({"action":"take"})", test_launcher(), f.fn(), r, err));
        CHECK(r.code == 1 && contains(r.output, "nexus did not hook you in") &&
              contains(r.output, "nexus_sprint {\"action\":\"hook\",\"args\":[\"--role\",\"worker\"]}"));
    }
    // Unknown JSON field refused
    {
        FakeRunner f;
        Result r;
        std::string err;
        CHECK(!call_sprint({"stella", "", false}, R"({"action":"show","bogus":1})", test_launcher(), f.fn(), r, err));
        CHECK(contains(err, "unknown field"));
    }
}

void test_rehook() {
    // Keeps coordinator hook
    {
        FakeRunner f;
        f.answers = {shown_row_out("emma", "coordinator", "bus-old"), {"HOOKED emma role=coordinator\n", 0}};
        Result r;
        std::string err;
        CHECK(rehook_sprint("emma", test_launcher(), f.fn(), r, err));
        CHECK(r.code == 0 && r.output.rfind("REHOOKED emma role=coordinator", 0) == 0);
        CHECK(f.calls.size() == 2);
        CHECK(has_item(f.calls[0].env, "NOVA_SPRINT_AS=emma") &&
              has_item(f.calls[0].env, "NOVA_SPRINT_BUS_OWNER=nexus-server"));
    }
    // Leaves unhooked / never hooked alone
    for (const auto& row : {shown_row_out("rowan", "coordinator", ""),
                            shown_row_out("rowan", "", ""),
                            shown_row_out("rowan", "", "bus-old")}) {
        FakeRunner f;
        f.answers = {row};
        Result r;
        std::string err;
        CHECK(rehook_sprint("rowan", test_launcher(), f.fn(), r, err));
        CHECK(r.code == 0 && r.output.rfind("REHOOK NONE rowan", 0) == 0 && f.calls.size() == 1);
    }
    // Refused hook reported with exit status
    {
        FakeRunner f;
        f.answers = {shown_row_out("emma", "coordinator", "bus-old"),
                     {"SPRINT REFUSED hook: the sprint has a coordinator, rowan\n", 1}};
        Result r;
        std::string err;
        CHECK(rehook_sprint("emma", test_launcher(), f.fn(), r, err));
        CHECK(r.code == 1 && contains(r.output, "REHOOK REFUSED emma role=coordinator"));
    }
    // Bad AI name rejected
    {
        FakeRunner f;
        Result r;
        std::string err;
        CHECK(!rehook_sprint("--as=x", test_launcher(), f.fn(), r, err));
        CHECK(f.calls.empty());
    }
}

void test_read_services_and_exec() {
    const fs::path base = fs::temp_directory_path() / ("nexus-sprint-svc-" + std::to_string(::getpid()));
    fs::remove_all(base);
    fs::create_directories(base);

    const fs::path good = base / "services.json";
    {
        std::ofstream(good) << R"({"services":[]})";
    }
    ::chmod(good.c_str(), 0600);
    std::string data, err;
    CHECK(read_services(good.string(), data, err));
    CHECK(data == R"({"services":[]})");

    // Symlink refused (O_NOFOLLOW)
    const fs::path link = base / "link.json";
    fs::create_symlink(good, link);
    CHECK(!read_services(link.string(), data, err));

    // Group-writable refused
    ::chmod(good.c_str(), 0620);
    CHECK(!read_services(good.string(), data, err));
    ::chmod(good.c_str(), 0600);

    // Real exec_run with a tiny fake /bin/sh script
    const fs::path fake_bin = base / "fake-sprint.sh";
    {
        std::ofstream(fake_bin) << "#!/bin/sh\n"
                                << "echo 'SECRETS EXEC STARTING as=studio keys=1 cmd=nova-sprint' >&2\n"
                                << "echo \"hello $1 $2\"\n";
    }
    ::chmod(fake_bin.c_str(), 0700);
    RunSpec spec;
    spec.argv = {fake_bin.string(), "arg1", "arg2"};
    spec.env = {"PATH=/usr/bin:/bin"};
    spec.dir = base.string();
    Result res;
    std::string logged;
    CHECK(exec_run(spec, res, err, [&](const std::string& l) { logged += l; }));
    CHECK(res.code == 0 && res.output == "hello arg1 arg2\n");
    CHECK(logged == "SECRETS EXEC STARTING as=studio keys=1 cmd=nova-sprint\n");

    // Nonexistent binary fails cleanly
    spec.argv = {(base / "does-not-exist").string()};
    CHECK(!exec_run(spec, res, err));
    CHECK(contains(err, "could not be run"));

    fs::remove_all(base);
}

void test_cap_output_utf8() {
    std::string rest, line;
    without_started("SECRETS EXEC STARTING x\nBODY\n", rest, line);
    CHECK(line == "SECRETS EXEC STARTING x\n" && rest == "BODY\n");
    without_started("PLAIN\n", rest, line);
    CHECK(line.empty() && rest == "PLAIN\n");
    CHECK(cap_output("short") == "short");
}

}  // namespace

int main() {
    test_request_validation();
    test_parse_context();
    test_sprint_launcher();
    test_confine();
    test_unseen_and_hints();
    test_show_and_queue_shaping();
    test_identity_and_hook_refusals();
    test_rehook();
    test_read_services_and_exec();
    test_cap_output_utf8();

    std::cout << "nexus_sprint_test: " << g_checks << " checks, " << g_failed << " failed\n";
    return g_failed == 0 ? 0 : 1;
}
