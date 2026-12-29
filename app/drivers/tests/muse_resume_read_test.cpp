// The read of a Muse session's log before a resume (row 2.13, part 3): app/drivers/muse_resume_read.h, the settle that
// fills it (wall_spec.h settle_muse_session_subagents) and the session manager's driver log at a driver's start.
// Ported from v1's drivers/rpc/test_muse_account.py (main at e83970d9a, #2149). The log is constructed, not recorded:
// the record shapes Aurora's session.jsonl showed on 2026-12-21 and 12-22. Files only under the test's own working
// directory; no real time, sockets or programs (a mock driver process).
#include "muse_resume_read.h"
#include "child_process.h"
#include "sessions.h"
#include "wall_spec.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

using namespace nexus::app::drivers;
namespace fs = std::filesystem;
namespace st = nexus::app::store;

int g_checks = 0;
int g_failed = 0;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        ++g_checks;                                                                    \
        if (!(cond)) {                                                                 \
            ++g_failed;                                                                \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
        }                                                                              \
    } while (0)

const std::string kSid = "01a24dcc-eb12-74e1-80a9-31a8064f82a7";

// The log's records, numbered as Muse numbers them.
struct Log {
    int seq = 0;
    std::vector<std::string> lines;

    void row(const std::string& pt, const std::string& payload) {
        ++seq;
        lines.push_back(R"({"schema_version":1,"stream":{"kind":"session","id":")" + kSid + R"("},"sequence":)" +
                        std::to_string(seq) + R"(,"recorded_at":)" + std::to_string(1700000000000000LL + seq) +
                        R"(,"record_type":"event","durability":"durable","payload_type":")" + pt +
                        R"(","payload_schema_version":1,"payload":)" + payload + "}");
    }
    void control(const std::string& kind, const std::string& child, const std::string& extra = "") {
        row("subagent.control." + kind, R"({"kind":"subagent_control","record":{"kind":")" + kind +
                                            R"(","subagent_id":")" + child + "\"" + extra + "}}");
    }
    void resumed(int turns, bool nested = false) {
        row("session.resumed", nested ? R"({"kind":"session_resumed","record":{"kind":"resumed","prior_turn_count":)" +
                                            std::to_string(turns) + "}}"
                                      : R"({"kind":"session_resumed","prior_turn_count":)" + std::to_string(turns) +
                                            "}");
    }
    void failed_spawn(const std::string& child) {
        control("spawn_accepted", child);
        control("resume_context_recorded", child);
        control("attempt_admitted", child);
        row("tool_batch.effect.terminal", R"({"kind":"tool_batch_effect","record":{"kind":"terminal"}})");
    }
    std::string text() const {
        std::string out;
        for (const auto& l : lines) out += l + "\n";
        return out;
    }
};

// Aurora's session: resumed at 70, a child that ran and finished, resumed at 74 then 65, and the spawns after it.
Log aurora() {
    Log g;
    g.resumed(70);
    g.control("spawn_accepted", "subagent-130");
    g.control("attempt_admitted", "subagent-130");
    g.control("start_attested", "subagent-130");
    g.control("child_session_bound", "subagent-130");
    g.control("status_updated", "subagent-130", R"(,"control_status":"running")");
    g.control("result_ready", "subagent-130");
    g.resumed(74, /*nested=*/true);
    g.resumed(65);
    g.failed_spawn("subagent-131");
    g.failed_spawn("subagent-132");
    // One closed before (by a settle): its admission still never started.
    g.failed_spawn("subagent-133");
    g.control("status_updated", "subagent-133", R"(,"control_status":"closed")");
    // One admitted again and started this time: not dangling.
    g.failed_spawn("subagent-134");
    g.control("start_attested", "subagent-134");
    g.control("status_updated", "subagent-134", R"(,"control_status":"running")");
    // One admitted, started and finished, then admitted again and started: not dangling.
    g.control("spawn_accepted", "subagent-135");
    g.control("attempt_admitted", "subagent-135");
    g.control("start_attested", "subagent-135");
    g.control("result_ready", "subagent-135");
    g.control("attempt_admitted", "subagent-135");
    g.control("start_attested", "subagent-135");
    g.control("status_updated", "subagent-135", R"(,"control_status":"running")");
    // Records before the first that sets its state add a child once, so it is not counted (or closed) three times.
    g.control("resume_context_recorded", "subagent-136");
    g.control("resume_context_recorded", "subagent-136");
    g.control("attempt_admitted", "subagent-136");
    return g;
}

const std::vector<std::string> kDangling = {"subagent-131", "subagent-132", "subagent-133", "subagent-136"};

void test_the_read_notes_a_rewound_session_and_its_dangling_admissions() {
    const MuseResumeRead r = read_muse_session_log(aurora().text());
    CHECK(r.rewound.has_value() && r.rewound->first == 74 && r.rewound->second == 65);
    CHECK(r.dangling == kDangling);
    // One plain line each, for the driver's log.
    CHECK((muse_resume_log_lines(kSid, r) ==
           std::vector<std::string>{
               "muse: session " + kSid + ": its turn count went down (prior_turn_count 74, then 65)",
               "muse: session " + kSid + ": 4 sub-agent admissions in its log never started"}));
}

void test_a_later_resume_that_counts_up_is_no_rewind() {
    Log g = aurora();
    g.resumed(66);
    const MuseResumeRead r = read_muse_session_log(g.text());
    CHECK(!r.rewound.has_value());
    CHECK((muse_resume_log_lines(kSid, r) ==
           std::vector<std::string>{"muse: session " + kSid + ": 4 sub-agent admissions in its log never started"}));
    // A count that is no integer says nothing of a rewind.
    Log h;
    h.resumed(74);
    h.row("session.resumed", R"({"kind":"session_resumed","prior_turn_count":"65"})");
    CHECK(!read_muse_session_log(h.text()).rewound.has_value());
}

void test_nothing_seen_says_nothing() {
    MuseResumeRead none;
    CHECK(muse_resume_log_lines(kSid, none).empty());
    MuseResumeRead one;
    one.dangling = {"subagent-9"};
    CHECK((muse_resume_log_lines(kSid, one) ==
           std::vector<std::string>{"muse: session " + kSid + ": 1 sub-agent admission in its log never started"}));
    // A line that is not a JSON object: nothing read.
    Log g = aurora();
    g.lines.insert(g.lines.begin() + 3, "{not json");
    const MuseResumeRead r = read_muse_session_log(g.text());
    CHECK(!r.rewound.has_value() && r.dangling.empty());
    CHECK(!read_muse_session_log("").rewound.has_value());
}

#if !defined(_WIN32)
std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

fs::path session_file(const fs::path& home) {
    const fs::path dir = home / ".local" / "share" / "muse" / "sessions" / "2026" / "12" / "21" / kSid;
    fs::create_directories(dir);
    return dir / "session.jsonl";
}

void test_the_settle_fills_the_read_and_writes_nothing_for_it() {
    const fs::path home = fs::current_path() / "settle-home";
    fs::remove_all(home);
    const fs::path file = session_file(home);
    const Log g = aurora();
    { std::ofstream(file, std::ios::binary) << g.text(); }

    // Held by a running Muse host (its .session.lock): nothing read, nothing written.
    const int lock_fd = ::open((file.parent_path() / ".session.lock").c_str(), O_CREAT | O_RDWR, 0600);
    CHECK(lock_fd >= 0 && ::flock(lock_fd, LOCK_EX | LOCK_NB) == 0);
    MuseResumeRead locked;
    CHECK(settle_muse_session_subagents(home.string(), kSid, {}, &locked).empty());
    CHECK(!locked.rewound.has_value() && locked.dangling.empty());
    CHECK(slurp(file) == g.text());
    struct stat lock_stat{};
    CHECK(::fstat(lock_fd, &lock_stat) == 0);
    // Remember the next two free slots even if the test runner passed us non-consecutive descriptors.
    const int second = ::dup(lock_fd);
    const int third = ::dup(lock_fd);
    CHECK(second >= 0 && third >= 0);
    ::close(third);
    ::close(second);
    (void)::flock(lock_fd, LOCK_UN);
    ::close(lock_fd);

    MuseResumeRead seen;
    // The reader holds the session directory, its lock and its log during the read.
    bool saw_lock = false;
    const auto inspect_lock = [&] {
        if (saw_lock) return false;
        for (int fd : {lock_fd, second, third}) {
            struct stat info{};
            if (::fstat(fd, &info) != 0 || info.st_dev != lock_stat.st_dev || info.st_ino != lock_stat.st_ino) continue;
            const int flags = ::fcntl(fd, F_GETFD);
            CHECK(flags >= 0 && (flags & FD_CLOEXEC) != 0);
            saw_lock = true;
            break;
        }
        return false;
    };
    const auto closed = settle_muse_session_subagents(home.string(), kSid, inspect_lock, &seen);
    CHECK(saw_lock);
    // Each unfinished child closed once (subagent-136's two earlier records add it once).
    CHECK((closed == std::vector<std::string>{"subagent-131", "subagent-132", "subagent-134", "subagent-135",
                                              "subagent-136"}));
    CHECK(seen.rewound.has_value() && seen.rewound->first == 74 && seen.rewound->second == 65);
    CHECK(seen.dangling == kDangling);
    const std::string after = slurp(file);
    CHECK(after.size() > g.text().size() && after.compare(0, g.text().size(), g.text()) == 0);
    // The next host's read: nothing left to close, the same facts, nothing written.
    MuseResumeRead again;
    CHECK(settle_muse_session_subagents(home.string(), kSid, {}, &again).empty());
    CHECK(again.rewound.has_value() && again.dangling == kDangling);
    CHECK(slurp(file) == after);
    // A line that is JSON and no object is passed over, by the read and by the settle, as in v1: the rest is read.
    { std::ofstream(file, std::ios::binary) << "null\n" << g.text(); }
    MuseResumeRead past;
    CHECK(settle_muse_session_subagents(home.string(), kSid, {}, &past) == closed);
    CHECK(past.rewound.has_value() && past.dangling == kDangling);
    // The caller that asks for nothing gets the settle as before.
    CHECK(settle_muse_session_subagents(home.string(), kSid).empty());
    // Out of its budget: nothing seen, nothing closed, nothing written.
    { std::ofstream(file, std::ios::binary) << g.text(); }
    MuseResumeRead cut;
    CHECK(settle_muse_session_subagents(home.string(), kSid, [] { return true; }, &cut).empty());
    CHECK(!cut.rewound.has_value() && cut.dangling.empty() && slurp(file) == g.text());
    fs::remove_all(home);
}

Status pass_through_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                         std::vector<int>&) {
    argv.insert(argv.begin(), {"/test/wall-exec", "--"});
    return Status::ok();
}

void test_a_resumed_hosts_start_logs_what_the_read_saw() {
    const fs::path home = fs::current_path() / "driver-home";
    fs::remove_all(home);
    fs::create_directories(home);
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "muse-resume", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok());
    mgr->set_wall_wrapper(pass_through_wall);
    mgr->set_admin_authority([](const std::string&) { return true; });
    std::vector<std::string> logged;
    mgr->set_driver_log([&logged](std::string_view line) { logged.emplace_back(line); });
    SessionConfig cfg;
    cfg.session_id = "m1";
    cfg.ai_name = "maya";
    cfg.harness = Harness::Muse;
    cfg.binary = "/bin/muse";
    cfg.account_home = home.string();
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    CHECK(mgr->start_driver("m1").is_ok());
    // Muse names the session it opened; the host ends; the next start resumes it, after the read.
    int req = 0;
    for (const std::string& body : std::vector<std::string>{
             "{}", R"({"models":[]})", R"({"state":"accountLogin","credentialRequired":true})", R"({"subscriptionActive":true})",
             R"({"session":{"sessionId":")" + kSid + R"(","approvalMode":{"mode":"promptUnmatched"}}})", "{}", "{}"}) {
        host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + std::to_string(++req) + R"(,"result":)" + body + "}");
        CHECK(mgr->poll_session("m1", 0, 1000).is_ok());
    }
    CHECK(mgr->session("m1")->vendor_session_id == kSid);
    { std::ofstream(session_file(home), std::ios::binary) << aurora().text(); }
    host.exit_all(0);
    CHECK(mgr->poll_session("m1", 0, 1001).is_ok());
    logged.clear();
    CHECK(mgr->start_driver("m1").is_ok());
    bool rewound = false, dangling = false;
    for (const auto& l : logged) {
        rewound = rewound || l == "muse: session " + kSid + ": its turn count went down (prior_turn_count 74, then 65)";
        dangling = dangling || l == "muse: session " + kSid + ": 4 sub-agent admissions in its log never started";
    }
    CHECK(rewound && dangling);
    // Nothing of it is owed to the AI: no stuck line on the new host.
    CHECK(mgr->adapter("m1")->muse_spawns().stuck() == MuseSpawns::Stuck::No);
    fs::remove_all(home);
}
#endif

} // namespace

int main() {
    std::printf("Running app_drivers muse_resume_read tests:\n");
    test_the_read_notes_a_rewound_session_and_its_dangling_admissions();
    test_a_later_resume_that_counts_up_is_no_rewind();
    test_nothing_seen_says_nothing();
#if !defined(_WIN32)
    test_the_settle_fills_the_read_and_writes_nothing_for_it();
    test_a_resumed_hosts_start_logs_what_the_read_saw();
#endif
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
