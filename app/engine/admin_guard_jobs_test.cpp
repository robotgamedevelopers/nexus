// The admin AI's shell guards judged off the loop (admin_guard_jobs.h): a hook call becomes one job of the
// coordinator, run by its deterministic manual executor (no threads, no clock), and its answer comes back with its
// words from the engine's own Starlark tree (scripts/policy/admin_guards.star, loaded as the engine loads it). Each
// way a call cannot be judged is refused: no coordinator, a stopped AI, a job past its deadline, a list that does not
// parse, a table that does not read, Starlark that cannot answer.
#include "app/engine/admin_guard_jobs.h"
#include "app/starlark/starlark.h"
#include "app/guards/roots.h"
#include "app/guards/tests/v1_cases.h"

#include <cstdio>
#include <fstream>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

using namespace nexus::app;
using namespace nexus::app::engine;

namespace {

int g_checks = 0;
int g_failed = 0;
#define CHECK(expr)                                                                       \
    do {                                                                                  \
        ++g_checks;                                                                       \
        if (!(expr)) {                                                                    \
            ++g_failed;                                                                   \
            std::fprintf(stderr, "%s:%d: CHECK FAILED: %s\n", __FILE__, __LINE__, #expr); \
        }                                                                                 \
    } while (0)
#define CHECK_SAYS(text, needle) CHECK((text).find(needle) != std::string::npos)

struct Answer {
    drivers::GuardCall call;
    std::optional<std::string> deny;
};

struct Rig {
    nexus::starlark::CapabilityHost caps;
    std::unique_ptr<nexus::starlark::StarlarkHost> starlark;
    std::shared_ptr<AsyncJobCoordinator> jobs = std::make_shared<AsyncJobCoordinator>(true);
    std::uint64_t now = 1000;
    std::vector<Answer> answers;
    bool table_reads = true;
    std::optional<std::string> allow_text;
    bool words_answer = true;
    drivers::GuardJudge judge;

    Rig() {
        starlark = std::make_unique<nexus::starlark::StarlarkHost>(caps);
        const auto rep = starlark->load_game_tree(NEXUS_REPO_ROOT);
        CHECK(rep.ok);
        if (!rep.ok) std::fprintf(stderr, "load_game_tree: %s\n", rep.error.c_str());
        AdminGuardEnv env;
        env.jobs = [this]() { return jobs; };
        env.now_ms = [this]() { return now; };
        env.home = guards_cases::kHome;
        env.server_pid = guards_cases::kServer;
        env.table = [this](std::vector<nexus::guards::ProcRow>& rows, std::string& why) {
            if (!table_reads) {
                why = "process_table";
                return false;
            }
            rows = guards_cases::proc_table();
            return true;
        };
        env.allow_text = [this](std::optional<std::string>& out, std::string&) {
            out = allow_text;
            return true;
        };
        env.realpath = nexus::guards::spelled_realpath();
        env.allow_file_shown = "~/st/ssh-identities.json";
        env.words = [this](const std::string& fn, const std::string& args) -> std::optional<std::string> {
            if (!words_answer) return std::nullopt;
            const auto res = starlark->call(kAdminGuardWordsModule, fn, args);
            if (!res.ok) std::fprintf(stderr, "words %s: %s\n", fn.c_str(), res.error.c_str());
            return res.ok ? std::optional<std::string>(res.result_json) : std::nullopt;
        };
        env.answer = [this](const drivers::GuardCall& c, const std::optional<std::string>& deny) {
            answers.push_back(Answer{c, deny});
        };
        judge = make_admin_guard_judge(std::move(env));
    }

    static drivers::GuardCall call(const std::string& command, const std::string& tool = "Bash") {
        drivers::GuardCall g;
        g.session_id = "s1";
        g.ai_name = "admin";
        g.launch = 1;
        g.harness_pid = guards_cases::kHarness;
        g.fallback_cwd = guards_cases::kCwd;
        g.call.request_id = "req-" + std::to_string(++counter());
        g.call.tool_name = tool;
        if (!command.empty()) g.call.command = command;
        return g;
    }
    static int& counter() {
        static int n = 0;
        return n;
    }

    /** One call through the whole path: judged, run off the loop, answered on it. */
    std::optional<std::string> ask(const drivers::GuardCall& g) {
        const std::size_t before = answers.size();
        judge(g);
        CHECK(answers.size() == before);  // nothing is answered on the call itself
        CHECK(jobs->run_next_manual_work());
        CHECK(jobs->drain_completions() == 1);
        CHECK(answers.size() == before + 1);
        if (answers.size() != before + 1) return std::string("<no answer>");
        CHECK(answers.back().call.call.request_id == g.call.request_id);
        return answers.back().deny;
    }
};

void test_judged_off_the_loop_with_words() {
    Rig r;
    const auto ssh = r.ask(Rig::call("ssh -v -F /dev/null root@192.0.2.142"));
    CHECK(ssh.has_value());
    if (ssh) {
        CHECK(ssh->rfind("nexus refuses `ssh -v -F /dev/null root@192.0.2.142`: it names no key (-i)", 0) == 0);
        CHECK_SAYS(*ssh, "(~/st/ssh-identities.json).");
    }
    const auto kill = r.ask(Rig::call("pkill -f nova-bus"));
    CHECK(kill.has_value() && kill->find("61544") != std::string::npos && kill->find("pgrep -fl") != std::string::npos);
    CHECK(!r.ask(Rig::call("ls -la && git status")).has_value());
    CHECK(!r.ask(Rig::call("ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes root@h true")).has_value());
    CHECK(!r.ask(Rig::call("", "Read")).has_value());
    CHECK(!r.ask(Rig::call("ssh root@h", "Write")).has_value());  // only a shell's command is read
}

// v1 rootHooks' first two: work no stop could clear, and what acts on a root, by a command or by a file tool's path.
void test_later_work_and_the_root_rule() {
    Rig r;
    auto cron = Rig::call("", "CronCreate");
    CHECK(!r.ask(cron).has_value());        // a session's own cron ends with it
    cron = Rig::call("", "CronCreate");
    cron.call.durable = true;
    const auto durable = r.ask(cron);
    CHECK(durable && durable->rfind("nexus refuses durable crons: the person's stop must clear every task and timer", 0) == 0);
    const auto trigger = r.ask(Rig::call("", "RemoteTrigger"));
    CHECK(trigger && trigger->rfind("nexus refuses remote triggers: they run outside this machine", 0) == 0);

    const auto walk = r.ask(Rig::call("find / -name x"));
    CHECK(walk && walk->rfind(std::string(nexus::guards::kRootRule), 0) == 0);
    for (const auto& [tool, field, value, refused] : std::vector<std::tuple<std::string, std::string, std::string, bool>>{
             {"Grep", "path", "/Volumes", true}, {"Glob", "pattern", "/**", true}, {"Read", "file_path", "/Users", true},
             {"Glob", "pattern", "**/*.cpp", false}, {"Grep", "pattern", "/", false}, {"Read", "file_path", std::string(guards_cases::kCwd) + "/a.txt", false}}) {
        auto g = Rig::call("", tool);
        g.call.paths = {{field, value}};
        const auto said = r.ask(g);
        CHECK(said.has_value() == refused);
        if (said.has_value() != refused) std::fprintf(stderr, "%s %s %s: %s\n", tool.c_str(), field.c_str(), value.c_str(), said ? said->c_str() : "let through");
    }

    // A walled seat's: those two alone, answered on the spot, with nothing read and no job.
    const auto seat = [&](const std::string& tool, bool lasting) {
        auto g = Rig::call("find /", tool);
        g.later_work_only = true;
        g.call.durable = lasting;
        const std::size_t before = r.answers.size();
        r.judge(g);
        CHECK(r.answers.size() == before + 1 && !r.jobs->run_next_manual_work());
        return r.answers.back().deny;
    };
    CHECK(seat("RemoteTrigger", false) && seat("CronCreate", true) && !seat("CronCreate", false));
}

void test_what_cannot_be_judged_is_refused() {
    Rig r;
    r.allow_text = std::string("{\"allow\": [\"../id_rsa\"]}");
    const auto shape = r.ask(Rig::call("ssh root@h"));
    CHECK(shape.has_value() && shape->rfind("nexus could not check this call (~/st/ssh-identities.json is not", 0) == 0);
    r.allow_text = std::string("{\"allow\": [\"person-pq\"]}");
    CHECK(!r.ask(Rig::call("ssh -F /dev/null -i ~/.ssh/person-pq -o IdentitiesOnly=yes root@h")).has_value());
    r.allow_text.reset();

    r.table_reads = false;
    const auto table = r.ask(Rig::call("pkill -f x"));
    CHECK(table.has_value() && table->find("the process table does not read") != std::string::npos);
    CHECK(!r.ask(Rig::call("echo no kill here")).has_value());  // the table is read only for a kill
    r.table_reads = true;

    // Starlark cannot answer: still refused, with the judgement as the reason.
    r.words_answer = false;
    const auto bare = r.ask(Rig::call("ssh root@h"));
    CHECK(bare.has_value() && *bare == "admin_guards ssh_identity");
    const auto bare_kill = r.ask(Rig::call("pkill -f nova-bus"));
    CHECK(bare_kill.has_value() && *bare_kill == "admin_guards kill");  // names none of the processes it read
    r.words_answer = true;

    // Past its deadline: refused as unchecked, once; the late worker answers nothing more.
    const std::size_t before = r.answers.size();
    r.judge(Rig::call("ssh root@h"));
    r.now += kAdminGuardDeadlineMs + 1;
    CHECK(r.jobs->check_deadlines(r.now) == 1);
    CHECK(r.jobs->drain_completions() == 1);
    CHECK(r.answers.size() == before + 1 && r.answers.back().deny &&
          r.answers.back().deny->find("took longer than nexus waits") != std::string::npos);
    (void)r.jobs->run_next_manual_work();
    (void)r.jobs->drain_completions();
    CHECK(r.answers.size() == before + 1);

    // The AI stopped: a running judgement is refused as stopped, and a new one at once.
    r.judge(Rig::call("ls"));
    r.jobs->on_ai_stopped("admin");
    (void)r.jobs->drain_completions();
    CHECK(r.answers.size() == before + 2 && r.answers.back().deny &&
          r.answers.back().deny->find("the AI was stopped") != std::string::npos);
    r.judge(Rig::call("ls"));
    CHECK(r.answers.size() == before + 3 && r.answers.back().deny &&
          r.answers.back().deny->find("the AI was stopped") != std::string::npos);
    r.jobs->on_ai_resumed("admin");
    CHECK(!r.ask(Rig::call("ls")).has_value());

    // No coordinator: refused at once.
    AdminGuardEnv env;
    std::vector<std::optional<std::string>> said;
    env.answer = [&](const drivers::GuardCall&, const std::optional<std::string>& d) { said.push_back(d); };
    make_admin_guard_judge(std::move(env))(Rig::call("ls"));
    CHECK(said.size() == 1 && said[0] == std::optional<std::string>("admin_guards unchecked unjudged"));
}

/** The guards' jobs have their own room: other jobs that keep every worker of theirs busy never hold up a guarded call. */
void test_reserved_room() {
    Rig r;
    r.jobs->set_max_workers_for_test(1);
    const auto submit_other = [&r]() {
        AsyncJobSpec other;
        other.ai_name = "admin";
        other.tool_name = "nexus_child_batch";
        other.conn = r.jobs->ensure_connection(7);
        other.work = [](const std::atomic<bool>&) { return std::string("other"); };
        CHECK(r.jobs->submit(std::move(other)).ok());
    };
    submit_other();
    submit_other();
    CHECK(r.jobs->queued_job_count() == 1);  // the ordinary room's one worker is busy
    for (const char* command : {"ls", "ssh root@h"}) {
        const std::size_t before = r.answers.size();
        r.judge(Rig::call(command));
        CHECK(r.jobs->queued_job_count() == 1);  // the guarded call did not queue behind them
        std::uint64_t guard = 0;
        for (const auto& j : r.jobs->snapshot_jobs()) {
            if (j.tool_name == "admin_guards" && j.worker_active) guard = j.job_id;
        }
        CHECK(guard != 0 && r.jobs->finish_manual_worker(guard));
        (void)r.jobs->drain_completions();
        CHECK(r.answers.size() == before + 1);
    }
    CHECK(r.answers.size() == 2 && !r.answers[0].deny.has_value() && r.answers[1].deny.has_value());
}

void test_real_reads() {
    std::optional<std::string> text;
    std::string why;
    CHECK(read_allow_text("absent-ssh-identities.json", text, why) && !text.has_value());
    {
        std::ofstream("present-ssh-identities.json") << "{\"allow\": [\"rowan-pq\"]}";
    }
    CHECK(read_allow_text("present-ssh-identities.json", text, why) && text == std::optional<std::string>("{\"allow\": [\"rowan-pq\"]}"));
    ::mkdir("a-directory", 0700);
    CHECK(!read_allow_text("a-directory", text, why) && why == "allow_list_read");
    const auto rp = os_realpath();
    const auto here = rp(".");
    CHECK(here.has_value() && !here->empty() && (*here)[0] == '/');
    CHECK(!rp("absent/path/x").has_value());
    const auto env = server_admin_guard_env("/state/dir", nullptr, nullptr, nullptr, nullptr);
    CHECK(env.allow_file_shown == "/state/dir/ssh-identities.json");
    CHECK(env.server_pid == static_cast<std::int64_t>(::getpid()));
    CHECK(env.table && env.allow_text && env.realpath);
}

}  // namespace

int main() {
    test_judged_off_the_loop_with_words();
    test_later_work_and_the_root_rule();
    test_what_cannot_be_judged_is_refused();
    test_reserved_room();
    test_real_reads();
    std::printf("app_engine_admin_guard_jobs_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 && g_checks > 0 ? 0 : 1;
}
