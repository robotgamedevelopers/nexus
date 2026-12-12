// Deterministic unit tests for standalone C++17 tools/sprint (nexus-sprint).
// Zero real SSH, zero network, zero external tools.
#include "hints.hpp"
#include "json.hpp"
#include "shape.hpp"
#include "sprint.hpp"

#include <algorithm>
#include <chrono>
#include <signal.h>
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

    // policy check with version string ("4", "default") passes; bare filename ("v2") is confined inside project
    CHECK(confine(c, "policy check", {"4"}, out, err));
    CHECK(out[0] == "4");
    CHECK(confine(c, "policy check", {"default"}, out, err));
    CHECK(out[0] == "default");
    CHECK(confine(c, "policy check", {"v2"}, out, err));
    CHECK(out[0] != "v2" && out[0].size() > 3 && out[0].compare(out[0].size() - 3, 3, "/v2") == 0);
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


bool is_valid_utf8(const std::string& s) {
    std::size_t i = 0;
    while (i < s.size()) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80u) {
            ++i;
        } else if ((c & 0xE0u) == 0xC0u) {
            if (i + 1 >= s.size() || (static_cast<unsigned char>(s[i + 1]) & 0xC0u) != 0x80u) return false;
            i += 2;
        } else if ((c & 0xF0u) == 0xE0u) {
            if (i + 2 >= s.size() ||
                (static_cast<unsigned char>(s[i + 1]) & 0xC0u) != 0x80u ||
                (static_cast<unsigned char>(s[i + 2]) & 0xC0u) != 0x80u) return false;
            i += 3;
        } else if ((c & 0xF8u) == 0xF0u) {
            if (i + 3 >= s.size() ||
                (static_cast<unsigned char>(s[i + 1]) & 0xC0u) != 0x80u ||
                (static_cast<unsigned char>(s[i + 2]) & 0xC0u) != 0x80u ||
                (static_cast<unsigned char>(s[i + 3]) & 0xC0u) != 0x80u) return false;
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

struct HostSeamGuard {
    HostSeamGuard(std::string host, std::string home) {
        set_host_seams_for_test(
            [h = std::move(host)](std::string& out) { out = h; return true; },
            [hm = std::move(home)](std::string& out) { out = hm; return true; });
    }
    ~HostSeamGuard() { reset_host_seams_for_test(); }
};

void test_up_without_db_credentials() {
    // 1. TestUpRunsWithoutDatabaseCredentials
    {
        const std::string text = R"({"services": [{"name": "sprint-run", "enabled": true,
  "argv": ["/h/.local/bin/nova-secrets", "exec", "--store", "/h/s", "--as", "studio", "--key", "/h/k", "--pins=/h/p", "--sops", "/b/sops",
           "--only", "GH_GATE_TOKEN,NOVA_BUS_PASSWORD,NOVA_SPRINT_PG_PASSWORD", "--", "/h/.local/bin/nova-sprint", "run"],
  "env": {"HOME": "/h", "NOVA_BUS_USER": "bus", "NOVA_PG_ADMIN_PASSWORD": "admin", "NOVA_SPRINT_PG_PASSWORD": "sprint", "NOVA_SECRETS_KEY": "/env/k"},
  "cwd": "/h"}]})";
        Launcher l;
        std::string err;
        CHECK(sprint_launcher(text, l, err));

        FakeRunner f;
        f.answers = {{"ok\n", 0, 3}, {"ok\n", 0, 3}};
        Result r;
        CHECK(call_sprint(Caller{"rowan", "", false}, R"({"action":"up","args":[]})", l, f.fn(), r, err));
        CHECK(call_sprint(Caller{"rowan", "", false}, R"({"action":"show","args":[]})", l, f.fn(), r, err));
        CHECK(f.calls.size() == 2);

        const auto& up = f.calls[0];
        const auto& show = f.calls[1];
        const std::vector<std::string> want_up = {
            "/h/.local/bin/nova-secrets", "exec", "--store", "/h/s", "--as", "studio", "--key", "/h/k",
            "--pins=/h/p", "--sops", "/b/sops", "--only", "GH_GATE_TOKEN,NOVA_BUS_PASSWORD", "--",
            "/h/.local/bin/nova-sprint", "up", "--as", "rowan"};
        CHECK(up.argv == want_up);
        for (const auto& kv : up.env) {
            CHECK(kv.rfind("NOVA_PG_ADMIN_PASSWORD=", 0) != 0);
            CHECK(kv.rfind("NOVA_SPRINT_PG_PASSWORD=", 0) != 0);
        }
        for (const auto& kv : std::vector<std::string>{
                 "NOVA_SECRETS_STORE=/h/s", "NOVA_SECRETS_KEY=/env/k", "NOVA_SECRETS_SEAT=studio",
                 "NOVA_SECRETS_PINS=/h/p", "HOME=/h", "NOVA_BUS_USER=bus",
                 "NOVA_SPRINT_AS=rowan", "NOVA_SPRINT_BUS_OWNER=nexus-server"}) {
            CHECK(has_item(up.env, kv));
        }
        auto want_show_argv = l.prefix;
        want_show_argv.push_back(l.sprint);
        want_show_argv.push_back("show");
        want_show_argv.push_back("--as");
        want_show_argv.push_back("rowan");
        CHECK(show.argv == want_show_argv);
        CHECK(show.env == acting_env(l, "rowan"));
        CHECK(has_item(show.env, "NOVA_SPRINT_PG_PASSWORD=sprint"));
        CHECK(has_item(show.env, "NOVA_PG_ADMIN_PASSWORD=admin"));
    }

    // 2. TestUpWithTheLiveSprintRunPrefix (no --pins -> default $HOME/.config/nova-secrets/pins)
    {
        HostSeamGuard guard("elsewhere.local", "/nothome");
        const std::string text = R"({"services": [{"name": "sprint-run", "enabled": true,
  "argv": ["/Users/glenn/.local/bin/nova-secrets", "exec", "--store", "/Users/glenn/.local/share/nova/secrets", "--as", "studio",
           "--key", "/Users/glenn/.config/nova-secrets/studio.key", "--sops", "/opt/homebrew/bin/sops",
           "--only", "GH_GATE_TOKEN,NOVA_BUS_PASSWORD,NOVA_SPRINT_PG_PASSWORD", "--", "/Users/glenn/.local/bin/nova-sprint", "run", "--listen", "100.76.29.55:8080"],
  "env": {"GIT_CONFIG_NOSYSTEM": "1", "GIT_TERMINAL_PROMPT": "0", "HOME": "/Users/glenn", "NOVA_BUS_REDIS": "r:6379", "NOVA_BUS_USER": "bus",
          "NOVA_PG_DSN": "postgres://sprint@db/sprint", "NOVA_PG_PASSWORD_ENV": "NOVA_SPRINT_PG_PASSWORD", "PATH": "/Users/glenn/.local/bin:/opt/homebrew/bin:/usr/bin:/bin"},
  "cwd": "/Users/glenn"}]})";
        Launcher l;
        std::string err;
        CHECK(sprint_launcher(text, l, err));
        FakeRunner f;
        Result r;
        CHECK(call_sprint(Caller{"emma", "", false}, R"({"action":"up"})", l, f.fn(), r, err));
        CHECK(f.calls.size() == 1);
        const std::vector<std::string> want = {
            "/Users/glenn/.local/bin/nova-secrets", "exec", "--store", "/Users/glenn/.local/share/nova/secrets",
            "--as", "studio", "--key", "/Users/glenn/.config/nova-secrets/studio.key",
            "--sops", "/opt/homebrew/bin/sops", "--only", "GH_GATE_TOKEN,NOVA_BUS_PASSWORD", "--",
            "/Users/glenn/.local/bin/nova-sprint", "up", "--as", "emma"};
        CHECK(f.calls[0].argv == want);
        for (const auto& kv : std::vector<std::string>{
                 "NOVA_SECRETS_STORE=/Users/glenn/.local/share/nova/secrets",
                 "NOVA_SECRETS_SEAT=studio",
                 "NOVA_SECRETS_KEY=/Users/glenn/.config/nova-secrets/studio.key",
                 "NOVA_SECRETS_PINS=/Users/glenn/.config/nova-secrets/pins"}) {
            CHECK(has_item(f.calls[0].env, kv));
        }
        for (const auto& kv : f.calls[0].env) {
            CHECK(kv.rfind("NOVA_PG_ADMIN_PASSWORD=", 0) != 0);
            CHECK(kv.rfind("NOVA_SPRINT_PG_PASSWORD=", 0) != 0);
        }
    }

    // 3. TestUpWithOnlyDatabaseCredentialsDropsThePrefix
    {
        HostSeamGuard guard("mini-m5.tail.ts.net", "/nothome");
        Launcher l;
        l.prefix = {"/b/nova-secrets", "exec", "--store=/s", "--only", "NOVA_SPRINT_PG_PASSWORD", "--"};
        l.sprint = "/b/nova-sprint";
        l.env = {"HOME=/h"};

        std::vector<std::string> argv_out, env_out;
        std::string err;
        CHECK(l.without_db_credentials(l.argv("emma", "up", {"--dash", "tailnet"}), acting_env(l, "emma"),
                                       argv_out, env_out, err));
        const std::vector<std::string> want_argv = {"/b/nova-sprint", "up", "--dash", "tailnet", "--as", "emma"};
        CHECK(argv_out == want_argv);
        const std::vector<std::string> want_env = {
            "HOME=/h", "NOVA_SPRINT_AS=emma", "NOVA_SPRINT_BUS_OWNER=nexus-server",
            "NOVA_SECRETS_STORE=/s", "NOVA_SECRETS_KEY=/h/.config/nova-secrets/mini-m5.key",
            "NOVA_SECRETS_PINS=/h/.config/nova-secrets/pins", "NOVA_SECRETS_SEAT=mini-m5"};
        CHECK(env_out == want_env);

        // No HOME in service -> login home stands in
        l.env.clear();
        CHECK(l.without_db_credentials(l.argv("emma", "up", {}), acting_env(l, "emma"),
                                       argv_out, env_out, err));
        CHECK(has_item(env_out, "NOVA_SECRETS_PINS=/nothome/.config/nova-secrets/pins"));
    }

    // 4. TestUpRefusesTwoOnly and --only= joined form
    {
        HostSeamGuard guard("h", "/h");
        Launcher l;
        l.prefix = {"/b/nova-secrets", "exec", "--only", "A", "--only=NOVA_SPRINT_PG_PASSWORD", "--"};
        l.sprint = "/b/nova-sprint";
        l.env = {"HOME=/h"};
        FakeRunner f;
        Result r;
        std::string err;
        CHECK(!call_sprint(Caller{"emma", "", false}, R"({"action":"up"})", l, f.fn(), r, err));
        CHECK(contains(err, "more than one --only"));
        CHECK(f.calls.empty());

        // Single --only= joined form drops the DB credential
        l.prefix = {"/b/nova-secrets", "exec", "--only=A,NOVA_SPRINT_PG_PASSWORD", "--"};
        std::vector<std::string> argv_out, env_out;
        CHECK(l.without_db_credentials(l.argv("emma", "up", {}), {}, argv_out, env_out, err));
        const std::vector<std::string> want_argv = {
            "/b/nova-secrets", "exec", "--only=A", "--", "/b/nova-sprint", "up", "--as", "emma"};
        CHECK(argv_out == want_argv);
    }
}

void test_confine_hardening() {
    const fs::path base = fs::temp_directory_path() / ("nexus-sprint-sec-" + std::to_string(::getpid()));
    fs::remove_all(base);
    const fs::path proj = base / "proj";
    const fs::path outside = base / "outside";
    fs::create_directories(proj / "briefs");
    fs::create_directories(outside);
    fs::create_symlink(outside, proj / "link");

    char real_buf[4096];
    const std::string real_proj = (::realpath(proj.c_str(), real_buf) != nullptr) ? real_buf : proj.string();
    Caller emma{"emma", proj.string(), false};
    Launcher l = test_launcher();

    // Allowed cases from d988ac86
    struct GoodCase {
        std::string body;
        std::vector<std::string> want_tail;
    };
    const std::vector<GoodCase> good = {
        {R"({"action":"policy check","args":["4"]})", {"policy", "check", "4", "--as", "emma"}},
        {R"({"action":"policy check","args":["default"]})", {"policy", "check", "default", "--as", "emma"}},
        {R"({"action":"policy check","args":["--epoch","2","4"]})", {"policy", "check", "--epoch", "2", "4", "--as", "emma"}},
        {R"({"action":"policy check","args":["p.star"]})", {"policy", "check", real_proj + "/p.star", "--as", "emma"}},
        {R"({"action":"policy check","args":["ais.json"]})", {"policy", "check", real_proj + "/ais.json", "--as", "emma"}},
        {R"({"action":"policy check","args":["v4"]})", {"policy", "check", real_proj + "/v4", "--as", "emma"}},
        {R"({"action":"policy check","args":["--epoch","1","p.star"]})", {"policy", "check", "--epoch", "1", real_proj + "/p.star", "--as", "emma"}},
        {R"({"action":"policy set","args":["-epoch","1","p.star","-reason","/etc is not a path"]})",
         {"policy", "set", "-epoch", "1", real_proj + "/p.star", "-reason", "/etc is not a path", "--as", "emma"}},
        {R"({"action":"restore","args":["--epoch","1","new.dump"]})", {"restore", "--epoch", "1", real_proj + "/new.dump", "--as", "emma"}},
        {R"({"action":"bundle add","args":["--file=briefs/c1.md"]})", {"bundle", "add", "--file=" + real_proj + "/briefs/c1.md", "--as", "emma"}},
    };
    for (const auto& gc : good) {
        FakeRunner f;
        Result r;
        std::string err;
        CHECK(call_sprint(emma, gc.body, l, f.fn(), r, err));
        CHECK(f.calls.size() == 1);
        if (!f.calls.empty()) {
            const auto& argv = f.calls[0].argv;
            CHECK(argv.size() >= gc.want_tail.size());
            if (argv.size() >= gc.want_tail.size()) {
                std::vector<std::string> tail(argv.end() - static_cast<std::ptrdiff_t>(gc.want_tail.size()), argv.end());
                CHECK(tail == gc.want_tail);
            }
        }
    }

    // Refused cases: single-dash, multi-dash, --file, -brief-file, -repo, pre-positional flags
    const std::vector<std::string> bad = {
        R"({"action":"backup","args":["-out=/etc/passwd"]})",
        R"({"action":"backup","args":["---out=/etc/passwd"]})",
        R"({"action":"backup","args":["-out","/etc/passwd"]})",
        R"({"action":"backup","args":["-out=/tmp/x"]})",
        R"({"action":"bundle add","args":["--file=/etc/shadow"]})",
        R"({"action":"bundle add","args":["--file","/etc/hosts"]})",
        R"({"action":"bundle add","args":["-file=../outside/x"]})",
        R"({"action":"add","args":["--stream","s","-brief-file=/etc/passwd"]})",
        R"({"action":"add","args":["--stream","s","---brief-file=/etc/passwd"]})",
        R"({"action":"add","args":["--stream","s","-brief-file","/etc/passwd"]})",
        R"({"action":"add","args":["--stream","s","-brief-file","../outside/x"]})",
        R"({"action":"policy set","args":["--epoch","1","../outside/x","--reason","x"]})",
        R"({"action":"policy set","args":["--unknown-flag","val","../outside/x","--reason","x"]})",
        R"({"action":"policy check","args":["--epoch","1","../outside/x"]})",
        R"({"action":"policy check","args":["-epoch","1","link/x"]})",
        R"({"action":"policy check","args":["--unknown-flag","1","../outside/x"]})",
        R"({"action":"restore","args":["--epoch","1","../outside/x"]})",
        R"({"action":"restore","args":["--unknown-flag","1","link/x"]})",
        R"({"action":"stream add","args":["s","-repo=/etc"]})",
        R"({"action":"stream add","args":["s","-repo","/etc"]})",
        R"({"action":"stream add","args":["s","---repo=/etc"]})",
        R"({"action":"stream add","args":["s","--repo","file:///etc"]})",
    };
    for (const auto& body : bad) {
        FakeRunner f;
        Result r;
        std::string err;
        CHECK(!call_sprint(emma, body, l, f.fn(), r, err));
        CHECK(f.calls.empty());
    }

    fs::remove_all(base);
}

void test_verb_maps_to_argv_as_caller() {
    Launcher l = test_launcher();
    struct Case {
        std::string body;
        std::vector<std::string> tail;
        bool is_cold;
    };
    const std::vector<Case> cases = {
        {R"({"action":"take","args":["c1@2"]})", {"take", "c1@2", "--as", "stella"}, false},
        {R"({"action":"finish","args":["c1@2","--head","abc","--epoch","3"]})",
         {"finish", "c1@2", "--head", "abc", "--epoch", "3", "--as", "stella"}, false},
        {R"({"action":"stream add","args":["s","--repo","o/r"]})",
         {"stream", "add", "s", "--repo", "o/r", "--as", "stella"}, false},
        {R"({"action":"policy activate","args":["4"]})", {"policy", "activate", "4", "--as", "stella"}, false},
        {R"({"action":"next"})", {"next", "--as", "stella"}, false},
        {R"({"action":"help","args":["take"]})", {"help", "take"}, true},
        {R"({"action":"version"})", {"version"}, true},
    };
    for (const auto& c : cases) {
        FakeRunner f;
        f.answers = {{"ok\n", 0, 3}};
        Result r;
        std::string err;
        CHECK(call_sprint(Caller{"stella", "", false}, c.body, l, f.fn(), r, err));
        CHECK(r.code == 0 && r.output == "ok\n");
        CHECK(f.calls.size() == 1);
        auto want = l.prefix;
        want.push_back(l.sprint);
        want.insert(want.end(), c.tail.begin(), c.tail.end());
        CHECK(f.calls[0].argv == want);
        CHECK(f.calls[0].dir == l.dir);
        const bool has_as = has_item(f.calls[0].env, "NOVA_SPRINT_AS=stella");
        CHECK(has_as == !c.is_cold);
    }
}

void test_stdin_goes_to_wake() {
    Launcher l = test_launcher();
    FakeRunner f;
    Result r;
    std::string err;
    CHECK(call_sprint(Caller{"emma", "", false}, R"({"action":"wake","stdin":"DEAL c1@1\n"})", l, f.fn(), r, err));
    CHECK(f.calls.size() == 1);
    CHECK(f.calls[0].stdin_data == "DEAL c1@1\n");

    FakeRunner f2;
    CHECK(!call_sprint(Caller{"emma", "", false}, R"({"action":"take","args":["c"],"stdin":"x"})", l, f2.fn(), r, err));
    CHECK(f2.calls.empty());
}

void test_work_board_verbs_pass_and_never_hook() {
    const fs::path proj = fs::temp_directory_path() / ("nexus-sprint-wb-" + std::to_string(::getpid()));
    fs::create_directories(proj);
    Caller stella{"stella", proj.string(), false};
    Launcher l = test_launcher();

    struct WbCase {
        std::string verb;
        std::vector<std::string> args;
    };
    const std::vector<WbCase> cases = {
        {"work add", {"/tmp/x is flaky: find out why", "--note", "/var/log says so", "--for", "kim"}},
        {"work next", {}},
        {"work done", {"w1", "--result", "/etc/hosts was the cause; fixed"}},
        {"work block", {"w1", "--on", "a key from glenn"}},
        {"work unblock", {"w1"}},
        {"work list", {"--blocked", "--all"}},
        {"work drop", {"w1", "--reason", "done elsewhere"}},
        {"work renew", {"w1"}},
    };
    for (const auto& c : cases) {
        std::ostringstream body;
        body << "{\"action\":" << json_quote(c.verb) << ",\"args\":[";
        for (std::size_t i = 0; i < c.args.size(); ++i) {
            if (i > 0) body << ",";
            body << json_quote(c.args[i]);
        }
        body << "]}";

        FakeRunner f;
        Result r;
        std::string err;
        CHECK(call_sprint(stella, body.str(), l, f.fn(), r, err));
        CHECK(f.calls.size() == 1);
        std::vector<std::string> want_tail = {"work", c.verb.substr(5)};
        want_tail.insert(want_tail.end(), c.args.begin(), c.args.end());
        want_tail.push_back("--as");
        want_tail.push_back("stella");
        const auto& argv = f.calls[0].argv;
        CHECK(argv.size() >= want_tail.size());
        if (argv.size() >= want_tail.size()) {
            std::vector<std::string> got_tail(argv.end() - static_cast<std::ptrdiff_t>(want_tail.size()), argv.end());
            CHECK(got_tail == want_tail);
        }
        CHECK(has_item(f.calls[0].env, "NOVA_SPRINT_AS=stella"));
        CHECK(has_item(f.calls[0].env, "NOVA_SPRINT_BUS_OWNER=nexus-server"));

        // Even a "hook in first" refusal hooks no one in for work board
        FakeRunner f2;
        f2.answers = {{"SPRINT REFUSED x: hook in first: nova-sprint hook --as stella --role worker\n", 1, 0}};
        CHECK(call_sprint(stella, body.str(), l, f2.fn(), r, err));
        CHECK(f2.calls.size() == 1);
        CHECK(!contains(r.output, "nexus did not hook you in"));
    }
    fs::remove_all(proj);
}

void test_exit_and_text_pass_through() {
    Launcher l = test_launcher();
    for (int code : {1, 2}) {
        FakeRunner f;
        f.answers = {{"SPRINT REFUSED take: not dealt to this row\nnext: nova-sprint next --as stella\n", code, 0}};
        Result r;
        std::string err;
        CHECK(call_sprint(Caller{"stella", "", false}, R"({"action":"take","args":["c1@1"]})", l, f.fn(), r, err));
        CHECK(r.code == code);
        CHECK(r.output.rfind("SPRINT REFUSED take: not dealt", 0) == 0);
        CHECK(f.calls.size() == 1);
    }
    auto fail_runner = [](const RunSpec&, Result&, std::string& err) -> bool {
        err = "nova-sprint could not be run: no such file";
        return false;
    };
    Result r;
    std::string err;
    CHECK(!call_sprint(Caller{"stella", "", false}, R"({"action":"next"})", l, fail_runner, r, err));
    CHECK(contains(err, "could not be run"));
}

void test_bus_owner_beside_acting_name() {
    Launcher l = test_launcher();
    struct Case {
        std::string body;
        bool owner;
    };
    for (const auto& c : std::vector<Case>{
             {R"({"action":"take","args":["c1@1"]})", true},
             {R"({"action":"next"})", true},
             {R"({"action":"help"})", false},
             {R"({"action":"version"})", false},
         }) {
        FakeRunner f;
        Result r;
        std::string err;
        CHECK(call_sprint(Caller{"stella", "", false}, c.body, l, f.fn(), r, err));
        CHECK(has_item(f.calls[0].env, "NOVA_SPRINT_BUS_OWNER=nexus-server") == c.owner);
    }
}

void test_output_held_to_spill_file() {
    CHECK(kMaxOutput == (64u << 20));
    for (std::size_t n : std::vector<std::size_t>{0u, 10u, 1u << 20, kMaxOutput}) {
        const std::string in(n, 'q');
        CHECK(cap_output(in) == in);
    }
    // 65 MiB -> truncated to exact 64 MiB with Go-matching notice
    {
        const std::string in(65u << 20, 'a');
        const std::string got = cap_output(in);
        const std::string notice =
            "\n\n[Result truncated: the full result is 68157440 bytes; only its start is kept, 64 MiB with this note. "
            "Name one record: action show with args [<name>]; for the queue, action queue with args [\"--state\", <state>] "
            "or [\"--json\"] (nova-sprint help show, help queue).]";
        CHECK(got.size() == kMaxOutput);
        CHECK(got.compare(got.size() - notice.size(), notice.size(), notice) == 0);
        CHECK(got.substr(0, 16) == std::string(16, 'a'));
    }
    // UTF-8 boundary preservation for 2-, 3-, and 4-byte codepoints
    for (const std::string& ch : std::vector<std::string>{"\xC3\xA9", "\xE2\x82\xAC", "\xF0\x9F\x98\x80"}) {
        for (int shift = 0; shift < 4; ++shift) {
            std::string in(static_cast<std::size_t>(shift), 'x');
            const std::size_t target_len = static_cast<std::size_t>(shift) + ((kMaxOutput / ch.size()) + 4u) * ch.size();
            std::string block;
            block.reserve(16384u * ch.size());
            for (std::size_t i = 0; i < 16384u; ++i) block += ch;
            in.reserve(target_len);
            while (in.size() + block.size() <= target_len) in += block;
            while (in.size() < target_len) in += ch;
            const std::string out = cap_output(in);
            CHECK(out.size() <= kMaxOutput);
            const std::size_t note_pos = out.rfind("\n\n[Result truncated:");
            CHECK(note_pos != std::string::npos);
            if (note_pos != std::string::npos) {
                std::size_t start = (note_pos > 64u) ? (note_pos - 64u) : 0u;
                while (start < note_pos && (static_cast<unsigned char>(out[start]) & 0xC0u) == 0x80u) ++start;
                CHECK(is_valid_utf8(out.substr(start, note_pos - start)));
            }
            CHECK(contains(out, "full result is " + std::to_string(in.size()) + " bytes"));
        }
    }
    // Explicit total_bytes > out.size() reports the true original/total size rather than capped buffer size
    {
        const std::string capped(kMaxOutput + 1024u, 'z');
        const std::size_t true_total = 100u << 20;
        const std::string out = cap_output(capped, true_total);
        CHECK(out.size() == kMaxOutput);
        CHECK(contains(out, "full result is " + std::to_string(true_total) + " bytes"));
    }
}

void test_read_services_permissions() {
    const fs::path base = fs::temp_directory_path() / ("nexus-sprint-perm-" + std::to_string(::getpid()));
    fs::remove_all(base);
    fs::create_directories(base);
    const fs::path file = base / "services.json";
    {
        std::ofstream(file) << R"({"services":[]})";
    }
    ::chmod(file.c_str(), 0600);
    std::string data, err;
    CHECK(read_services(file.string(), data, err));
    CHECK(data == R"({"services":[]})");

    for (mode_t mode : {mode_t{0620}, mode_t{0602}, mode_t{0666}}) {
        ::chmod(file.c_str(), mode);
        err.clear();
        CHECK(!read_services(file.string(), data, err));
        CHECK(contains(err, "only it can write"));
    }
    ::chmod(file.c_str(), 0600);
    const fs::path link = base / "link.json";
    fs::create_symlink(file, link);
    CHECK(!read_services(link.string(), data, err));
    fs::remove_all(base);
}

void test_deadlines_and_exec_hardening() {
    // 1. Shared deadline across multi-step call_sprint and rehook_sprint
    {
        Launcher l = test_launcher();
        FakeRunner f;
        f.answers = {
            {"SPRINT REFUSED hold: hook in first: nova-sprint hook --as stella --role worker\n", 1, 0},
            {"nova-sprint hold\nwho: coordinator\n", 0, 0},
        };
        Result r;
        std::string err;
        CHECK(call_sprint(Caller{"stella", "", false}, R"({"action":"hold","args":["x"]})", l, f.fn(), r, err));
        CHECK(f.calls.size() == 2);
        CHECK(f.calls[0].deadline.has_value() && f.calls[1].deadline.has_value());
        CHECK(*f.calls[0].deadline == *f.calls[1].deadline);
    }
    {
        Launcher l = test_launcher();
        FakeRunner f;
        f.answers = {shown_row_out("stella", "worker", "bus-old"), {"HOOKED stella\n", 0, 0}};
        Result r;
        std::string err;
        CHECK(rehook_sprint("stella", l, f.fn(), r, err));
        CHECK(f.calls.size() == 2);
        CHECK(f.calls[0].deadline.has_value() && f.calls[1].deadline.has_value());
        CHECK(*f.calls[0].deadline == *f.calls[1].deadline);
        CHECK(f.calls[0].deadline_sec == kRehookDeadlineSec);
        CHECK(kRehookDeadlineSec <= 100);
    }

    // 2. Bounded waitpid when child closes stdout/stderr and stays alive
    {
        RunSpec spec;
        spec.argv = {"/bin/sh", "-c", "exec >/dev/null 2>&1; exec sleep 5"};
        spec.env = {"PATH=/usr/bin:/bin"};
        spec.deadline_sec = 1;
        spec.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
        Result r;
        std::string err;
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(!exec_run(spec, r, err));
        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        CHECK(contains(err, "did not finish"));
        CHECK(elapsed_ms < 3000);
    }

    // 3. Post-reap WaitDelay: child exits 0 while grandchild holds stdout open
    {
        RunSpec spec;
        spec.argv = {"/bin/sh", "-c", "(sleep 5) & echo done; exit 0"};
        spec.env = {"PATH=/usr/bin:/bin"};
        spec.deadline_sec = 30;
        spec.wait_delay_ms = 200;
        Result r;
        std::string err;
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(exec_run(spec, r, err));
        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        CHECK(r.code == 0);
        CHECK(r.output == "done\n");
        CHECK(elapsed_ms < 3000);
    }

    // 4. Signalled child exit code is 255 (matching Go)
    {
        RunSpec spec;
        spec.argv = {"/bin/sh", "-c", "kill -9 $$"};
        spec.env = {"PATH=/usr/bin:/bin"};
        Result r;
        std::string err;
        CHECK(exec_run(spec, r, err));
        CHECK(r.code == 255);
    }

    // 5. SIGPIPE reset to SIG_DFL in child even when parent ignores SIGPIPE
    {
        auto prev = ::signal(SIGPIPE, SIG_IGN);
        RunSpec spec;
        spec.argv = {"/bin/sh", "-c", "kill -PIPE $$"};
        spec.env = {"PATH=/usr/bin:/bin"};
        Result r;
        std::string err;
        CHECK(exec_run(spec, r, err));
        ::signal(SIGPIPE, prev);
        CHECK(r.code == 255);
    }

    // 6. Deduplicate duplicate env var names last-wins
    {
        const std::vector<std::string> raw = {"A=1", "B=2", "A=3", "C=4", "B=5"};
        const std::vector<std::string> want = {"A=3", "C=4", "B=5"};
        CHECK(dedup_env(raw) == want);

        RunSpec spec;
        spec.argv = {"/bin/sh", "-c", "printf '%s:%s' \"$FOO\" \"$BAR\""};
        spec.env = {"PATH=/usr/bin:/bin", "FOO=old", "BAR=1", "FOO=new"};
        Result r;
        std::string err;
        CHECK(exec_run(spec, r, err));
        CHECK(r.code == 0 && r.output == "new:1");
    }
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
    test_up_without_db_credentials();
    test_confine_hardening();
    test_verb_maps_to_argv_as_caller();
    test_stdin_goes_to_wake();
    test_work_board_verbs_pass_and_never_hook();
    test_exit_and_text_pass_through();
    test_bus_owner_beside_acting_name();
    test_output_held_to_spill_file();
    test_read_services_permissions();
    test_deadlines_and_exec_hardening();

    std::cout << "nexus_sprint_test: " << g_checks << " checks, " << g_failed << " failed\n";
    return g_failed == 0 ? 0 : 1;
}
