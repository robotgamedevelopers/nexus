// Sign-in as v1.0.80 does it (roadmap row 2.5, t-sp-sign-in), stated against v2's real DriverSessionManager.
//
// One case per v1 case, each named after it and run as its own ctest (app_drivers_sign_in_<case>). Every case says
// where v1.0.80 does what it checks (file:line at the tag v1.0.80) and the v1 test it comes from. A case v2 fails
// today is marked in CMakeLists.txt with the reason, and passes only by printing its CHECK_V1 line; the others guard
// what v2 already does as v1 does.
//
// Two kinds of check, so that a case marked to fail can only fail for the reason it is marked:
//   REQUIRE: the rig and the steps before the behaviour (a session added, a turn opened). A failure aborts, which
//            ctest reports as an exception, red whether the case is marked or not.
//   CHECK:   v1's behaviour. A failure exits 1.
//   CHECK_V1: the check a marked case fails at today; see below.
//
// Mock processes only: no real time (now_ms is an argument), no sockets, no network, no files.
#include "peer_start.h"
#include "sessions.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

int g_checks = 0;

#define REQUIRE(x)                                                              \
    do {                                                                        \
        if (!(x)) {                                                             \
            std::fprintf(stderr, "SETUP FAILED at line %d: %s\n", __LINE__, #x); \
            std::abort();                                                       \
        }                                                                       \
    } while (0)

#define CHECK(x)                                                                    \
    do {                                                                            \
        ++g_checks;                                                                 \
        if (!(x)) {                                                                 \
            std::fprintf(stderr, "V1 BEHAVIOUR NOT MET at line %d: %s\n", __LINE__, #x); \
            std::exit(1);                                                           \
        }                                                                           \
    } while (0)

// The one check a case marked expected-to-fail fails at today. It names the case, and CMakeLists.txt passes that case
// only on the line "V1 BEHAVIOUR NOT MET [<case>]" (PASS_REGULAR_EXPRESSION): a failure anywhere else, an abort, a
// sanitizer's exit or a wrapper's exit code never passes it, and a case that starts to pass fails until unmarked.
const char* g_case = "";
#define CHECK_V1(x)                                                                                       \
    do {                                                                                                  \
        ++g_checks;                                                                                       \
        if (!(x)) {                                                                                       \
            std::fprintf(stderr, "V1 BEHAVIOUR NOT MET [%s] at line %d: %s\n", g_case, __LINE__, #x);     \
            std::exit(1);                                                                                 \
        }                                                                                                 \
    } while (0)

Status pass_through_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                         std::vector<int>&) {
    argv.insert(argv.begin(), {"/test/wall-exec", "--"});
    return Status::ok();
}

// The mock host with three things the cases need: a line said to ONE driver (the plain mock says it to all), every
// line written to each driver, and each driver's end. A responder answers a vendor CLI's requests by method.
class Router final : public ProcessHost {
public:
    using Responder = std::function<std::vector<std::string>(const std::string& method, std::uint64_t id)>;

    Status spawn(const HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                 std::unique_ptr<ProcessHandle>& out) override {
        std::unique_ptr<ProcessHandle> h;
        Status s = inner_.spawn(spec, preserve_fds, h);
        if (s.is_ok()) {
            ++spawns;
            out = std::make_unique<Handle>(*this, std::move(h));
        }
        return s;
    }

    void say(std::int64_t pid, std::string line) { pending_[pid].push_back(std::move(line)); }

    // How many lines written to any driver (or to pid's) contain text.
    std::size_t wrote(std::string_view text, std::int64_t pid = -1) const {
        std::size_t n = 0;
        for (const auto& [p, line] : written)
            if ((pid < 0 || p == pid) && line.find(text) != std::string::npos) ++n;
        return n;
    }

    std::string stderr_line;  // what every driver writes to its stderr as it starts
    std::size_t spawns = 0;
    std::vector<std::pair<std::int64_t, std::string>> written;
    std::set<std::int64_t> ended;
    Responder respond;

private:
    class Handle final : public ProcessHandle {
    public:
        Handle(Router& r, std::unique_ptr<ProcessHandle> h) : r_(r), h_(std::move(h)) {}
        Status write_line(std::string_view line) override {
            r_.written.emplace_back(h_->pid(), std::string(line));
            Status s = h_->write_line(line);
            if (r_.respond) {
                JsonValue doc;
                if (parse_json(line, doc).is_ok()) {
                    const auto method = doc.get_str("method");
                    const auto id = doc.get_u64("id");
                    if (method && id) {
                        for (auto& reply : r_.respond(*method, *id)) r_.say(h_->pid(), std::move(reply));
                    }
                }
            }
            return s;
        }
        Status close_stdin() override { return h_->close_stdin(); }
        Status read_lines(int t, std::vector<std::string>& lines, bool& eof) override {
            Status s = h_->read_lines(t, lines, eof);
            auto& q = r_.pending_[h_->pid()];
            while (!q.empty()) {
                lines.push_back(std::move(q.front()));
                q.pop_front();
            }
            return s;
        }
        void take_stderr_lines(std::vector<std::string>& lines, std::vector<proto::OversizedLine>& over) override {
            h_->take_stderr_lines(lines, over);
            if (!said_ && !r_.stderr_line.empty()) lines.push_back(r_.stderr_line);
            said_ = true;
        }
        ProcessExit poll_exit() override { return h_->poll_exit(); }
        Status terminate(bool force) override {
            r_.ended.insert(h_->pid());
            return h_->terminate(force);
        }
        std::int64_t pid() const override { return h_->pid(); }

    private:
        Router& r_;
        std::unique_ptr<ProcessHandle> h_;
        bool said_ = false;
    };

    MockProcessHost inner_;
    std::map<std::int64_t, std::deque<std::string>> pending_;
};

struct Rig {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    Router host;
    std::unique_ptr<DriverSessionManager> mgr;

    std::string home;

    ~Rig() {
        mgr.reset();
        std::error_code ec;
        if (!home.empty()) std::filesystem::remove_all(home, ec);
    }
    Rig() {
        REQUIRE(st::Store::open(mem, "sign-in", st::OpenOptions{}, store).is_ok());
        open();
    }

    void open() {
        REQUIRE(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok());
        mgr->set_wall_wrapper(pass_through_wall);
        // Linked against the library as shipped: a Mock driver starts only for an admin seat, so every AI is admin.
        mgr->set_admin_authority([](const std::string&) { return true; });
        mgr->set_driver_log([](std::string_view) {});
    }

    // The server restarting: the manager goes, and a new one opens over the same store.
    void reopen() {
        mgr->shutdown();
        mgr.reset();
        open();
    }

    void add(const char* id, const char* ai, const char* account, Harness h = Harness::Mock) {
        SessionConfig cfg;
        cfg.session_id = id;
        cfg.ai_name = ai;
        cfg.account = account;
        cfg.harness = h;
        cfg.binary = "/bin/driver";
        cfg.project_dir = "/srv/project";
        // Grok and Antigravity refuse to start without an account home (wall_spec.cpp); a path only, never made.
        // Muse's would be written to (its room), so it has none.
        if (h == Harness::Grok || h == Harness::Antigravity) {
            // Their start writes the account's home: one of this process's own, taken away with the rig.
            home = std::filesystem::absolute("sign-in-home-" + std::to_string(std::random_device{}())).string();
            cfg.account_home = home;
        }
        cfg.include_project_tools = false;
        REQUIRE(mgr->create_or_update_session(cfg).is_ok());
    }

    const SessionSnapshot& s(const char* id) const {
        const SessionSnapshot* snap = mgr->session(id);
        REQUIRE(snap != nullptr);
        return *snap;
    }
    std::int64_t pid(const char* id) const { return mgr->driver_pid(id); }

    void poll(const char* id, std::uint64_t now) {
        for (int i = 0; i < 4; ++i) (void)mgr->poll_session(id, 0, now);
    }

    std::uint64_t person(const char* id, const char* text, std::uint64_t now) {
        std::uint64_t turn = 0;
        REQUIRE(mgr->submit_prompt(id, text, &turn, false, now).is_ok());
        return turn;
    }

    // The driver protocol (the Mock harness speaks it as v1's drivers did), said to one session's driver.
    void say(const char* id, const proto::DriverMessage& m, std::uint64_t now) {
        REQUIRE(pid(id) > 0);
        host.say(pid(id), proto::encode_driver_message(m));
        poll(id, now);
    }
    void error(const char* id, proto::ErrorCode code, std::optional<std::uint64_t> turn, std::uint64_t now) {
        proto::Error e;
        e.cause = code == proto::ErrorCode::NoCredential ? "The named account needs a provider sign-in."
                                                         : "Can't reach the provider, so the login could not be "
                                                           "checked. It is kept.";
        e.code = code;
        e.turn = turn;
        say(id, e, now);
    }
    // v1's driver writes done after the error and then exits; a driver the manager has already ended for the
    // refused login (v2 closes the turn at the error) reads nothing more, so its done is not said.
    void done(const char* id, std::uint64_t turn, proto::Outcome outcome, std::uint64_t now) {
        if (pid(id) <= 0) {
            poll(id, now);
            return;
        }
        proto::Done d;
        d.turn = turn;
        d.outcome = outcome;
        say(id, d, now);
    }

    // ada's session s1 on acct-a: turn 1 ("q-first") open, then no credential for it (v1 protocol rule 11: the
    // error, then done with outcome error). queued: prompts the person queued behind turn 1 before it failed.
    void held(const char* id, std::vector<const char*> queued = {}) {
        REQUIRE(person(id, "q-first", 1000) == 1);
        for (const char* q : queued) REQUIRE(person(id, q, 1001) == 0);
        REQUIRE(s(id).queue.size() == queued.size());
        error(id, proto::ErrorCode::NoCredential, 1, 1100);
        done(id, 1, proto::Outcome::Error, 1200);
    }
};

constexpr const char* kGoOn = "The session was interrupted. Please continue";  // v1 supervisor.h:100

// ---------------------------------------------------------------------------------------------------------------
// The server's side, on the driver protocol (src/server/supervisor.cpp, drivers.cpp, src/sync/hub.cpp at v1.0.80).
// ---------------------------------------------------------------------------------------------------------------

// supervisor.cpp:1428-1442 (no-credential: held_, noCredential_, signInHeld_; "no driver is started again until the
// person's next prompt"); supervisor.cpp:693-696 (activity Down while held). v1 test: supervisor_test.cpp:1653-1668
// (testCredentialAndErrors, "No credential (protocol rule 11)"): the prompt waiting is never written, nextTurn 2.
void hold_on_no_credential() {
    Rig r;
    r.add("s1", "ada", "acct-a");
    r.held("s1", {"q-waits"});
    CHECK(r.s("s1").sign_in_held);
    CHECK(r.mgr->session_activity("s1", 1200) == SessionActivity::Down);
    CHECK(r.s("s1").open_turn == 0);
    CHECK(r.s("s1").next_turn == 2);
    CHECK(r.s("s1").queue.size() == 1 && r.s("s1").queue.front().text == "q-waits");
    CHECK(r.host.wrote("q-waits") == 0);
    CHECK(r.host.wrote("q-first") == 1);
}

// supervisor.cpp:1438-1441 (an idle driver is ended at once, a working one at its turn's done: close(), :2167).
// v1 test: supervisor_test.cpp:1663-1666 (ended(s, o) at the done) and :1670-1679 (no turn open: ended at once).
void held_driver_is_ended() {
    {
        Rig r;
        r.add("s1", "ada", "acct-a");
        REQUIRE(r.person("s1", "q-first", 1000) == 1);
        const std::int64_t pid = r.pid("s1");
        r.error("s1", proto::ErrorCode::NoCredential, 1, 1100);
        r.done("s1", 1, proto::Outcome::Error, 1200);
        CHECK_V1(r.host.ended.count(pid) == 1);
        CHECK(!r.s("s1").driver_alive);
    }
    {
        Rig r;
        r.add("s1", "ada", "acct-a");
        REQUIRE(r.mgr->start_driver("s1").is_ok());
        const std::int64_t pid = r.pid("s1");
        r.error("s1", proto::ErrorCode::NoCredential, std::nullopt, 1100);
        CHECK(r.s("s1").sign_in_held);
        CHECK(r.host.ended.count(pid) == 1);
    }
}

// v1's two branches for the person's prompt on a session whose account is signed out. First the hub: it refuses the
// prompt, "Sign in to <email> (<account>) in nexus before sending a prompt." for a Claude account with an email that
// needs a verified login, and "Sign in to <account> in nexus before sending a prompt." on the AI's primary chat when
// its account signs in through nexus (hub.cpp:2770-2776; needsVerifiedLogin, hub.cpp:3830-3835). Otherwise the prompt
// reaches the supervisor, which lifts the session's hold and starts a driver, which holds again if the login is still
// missing (supervisor.cpp:927-932). This case is the supervisor's branch, which v2 takes for every session while it runs
// no sign-in of its own (sign_in.cpp); the next is the hub's, marked. The account stays signed out: another AI's mail is
// still not taken. v1 test: supervisor_test.cpp:1667 and :1675-1679 (prompt("again") -> Start).
void person_prompt_after_hold_starts_again() {
    Rig r;
    r.add("s1", "ada", "acct-a");
    r.held("s1");
    const std::int64_t held_pid = r.pid("s1");
    const std::size_t spawns = r.host.spawns;
    std::uint64_t turn = 0;
    CHECK_V1(r.mgr->submit_prompt("s1", "q-again", &turn, false, 1300).is_ok());
    CHECK(!r.s("s1").sign_in_held);
    CHECK(r.host.spawns == spawns + 1);
    CHECK(r.host.wrote("q-again") == 1);
    CHECK(turn == 2 && r.s("s1").open_turn == 2);
    // The refused driver does not outlive the hold it was held for: a fresh one took the prompt.
    CHECK(held_pid <= 0 || r.host.ended.count(held_pid) == 1);
    CHECK(r.pid("s1") > 0 && r.pid("s1") != held_pid);
    // The account is still signed out (v1's hub keeps refused_ until the login lands): mail waits with its sender.
    CHECK(r.mgr->account_signed_out("acct-a"));
    CHECK(!r.mgr->submit_prompt("s1", "mail-1", &turn, true, 1310).is_ok());
    CHECK(r.host.wrote("mail-1") == 0);
}

// The hub's branch (hub.cpp:2770-2776, 3830-3835): on the primary chat of an account that signs in through nexus, or
// on a Claude account with an email that needs a verified login, the person's prompt is refused while signed out:
// nothing is written, no driver starts, and the hold stands. The window keeps the draft (docs/accounts.md).
void person_prompt_on_the_held_primary_is_refused() {
    Rig r;
    r.add("s1", "ada", "acct-a");
    r.held("s1");
    const std::size_t spawns = r.host.spawns;
    std::uint64_t turn = 0;
    CHECK_V1(!r.mgr->submit_prompt("s1", "q-refused", &turn, false, 1300).is_ok());
    CHECK(r.host.wrote("q-refused") == 0);
    CHECK(r.host.spawns == spawns);
    CHECK(r.s("s1").open_turn == 0);
    CHECK(r.s("s1").sign_in_held);
}

// hub.cpp:2091-2095 (holdReason: "<ai>'s account <a> is signed out; nexus gives it to <ai> when it is signed in"),
// hub.cpp:1813-1820: another AI's mail to a session held for its login is held ON THE BUS, never handed to the
// supervisor and never refused for good; it is given once the account signs in. v1 test: durable_test.cpp:1944-2030
// (durable_unit_native_bus_held: QUEUED, released oldest first, each once). The driver layer's part: it does not
// take the mail (so the bus keeps it), opens no turn, writes nothing, and takes it once signed in.
void peer_prompt_while_held_is_kept() {
    Rig r;
    r.add("s1", "ada", "acct-a");
    r.held("s1");
    REQUIRE(r.s("s1").queue.empty());
    std::uint64_t turn = 0;
    CHECK(!r.mgr->submit_prompt("s1", "mail-1", &turn, true, 1300).is_ok());
    CHECK(r.s("s1").open_turn == 0);
    CHECK(r.s("s1").queue.empty());
    CHECK(r.host.wrote("mail-1") == 0);
    (void)r.mgr->clear_account_sign_in_hold("acct-a", 1400);
    r.poll("s1", 1400);
    // The bus gives it again once signed in: one turn, written once.
    CHECK(r.mgr->submit_prompt("s1", "mail-1", &turn, true, 1500).is_ok());
    CHECK(r.host.wrote("mail-1") == 1);
    CHECK(r.s("s1").open_turn != 0);
}

// hub.cpp:1900-1912 (deliverNote: busy while holdReason says signed out, so NotNow; the note itself is kept and given
// later, sync/notes.h:10-14, 140-144). v1 has no unit test of a wake while signed out (none found); this states the
// code's rule: the driver layer does not take the wake (its sender keeps it), no turn opens, and the same wake is
// taken once signed in.
void wake_while_held_waits() {
    Rig r;
    r.add("s1", "ada", "acct-a");
    r.held("s1");
    const std::size_t spawns = r.host.spawns;
    CHECK(!r.mgr->send_automated_wake("s1", "wake-1", 1300).is_ok());
    CHECK(r.s("s1").open_turn == 0);
    CHECK(r.host.spawns == spawns);
    CHECK(r.host.wrote("wake-1") == 0);
    CHECK(r.s("s1").sign_in_held);
    // The refused wake leaves the session as the hold left it: down, so nothing starts it but the login (v1: held_,
    // no driver started, supervisor.cpp:1428-1442), and saved that way.
    CHECK_V1(r.s("s1").driver_down);
    (void)r.mgr->clear_account_sign_in_hold("acct-a", 1400);
    r.poll("s1", 1400);
    CHECK(r.mgr->send_automated_wake("s1", "wake-1", 1500).is_ok());
    CHECK(r.host.wrote("wake-1") == 1);
    CHECK(r.s("s1").open_turn != 0);
}

// The hold is the ACCOUNT's: hub.h:1012-1014 (usable(account): refused_ is per account), hub.cpp:2091-2095 (every
// AI whose session is on that account: its bus mail held), hub.cpp:1908 (its wakes NotNow). Another account's AI is
// untouched. v1 tests: durable_test.cpp:1944-2030 ("bo's account w is signed out"), signin_test.cpp:1176-1329.
void setup_two_ais_one_account(Rig& r) {
    r.add("s1", "ada", "acct-a");
    r.add("s2", "bo", "acct-a");
    r.add("s3", "cy", "acct-b");
    REQUIRE(r.mgr->start_driver("s2").is_ok());
    REQUIRE(r.mgr->start_driver("s3").is_ok());
    r.held("s1", {"q-waits"});
    REQUIRE(r.s("s1").sign_in_held);
}

void hold_covers_every_session_on_the_account() {
    Rig r;
    setup_two_ais_one_account(r);
    std::uint64_t turn = 0;
    CHECK_V1(!r.mgr->submit_prompt("s2", "mail-bo", &turn, true, 1300).is_ok());
    CHECK(r.s("s2").open_turn == 0);
    CHECK(r.host.wrote("mail-bo") == 0);
    CHECK(r.s("s2").queue.empty());
    CHECK(!r.mgr->send_automated_wake("s2", "wake-bo", 1300).is_ok());
    CHECK(r.s("s2").open_turn == 0);
    CHECK(r.host.wrote("wake-bo") == 0);
    // acct-b is signed in: cy's mail opens a turn at once.
    CHECK(r.mgr->submit_prompt("s3", "mail-cy", &turn, true, 1300).is_ok());
    CHECK(r.s("s3").open_turn != 0);
    CHECK(r.host.wrote("mail-cy") == 1);
}

// drivers.cpp:1678-1688 (Drivers::signedIn(account): every held session on that account starts again), hub.cpp:
// 2109-2150 (deliverHeld: the held mail released oldest first, each once), supervisor.cpp:2378-2379 (writeNext: one
// waiting prompt per turn). v1 tests: supervisor_test.cpp:649-659 (signedIn -> Start, waiting kept), durable_test.cpp:
// 1944-2030 (released oldest first, each once).
void sign_in_releases_every_session_on_the_account() {
    Rig r;
    setup_two_ais_one_account(r);
    std::uint64_t turn = 0;
    REQUIRE(r.mgr->submit_prompt("s3", "mail-cy", &turn, true, 1300).is_ok());
    const std::uint64_t cy_turn = r.s("s3").open_turn;
    REQUIRE(cy_turn != 0);
    CHECK_V1(!r.mgr->submit_prompt("s2", "mail-bo", &turn, true, 1300).is_ok());
    CHECK(r.host.wrote("mail-bo") == 0);
    (void)r.mgr->clear_account_sign_in_hold("acct-a", 1400);
    r.poll("s1", 1400);
    r.poll("s2", 1400);
    CHECK(!r.s("s1").sign_in_held && !r.s("s2").sign_in_held);
    CHECK(r.host.wrote("q-waits") == 1 && r.s("s1").open_turn != 0);
    // The bus gives bo's mail again: it opens one turn.
    CHECK(r.mgr->submit_prompt("s2", "mail-bo", &turn, true, 1500).is_ok());
    CHECK(r.host.wrote("mail-bo") == 1 && r.s("s2").open_turn != 0);
    CHECK(r.s("s3").open_turn == cy_turn && r.host.wrote("mail-cy") == 1);
}

// supervisor.cpp:961-971 (signedIn: held_ cleared, advance), :2378-2379 (writeNext takes waiting.front(), one per
// turn), :2105-2115 (the cut turn's prompt is never written again). v1 tests: drivers_functional.cpp:2453-2483
// (ais_functional_secret_sign_in: "q" cut, waiting == {"r"}, after sign-in nextTurn == 3), supervisor_test.cpp:649-659.
void exactly_one_waiting_prompt_after_sign_in() {
    Rig r;
    r.add("s1", "ada", "acct-a");
    r.held("s1", {"q-r", "q-s"});
    (void)r.mgr->clear_account_sign_in_hold("acct-a", 1400);
    r.poll("s1", 1400);
    CHECK(r.host.wrote("q-first") == 1);
    CHECK(r.host.wrote("q-r") == 1);
    CHECK(r.host.wrote("q-s") == 0);
    CHECK(r.s("s1").open_turn == 2);
    CHECK(r.s("s1").queue.size() == 1 && r.s("s1").queue.front().text == "q-s");
    r.done("s1", 2, proto::Outcome::Ok, 1500);
    CHECK(r.host.wrote("q-s") == 1);
    CHECK(r.s("s1").open_turn == 3);
    CHECK(r.host.wrote("q-r") == 1 && r.host.wrote("q-first") == 1);
}

// supervisor.cpp:961-971 with nothing waiting and no turn cut: the hold lifts, nothing starts until a prompt.
// v1 test: supervisor_test.cpp:669-677 ("Held with nothing waiting").
void sign_in_with_nothing_waiting_starts_nothing() {
    Rig r;
    r.add("s1", "ada", "acct-a");
    REQUIRE(r.mgr->start_driver("s1").is_ok());
    r.error("s1", proto::ErrorCode::NoCredential, std::nullopt, 1100);
    REQUIRE(r.s("s1").sign_in_held);
    const std::size_t spawns = r.host.spawns;
    const std::size_t writes = r.host.written.size();
    (void)r.mgr->clear_account_sign_in_hold("acct-a", 1400);
    for (std::uint64_t t : {1400ULL, 30000ULL, 120000ULL}) r.poll("s1", t);
    CHECK(!r.s("s1").sign_in_held);
    CHECK(r.s("s1").open_turn == 0);
    CHECK(r.host.spawns == spawns);
    CHECK(r.host.written.size() == writes);
}

// A turn cut by the missing login is owed a recovery (supervisor.cpp:1387 turnErrorRecovers_, :2151-2152 owe), which
// waits for the sign-in and then, nothing else waiting, sends v1's one "go on" prompt (recover, :2679-2702).
// v1 test: supervisor_test.cpp:2921-2934 (testRecover: held and owed; signedIn; tick -> Start with waiting ==
// {kInterruptedPrompt}). The recovery is due at the failure plus the first backoff, 5 s (drivers.h:167,
// recoveryBackoff{5'000, 30'000, 120'000}; owe, supervisor.cpp:2654-2663), and never while held. Here the failure is
// at 1100 ms, so it is due at 6100 ms: a sign-in at 2000 ms sends nothing yet; the timed check sends it once due.
void cut_turn_gets_one_go_on_after_sign_in() {
    Rig r;
    r.add("s1", "ada", "acct-a");
    r.held("s1");
    CHECK(r.host.wrote(kGoOn) == 0);
    r.poll("s1", 9000);  // due, but held: nothing
    CHECK(r.host.wrote(kGoOn) == 0);
    (void)r.mgr->clear_account_sign_in_hold("acct-a", 2000);
    r.poll("s1", 2000);
    CHECK(r.host.wrote(kGoOn) == 0);
    r.poll("s1", 6099);
    CHECK(r.host.wrote(kGoOn) == 0);
    for (std::uint64_t t : {6100ULL, 10000ULL, 62000ULL}) r.poll("s1", t);
    CHECK_V1(r.host.wrote(kGoOn) == 1);
    CHECK(r.s("s1").open_turn != 0);
}

// v1 clears the login hold on cold start but keeps the interrupted work in
// DriverState::working. Recover that work once even if the server cuts again.
void cold_start_keeps_a_turn_cut_by_login_refusal() {
    Rig r;
    r.add("s1", "ada", "acct-a");
    r.held("s1");
    REQUIRE(r.s("s1").sign_in_held && r.s("s1").open_turn == 0);
    REQUIRE(r.mgr->owes_go_on("s1") && r.host.wrote(kGoOn) == 0);

    for (int cut = 0; cut < 2; ++cut) {
        r.mem.kill();
        r.mgr.reset();
        r.store.reset();
        r.mem.clean_reboot();
        REQUIRE(st::Store::open(r.mem, "sign-in", st::OpenOptions{}, r.store).is_ok());
        r.open();
        CHECK(!r.s("s1").sign_in_held);
    }

    (void)r.mgr->clear_account_sign_in_hold("acct-a", 2000);
    r.poll("s1", 62000);
    CHECK(r.host.wrote(kGoOn) == 1 && r.s("s1").open_turn == 2);
    r.done("s1", 2, proto::Outcome::Ok, 63000);
    r.poll("s1", 120000);
    CHECK(r.host.wrote(kGoOn) == 1 && r.s("s1").open_turn == 0);
}

// Signing back in may clear an account hold. It must not resume a turn
// cancelled by /stop, even if a sibling tab has already lifted that stop.
void stop_cancels_pending_login_recovery() {
    Rig r;
    r.add("s1", "ada", "acct-a");
    r.held("s1");
    REQUIRE(r.mgr->owes_go_on("s1"));
    REQUIRE(r.mgr->blank_slate("s1").is_ok());
    REQUIRE(r.mgr->end_stop_by_person("s1", 1300).is_ok());
    CHECK(r.s("s1").sign_in_held);
    (void)r.mgr->clear_account_sign_in_hold("acct-a", 2000);
    r.poll("s1", 6100);
    r.poll("s1", 62000);
    CHECK(r.host.wrote(kGoOn) == 0 && r.s("s1").next_turn == 2);
    CHECK(!r.mgr->owes_go_on("s1") && !r.s("s1").sign_in_held);
}

void late_login_failure_does_not_revive_stopped_turn() {
    for (auto code : {proto::ErrorCode::NoCredential, proto::ErrorCode::Unreachable}) {
        Rig r;
        r.add("s1", "ada", "acct-a");
        REQUIRE(r.person("s1", "cancel me", 1000) == 1);
        REQUIRE(r.mgr->blank_slate("s1").is_ok());
        REQUIRE(r.mgr->end_stop_by_person("s1", 1050).is_ok());
        r.error("s1", code, 1, 1100);
        r.done("s1", 1, proto::Outcome::Error, 1200);
        if (code == proto::ErrorCode::NoCredential) {
            CHECK(r.s("s1").sign_in_held);
            (void)r.mgr->clear_account_sign_in_hold("acct-a", 2000);
        } else {
            CHECK(r.mgr->login_reach_state("s1") == "cut");
        }
        r.poll("s1", 6100);
        r.poll("s1", 62000);
        CHECK(r.host.wrote(kGoOn) == 0 && r.s("s1").next_turn == 2);
        CHECK(!r.mgr->owes_go_on("s1") && r.mgr->login_reach_state("s1") == "ok");
    }
}

// supervisor.cpp:2451-2452 (a turn opening for anything else settles what was owed, so the "go on" is dropped).
// v1 test: supervisor_test.cpp:2911-2914 (the person's prompt while a recovery is owed settles it: !owed).
void waiting_prompt_settles_the_go_on() {
    Rig r;
    r.add("s1", "ada", "acct-a");
    r.held("s1", {"q-r"});
    (void)r.mgr->clear_account_sign_in_hold("acct-a", 2000);
    r.poll("s1", 2000);
    REQUIRE(r.s("s1").open_turn == 2);
    r.done("s1", 2, proto::Outcome::Ok, 3000);
    for (std::uint64_t t : {10000ULL, 62000ULL, 200000ULL}) r.poll("s1", t);
    CHECK(r.host.wrote("q-r") == 1);
    CHECK(r.host.wrote(kGoOn) == 0);
    CHECK(r.s("s1").open_turn == 0);
}

// hub.h:1415 (refused_ is cleared only by a sign-in, a driver reporting a subscription credential, or the login
// changing on a reload: hub.cpp:3793-3797, supervisor.cpp:1323): another session's output on the same account never
// lifts the account's hold. Audit fable-whole M17 / drivers L10. v1: durable_test.cpp:1944-2030 (held until signed in).
void output_never_lifts_the_account_hold() {
    Rig r;
    r.add("s1", "ada", "acct-a");
    r.add("s2", "bo", "acct-a");
    REQUIRE(r.person("s2", "bo-work", 900) == 1);
    r.held("s1");
    REQUIRE(r.s("s1").sign_in_held);
    proto::Text text;
    text.turn = 1;
    text.delta = "bo's answer";
    r.say("s2", text, 1300);
    r.done("s2", 1, proto::Outcome::Ok, 1400);
    REQUIRE(r.s("s2").open_turn == 0);
    std::uint64_t turn = 0;
    CHECK_V1(!r.mgr->submit_prompt("s2", "mail-bo-2", &turn, true, 1500).is_ok());
    CHECK(r.s("s2").open_turn == 0);
    CHECK(r.host.wrote("mail-bo-2") == 0);
    CHECK(r.s("s1").sign_in_held);
}

// hub.h:1415 ("refused for auth in this run ... never read from disk"), hub.h:1005-1010 (an account whose state is
// unknown after a restart counts as signed in), Supervisor.tla Restarted (:707-708 clears the hold). v1 test:
// signin_test.cpp:1336 (signin_unit_hub_restart_no_card).
void restart_forgets_the_hold() {
    Rig r;
    r.add("s1", "ada", "acct-a");
    r.held("s1", {"q-waits"});
    REQUIRE(r.s("s1").sign_in_held);
    r.reopen();
    CHECK_V1(!r.s("s1").sign_in_held);
    std::uint64_t turn = 0;
    CHECK(r.mgr->submit_prompt("s1", "after-restart", &turn, false, 5000).is_ok());
    r.poll("s1", 5000);
    CHECK(r.host.wrote("q-waits") + r.host.wrote("after-restart") >= 1);
}

// v1's sign-in lifts the supervisor's whole hold, the credits hold with it (Supervisor::signedIn clears held_,
// creditsHold_ and signInHeld_, supervisor.cpp:961-971): a session that ran out of credits and then lost its login
// is not left down by the sign-in, and the person's next prompt goes (a person's prompt is never refused for credits,
// supervisor.cpp:927-932). v1 test: supervisor_test.cpp:649-659 (signedIn lifts held_ and starts).
void sign_in_while_out_of_credits_is_not_down() {
    Rig r;
    r.add("s1", "ada", "acct-a");
    REQUIRE(r.person("s1", "q-first", 1000) == 1);
    r.error("s1", proto::ErrorCode::UsageLimit, 1, 1100);
    REQUIRE(r.s("s1").credits.out());
    r.error("s1", proto::ErrorCode::NoCredential, std::nullopt, 1200);
    REQUIRE(r.s("s1").sign_in_held);
    (void)r.mgr->clear_account_sign_in_hold("acct-a", 1300);
    CHECK(!r.s("s1").sign_in_held);
    CHECK(!r.s("s1").driver_down);
    std::uint64_t turn = 0;
    CHECK(r.mgr->submit_prompt("s1", "q-after", &turn, false, 1400).is_ok());
    CHECK(r.host.wrote("q-first") == 2);   // what the limit cut goes first (28 December 2026), "q-after" behind it
}

// supervisor.cpp:999-1003 (adminStartable never past a sign-in hold), drivers.cpp:2984-2995 (refused: "needs a
// sign-in, which only the person can give"). v1 tests: supervisor_test.cpp:543-647 (adminStart does nothing),
// Supervisor.tla AdminNeverPastSignIn.
void admin_start_never_passes_a_sign_in_hold() {
    Rig r;
    r.add("s1", "ada", "acct-a");
    r.held("s1", {"q-waits"});
    const std::size_t spawns = r.host.spawns;
    CHECK(!r.mgr->admin_start("s1", true, 1300).is_ok());
    CHECK(r.s("s1").sign_in_held);
    CHECK(r.host.spawns == spawns);
    CHECK(r.host.wrote("q-waits") == 0);
}

// The driver that refused was started with the old login, so no turn opens on it once the login lands: v1 ends it at
// the refusal and starts a fresh one (supervisor.cpp:1428-1442, 961-971). The waiting prompts keep their order.
void sign_in_opens_its_turn_on_a_fresh_driver() {
    Rig r;
    r.add("s1", "ada", "acct-a");
    r.held("s1", {"q-r", "q-s"});
    const std::int64_t refused = r.pid("s1");
    REQUIRE(refused > 0);
    (void)r.mgr->clear_account_sign_in_hold("acct-a", 1400);
    CHECK(r.host.ended.count(refused) == 1);
    CHECK(r.pid("s1") > 0 && r.pid("s1") != refused);
    CHECK(r.host.wrote("q-r", r.pid("s1")) == 1 && r.host.wrote("q-r", refused) == 0);
    CHECK(r.s("s1").queue.size() == 1 && r.s("s1").queue.front().text == "q-s");
    // The fresh one is kept: the next turn opens on it.
    const std::int64_t fresh = r.pid("s1");
    r.done("s1", 2, proto::Outcome::Ok, 1500);
    CHECK(r.pid("s1") == fresh && r.host.wrote("q-s", fresh) == 1);
}

// The person's prompt starts a fresh driver on a signed-out account; a turn it answers proves the login, and the
// account is signed in for every session on it. v1: the fresh driver reports its login (supervisor.cpp:1323), and
// Hub::reportSignedIn clears refused_ (hub.cpp:4111-4122). A failed turn proves nothing.
void a_fresh_drivers_answered_turn_signs_the_account_in() {
    Rig r;
    r.add("s1", "ada", "acct-a");
    r.add("s2", "bo", "acct-a");
    r.held("s1");
    REQUIRE(r.person("s2", "bo-first", 1210) == 1);
    r.error("s2", proto::ErrorCode::NoCredential, 1, 1220);
    REQUIRE(r.s("s2").sign_in_held);
    std::uint64_t turn = 0;
    REQUIRE(r.mgr->submit_prompt("s1", "q-again", &turn, false, 1300).is_ok() && turn == 2);
    r.done("s1", 2, proto::Outcome::Error, 1400);
    CHECK(r.mgr->account_signed_out("acct-a"));
    REQUIRE(r.mgr->submit_prompt("s1", "q-more", &turn, false, 1500).is_ok() && turn == 3);
    CHECK(r.mgr->account_signed_out("acct-a"));
    r.done("s1", 3, proto::Outcome::Ok, 1600);
    CHECK(!r.mgr->account_signed_out("acct-a"));
    CHECK(!r.s("s2").sign_in_held);
    CHECK(r.mgr->submit_prompt("s1", "mail-1", &turn, true, 1700).is_ok());
    CHECK(r.host.wrote("mail-1") == 1);
}

// The same proof after /restart, which lifts the session's hold and starts a driver at once, and from a sibling session
// whose first driver starts after the refusal: whichever session the person goes on in, the account comes back.
void any_driver_started_after_the_refusal_proves_the_login() {
    {
        Rig r;
        r.add("s1", "ada", "acct-a");
        r.held("s1");
        std::string said;
        REQUIRE(r.mgr->restart_driver("s1", 1300, &said).is_ok());
        CHECK(!r.s("s1").sign_in_held && r.mgr->account_signed_out("acct-a"));
        const std::uint64_t turn = r.person("s1", "q-again", 1400);
        r.done("s1", turn, proto::Outcome::Ok, 1500);
        CHECK(!r.mgr->account_signed_out("acct-a"));
    }
    {
        Rig r;
        r.add("s1", "ada", "acct-a");
        r.add("s2", "bo", "acct-a");
        r.held("s1");
        const std::uint64_t turn = r.person("s2", "bo-first", 1300);
        r.done("s2", turn, proto::Outcome::Ok, 1400);
        CHECK(!r.mgr->account_signed_out("acct-a") && !r.s("s1").sign_in_held);
    }
}

// /clear in between starts a new driver too, and its answer proves the login like any other.
void a_clear_in_between_loses_no_proof() {
    Rig r;
    r.add("s1", "ada", "acct-a");
    r.held("s1");
    const std::uint64_t cut = r.person("s1", "q-again", 1300);
    r.done("s1", cut, proto::Outcome::Error, 1400);
    REQUIRE(r.mgr->clear_session_context("s1").is_ok());
    REQUIRE(r.mgr->account_signed_out("acct-a"));
    const std::uint64_t turn = r.person("s1", "q-fresh", 1500);
    r.done("s1", turn, proto::Outcome::Ok, 1600);
    CHECK(!r.mgr->account_signed_out("acct-a"));
}

// A turn the harness answered by itself (a slash command of its own: no output tokens) never reached the provider, so
// it proves nothing; one with output tokens does.
void a_turn_with_no_model_answer_proves_nothing() {
    Rig r;
    r.add("s1", "ada", "acct-a");
    r.held("s1");
    proto::Done d;
    d.outcome = proto::Outcome::Ok;
    d.usage = proto::Usage{};
    d.usage->output = 0;
    d.turn = r.person("s1", "/cost", 1300);
    r.say("s1", d, 1400);
    CHECK(r.s("s1").open_turn == 0 && r.mgr->account_signed_out("acct-a"));
    d.turn = r.person("s1", "q-again", 1500);
    d.usage->output = 7;
    r.say("s1", d, 1600);
    CHECK(!r.mgr->account_signed_out("acct-a"));
}

// A sibling's driver older than the refusal holds the old login too: once the account is back, its next turn opens on a
// fresh one, so it does not sign the account out again. One with sub-agents running is left alone.
void a_siblings_old_driver_is_replaced_too() {
    Rig r;
    r.add("s1", "ada", "acct-a");
    r.add("s2", "bo", "acct-a");
    r.add("s3", "cy", "acct-a");
    REQUIRE(r.mgr->start_driver("s2").is_ok() && r.mgr->start_driver("s3").is_ok());
    const std::int64_t old2 = r.pid("s2"), old3 = r.pid("s3");
    proto::ChildAgents kids;
    kids.count = 1;
    kids.labels = {"work"};
    r.say("s3", kids, 900);
    REQUIRE(r.s("s3").child_count == 1);
    r.held("s1");
    (void)r.mgr->clear_account_sign_in_hold("acct-a", 1400);
    std::uint64_t turn = 0;
    CHECK(r.mgr->submit_prompt("s2", "mail-bo", &turn, true, 1500).is_ok());
    CHECK(r.host.ended.count(old2) == 1 && r.host.wrote("mail-bo", old2) == 0 && r.host.wrote("mail-bo") == 1);
    CHECK(r.mgr->submit_prompt("s3", "mail-cy", &turn, true, 1500).is_ok());
    CHECK(r.pid("s3") == old3 && r.host.wrote("mail-cy", old3) == 1);
}

// The old driver replaced as its turn ends: what it wrote after that turn's done is not read as the fresh one's.
void the_replaced_drivers_last_lines_are_dropped() {
    Rig r;
    r.add("s1", "ada", "acct-a");
    r.add("s2", "bo", "acct-a");
    REQUIRE(r.person("s2", "bo-first", 900) == 1);
    REQUIRE(r.person("s2", "bo-second", 901) == 0);
    const std::int64_t old = r.pid("s2");
    r.held("s1");
    proto::Done d;
    d.outcome = proto::Outcome::Ok;
    d.turn = 1;
    r.host.say(old, proto::encode_driver_message(d));
    d.turn = 2;
    r.host.say(old, proto::encode_driver_message(d));
    r.poll("s2", 1300);
    CHECK(r.pid("s2") != old && r.host.ended.count(old) == 1);
    CHECK(r.host.wrote("bo-second", r.pid("s2")) == 1);
    CHECK(r.s("s2").open_turn == 2 && r.mgr->account_signed_out("acct-a"));
}

// v1.0.80 has no /signin. A "/" line that is no command is a prompt (client/window.star:252-258; the server's
// command rows, server/conversation.star:157-158, do not name it), so "/signin" on the held session goes as the
// person's prompt does. v1's sign-in is a SignInClaim from the card, /account <email> or `nexus-server config sign-in`
// (hub.cpp:4589-4648, 4243-4279), and the hold lifts only when the login lands (hub.cpp:5103-5115 and 4341-4409,
// then drivers.cpp:1678-1688). So no command lifts the hold either: v2's own /signin command must not.
void signin_command_does_not_lift_the_hold() {
    Rig r;
    r.add("s1", "ada", "acct-a");
    r.held("s1", {"q-waits"});
    std::string notice;
    (void)r.mgr->submit_user_command("s1", "/signin", &notice);
    CHECK_V1(r.s("s1").sign_in_held);
    CHECK(r.s("s1").open_turn == 0);
    CHECK(r.host.wrote("q-waits") == 0);
}

// supervisor.cpp:1422-1427 (unreachable: never signed out, never held; a harness failure owed a recovery).
// v1 tests: supervisor_test.cpp:3005-3011 (_unreachable), drivers/rpc/test_driver.py:1199 (the login is kept and the
// next turn is ok).
void unreachable_is_not_a_hold() {
    Rig r;
    r.add("s1", "ada", "acct-a");
    REQUIRE(r.person("s1", "q-first", 1000) == 1);
    const std::size_t spawns = r.host.spawns;
    r.error("s1", proto::ErrorCode::Unreachable, 1, 1100);
    r.done("s1", 1, proto::Outcome::Error, 1200);
    CHECK(!r.s("s1").sign_in_held);
    std::uint64_t turn = 0;
    CHECK(r.mgr->submit_prompt("s1", "q-next", &turn, false, 1300).is_ok());
    CHECK(r.host.wrote("q-next") == 1);
    CHECK(r.host.spawns == spawns);
}

// ---------------------------------------------------------------------------------------------------------------
// Each provider's failed login (drivers/claude/src and drivers/rpc/nexus_rpc at v1.0.80), through the vendor CLI's
// own lines.
// ---------------------------------------------------------------------------------------------------------------

std::string claude_assistant_error(std::string_view error, std::string_view said) {
    JsonValue::Object block;
    block["type"] = "text";
    block["text"] = std::string(said);
    JsonValue::Array content;
    content.push_back(JsonValue(std::move(block)));
    JsonValue::Object message;
    message["id"] = "m1";
    message["type"] = "message";
    message["role"] = "assistant";
    message["content"] = JsonValue(std::move(content));
    JsonValue::Object doc;
    doc["type"] = "assistant";
    doc["message"] = JsonValue(std::move(message));
    doc["session_id"] = "vend-1";
    doc["error"] = std::string(error);
    return JsonValue(std::move(doc)).dump();
}

std::string claude_result_error(std::string_view said) {
    JsonValue::Object doc;
    doc["type"] = "result";
    doc["subtype"] = "success";
    doc["is_error"] = true;
    doc["result"] = std::string(said);
    doc["session_id"] = "vend-1";
    return JsonValue(std::move(doc)).dump();
}

// One Claude turn the CLI answers with the SDK's typed error and its words, then the error result.
void claude_turn_fails(Rig& r, std::string_view error, std::string_view said) {
    r.add("c1", "ada", "acct-a", Harness::Claude);
    REQUIRE(r.person("c1", "hi", 1000) == 1);
    REQUIRE(r.pid("c1") > 0);
    r.host.say(r.pid("c1"), claude_assistant_error(error, said));
    r.host.say(r.pid("c1"), claude_result_error(said));
    r.poll("c1", 1100);
}

// driver.ts:2714-2723 (authentication_failed with no network words: no-credential), :2519-2521 and :1497-1509
// (refuseCredential: error, done error, exit). v1 test: driver.test.ts:997.
void claude_authentication_failed() {
    Rig r;
    claude_turn_fails(r, "authentication_failed", "Not logged in");
    CHECK_V1(r.s("c1").sign_in_held);
}

// driver.ts:2725-2730 (oauth_org_not_allowed, account_on_hold, verification_required, billing_error: always
// no-credential). v1 has no unit case for these four (searched driver.test.ts); this states the switch.
void claude_account_refusals() {
    for (const char* code : {"oauth_org_not_allowed", "account_on_hold", "verification_required", "billing_error"}) {
        Rig r;
        claude_turn_fails(r, code, "This organization cannot use Claude Code.");
        CHECK_V1(r.s("c1").sign_in_held);
    }
}

// driver.ts:2717-2720 with reach.ts:8-16 (network words: unreachable, the login kept, the driver goes on).
// v1 tests: driver.test.ts:1010, drivers/rpc/test_reach.py Signs.test_network_words_are_signs (the same table).
void claude_auth_failed_without_network_is_unreachable() {
    for (const char* said : {"OAuth token refresh failed: getaddrinfo ENOTFOUND console.anthropic.com",
                             "token validation failed due to network error (token may still be valid)",
                             "connect ECONNREFUSED 1.2.3.4:443",
                             "dial tcp: connect: network is unreachable",
                             "dial tcp 1.2.3.4:443: i/o timeout"}) {
        Rig r;
        claude_turn_fails(r, "authentication_failed", said);
        CHECK(!r.s("c1").sign_in_held);
        const std::size_t spawns = r.host.spawns;
        std::uint64_t turn = 0;
        CHECK(r.mgr->submit_prompt("c1", "q-next", &turn, false, 1300).is_ok());
        CHECK(r.host.wrote("q-next") == 1);
        CHECK(r.host.spawns == spawns);
    }
}

// driver.ts:2731-2749 (rate_limit and overloaded: usage-limit, model-limit or rate-limit, never no-credential).
// v1 tests: driver.test.ts:830, 851, 863, 888.
void claude_limits_are_not_sign_in() {
    const std::pair<const char*, const char*> cases[] = {
        {"rate_limit", "You've hit your weekly limit \xc2\xb7 resets Nov 14 at 4am"},
        {"rate_limit", "Fable limit reached"},
        {"rate_limit", "Too many requests"},
        {"rate_limit", "You're out of usage credits. Switch to another model to continue."},
        {"server_error", "Overloaded"},
    };
    for (const auto& [code, said] : cases) {
        Rig r;
        claude_turn_fails(r, code, said);
        CHECK(!r.s("c1").sign_in_held);
    }
}

std::string rpc_result(std::uint64_t id, std::string_view result_json) {
    return "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) + ",\"result\":" + std::string(result_json) + "}";
}
std::string rpc_error(std::uint64_t id, std::int64_t code, std::string_view message, std::string_view data_json = {}) {
    JsonValue::Object err;
    err["code"] = code;
    err["message"] = std::string(message);
    std::string line = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) + ",\"error\":";
    std::string body = JsonValue(std::move(err)).dump();
    if (!data_json.empty()) body = body.substr(0, body.size() - 1) + ",\"data\":" + std::string(data_json) + "}";
    return line + body + "}";
}

const char* harness_label(Harness h) {
    switch (h) {
        case Harness::Grok: return "grok";
        case Harness::Antigravity: return "antigravity";
        case Harness::Muse: return "muse";
        case Harness::Codex: return "codex";
        case Harness::Claude: return "claude";
        case Harness::Mock: return "mock";
    }
    return "?";
}

bool is_open(Harness h, const std::string& method) {
    if (h == Harness::Muse) return method == "session/start" || method == "session/resume";
    if (h == Harness::Codex) return method == "thread/start" || method == "thread/resume";
    return method == "session/new" || method == "session/load";
}

// The answers a signed-in CLI gives, unless the case's own answer replaces one: answers[method] is the line's body
// as a function of the request id (empty: no answer).
using Answers = std::map<std::string, std::function<std::string(std::uint64_t)>>;

void rpc_answers(Rig& r, Harness h, Answers answers) {
    r.host.respond = [h, answers](const std::string& method, std::uint64_t id) -> std::vector<std::string> {
        if (auto it = answers.find(method); it != answers.end()) {
            std::string line = it->second(id);
            // One answer, and what follows it in the same read, a line each.
            std::vector<std::string> out;
            for (std::size_t at = 0; at < line.size();) {
                const std::size_t end = std::min(line.find('\n', at), line.size());
                out.push_back(line.substr(at, end - at));
                at = end + 1;
            }
            return out;
        }
        if (method == "initialize") {
            if (h == Harness::Codex || h == Harness::Muse) return {rpc_result(id, R"({"userAgent":"fixture"})")};
            return {rpc_result(id, R"({"protocolVersion":1,"authMethods":[]})")};
        }
        if (is_open(h, method)) {
            if (h == Harness::Codex) return {rpc_result(id, R"({"thread":{"id":"th-1"}})")};
            return {rpc_result(id, R"({"sessionId":"vend-1"})")};
        }
        if (method == "account/read") {
            if (h == Harness::Codex)
                return {rpc_result(id, R"({"account":{"type":"chatgpt","email":"person@example.com","planType":"plus"}})")};
            if (h == Harness::Muse) return {rpc_result(id, R"({"state":"accountLogin","credentialRequired":true})")};
        }
        if (method == "usage/refresh") return {rpc_result(id, R"({"subscriptionActive":true,"tierName":"Fixture"})")};
        if (method == "_x.ai/billing") return {rpc_result(id, R"({"subscription_tier":"SuperGrok","on_demand_enabled":false})")};
        // What is left of Muse's start (muse_boot.h).
        if (method == "view/subscribe" || method == "session/setApprovalMode") return {rpc_result(id, "{}")};
        if (method == "subagent/list") return {rpc_result(id, R"({"subagents":[]})")};
        return {};
    };
}

void rpc_turn(Rig& r, Harness h, Answers answers) {
    rpc_answers(r, h, std::move(answers));
    r.add("v1", "ada", "acct-a", h);
    std::uint64_t turn = 0;
    const Status submitted = r.mgr->submit_prompt("v1", "hi", &turn, false, 1000);
    if (!submitted.is_ok()) std::fprintf(stderr, "%s: %s\n", harness_label(h), submitted.message().c_str());
    REQUIRE(submitted.is_ok());
    for (std::uint64_t t = 1001; t <= 1010; ++t) r.poll("v1", t);
    // The rig reached the harness: initialize and the session's open request were written, so a case can never pass
    // on a session that was never opened.
    REQUIRE(r.host.wrote("\"initialize\"") >= 1);
    // (Codex opens its thread after initialize; v1 reads its account first, so either counts.)
    if (h == Harness::Codex) {
        REQUIRE(r.host.wrote("\"thread/start\"") + r.host.wrote("\"account/read\"") >= 1);
    } else {
        // (Muse's account is read before its open too.)
        REQUIRE(r.host.wrote(h == Harness::Muse ? "\"account/read\"" : "\"session/new\"") >= 1);
    }
}

// The prompt's own request reached the harness (session/prompt for Grok and Antigravity, turn/start for Codex and
// Muse): a positive control whose session opened is a turn that really went. (Where the open itself is refused, v1
// sends no prompt, so those controls do not ask for one.)
bool prompt_written(Rig& r, Harness h) {
    return r.host.wrote(h == Harness::Grok || h == Harness::Antigravity ? "\"session/prompt\"" : "\"turn/start\"") >= 1;
}

Answers open_answered_by(Harness h, std::string body_of_error_or_result, bool is_error) {
    Answers a;
    const char* methods[] = {"session/new", "session/load", "session/start", "thread/start", "thread/resume"};
    for (const char* m : methods) {
        if (!is_open(h, m)) continue;
        a[m] = [body_of_error_or_result, is_error](std::uint64_t id) {
            return is_error ? "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) + ",\"error\":" +
                                  body_of_error_or_result + "}"
                            : rpc_result(id, body_of_error_or_result);
        };
    }
    return a;
}

std::string error_body(std::int64_t code, std::string_view message, std::string_view data_json = {}) {
    const std::string line = rpc_error(0, code, message, data_json);
    const std::string key = "\"error\":";
    const auto at = line.find(key);
    return line.substr(at + key.size(), line.size() - (at + key.size()) - 1);
}

// driver.py:540-582 (_call: an error reply to authenticate, account/read, _x.ai/billing, usage/refresh, session/new,
// session/load, session/start or session/resume, with code -32000 or -32001 and the message, lowered and stripped of
// ". ", one of seven words, is no-credential, revoked). v1 tests: drivers/rpc/test_driver.py:1222
// (test_authentication_required_with_the_network_up_is_a_lost_login, "Authentication required"); the other six words
// are in the code's set and in no v1 test (searched), so they are stated here from driver.py:556-558.
void rpc_session_refusal(Harness h) {
    for (const char* words : {"Authentication required", "Authentication required.", "auth required", "Unauthorized",
                              "invalid token", "invalid_grant", "Not authenticated", "not logged in."}) {
        for (std::int64_t code : {-32000, -32001}) {
            Rig r;
            rpc_turn(r, h, open_answered_by(h, error_body(code, words), true));
            if (!r.s("v1").sign_in_held) {
                std::fprintf(stderr, "%s: %lld %s\n", harness_label(h), static_cast<long long>(code), words);
            }
            CHECK_V1(r.s("v1").sign_in_held);
        }
    }
}
void rpc_session_refusal_grok() { rpc_session_refusal(Harness::Grok); }
void rpc_session_refusal_antigravity() { rpc_session_refusal(Harness::Antigravity); }
void rpc_session_refusal_muse() { rpc_session_refusal(Harness::Muse); }

// driver.py:553-558 (the method, the code AND the exact words: anything else is a harness failure and the receipt is
// kept). v1 tests: test_driver.py:1394 (test_temporary_provider_failure_keeps_enrollment, "auth server timed out").
void rpc_refusal_other_words_is_not_sign_in() {
    for (Harness h : {Harness::Grok, Harness::Antigravity, Harness::Muse}) {
        for (const auto& [code, words] : std::vector<std::pair<std::int64_t, const char*>>{
                 {-32000, "auth server timed out"},
                 {-32603, "Authentication required"},
                 {-32000, "Authentication required for this model"}}) {
            Rig r;
            rpc_turn(r, h, open_answered_by(h, error_body(code, words), true));
            CHECK(!r.s("v1").sign_in_held);
        }
    }
}

// driver.py:553-554 (turn/start and session/prompt are not in the method list: an auth error mid-prompt is a harness
// failure, never a sign-in); backends.py:169-195 (turn_quota drops 401/403). v1: test_reject_credentials's
// counterpart, test_driver.py:1404 (the receipt always kept on a turn failure).
void rpc_prompt_refusal_is_not_sign_in() {
    for (Harness h : {Harness::Grok, Harness::Antigravity, Harness::Muse}) {
        Rig r;
        Answers a;
        for (const char* m : {"session/prompt", "turn/start"}) {
            a[m] = [](std::uint64_t id) { return rpc_error(id, -32000, "Authentication required"); };
        }
        rpc_turn(r, h, a);
        CHECK(prompt_written(r, h));
        CHECK(!r.s("v1").sign_in_held);
    }
}

// reach.py:41-50 and :172-189 (an ambiguous refusal whose own text or data says the network failed is unreachable:
// the login is kept). v1 test: drivers/rpc/test_reach.py RefusalCut.test_the_refusals_data_is_read. (v1 also reads
// the harness's stderr tail, its own log and a probe of the sign-in host; those need row 2.12's stderr capture and
// a network call, so they are not stated here.)
void rpc_refusal_without_network_is_unreachable() {
    for (Harness h : {Harness::Grok, Harness::Antigravity, Harness::Muse}) {
        Rig r;
        rpc_turn(r, h, open_answered_by(h, error_body(-32000, "Authentication required",
                                                      R"({"cause":"dial tcp: lookup auth.x.ai: no such host"})"),
                                        true));
        CHECK(!r.s("v1").sign_in_held);
    }
}

// What the manager asked of the network, answered by the test.
struct Reach {
    std::vector<std::uint64_t> asked;
    void on(Rig& r) {
        r.mgr->set_login_reach([this](const SessionConfig&, std::uint64_t check, std::uint64_t) {
            asked.push_back(check);
            return true;
        });
    }
};

constexpr Harness kRpcLogins[] = {Harness::Grok, Harness::Antigravity, Harness::Muse};

// reach.py cut's probe (:163-189), test_reach.py: with the provider's host answering, the refusal stands as a lost login;
// not before.
void rpc_refusal_is_believed_once_the_provider_answers() {
    for (Harness h : kRpcLogins) {
        Rig r;
        Reach net;
        net.on(r);
        rpc_turn(r, h, open_answered_by(h, error_body(-32000, "Authentication required"), true));
        CHECK(net.asked.size() == 1);
        CHECK(!r.s("v1").sign_in_held && !r.mgr->account_signed_out("acct-a") && !r.s("v1").last_turn_errored);
        CHECK(r.mgr->login_reach_answer("v1", 999, "", 1500).is_ok());  // another question's answer
        CHECK(!r.s("v1").sign_in_held);
        CHECK(r.mgr->login_reach_answer("v1", net.asked[0], "", 1500).is_ok());
        CHECK(r.s("v1").sign_in_held && r.mgr->account_signed_out("acct-a"));
        CHECK(r.s("v1").last_error_message.find("Authentication required") != std::string::npos);
    }
}

// The person chose another account while the turn that was refused still ran: what the network says of the old login is
// nothing to the new one, and neither is the go on the refusal owed.
void a_late_answer_is_not_the_new_accounts() {
    for (Harness h : kRpcLogins) {
        Rig r;
        Reach net;
        net.on(r);
        rpc_turn(r, h, open_answered_by(h, error_body(-32000, "Authentication required"), true));
        CHECK(net.asked.size() == 1);
        const auto was = r.s("v1").config;
        DriverSessionManager::AccountChange change;
        change.next = {"acct-b", h, was.binary, was.account_home, {}, {}, was.limited, was.api_billed};
        CHECK(r.mgr->set_account("v1", std::move(change), 1400).is_ok());
        CHECK(r.s("v1").config.account == "acct-b");
        CHECK(r.mgr->login_reach_state("v1") == "ok");
        CHECK(r.mgr->login_reach_answer("v1", net.asked[0], "", 1500).is_ok());
        CHECK(!r.s("v1").sign_in_held && !r.mgr->account_signed_out("acct-b") && !r.mgr->account_signed_out("acct-a"));
        for (std::uint64_t now = 2000; now < 60'000; now += 5000) (void)r.mgr->poll_session("v1", 0, now);
        CHECK(r.host.wrote("The session was interrupted") == 0);
    }
}

// Supervisor::owe and recover (supervisor.cpp:2654-2702): the login is kept, nobody is signed out, another AI's message
// waits, and once the provider answers the cut turn goes on with nobody typing.
void rpc_refusal_the_network_explains_is_tried_again() {
    for (Harness h : kRpcLogins) {
        Rig r;
        Reach net;
        net.on(r);
        rpc_turn(r, h, open_answered_by(h, error_body(-32000, "Authentication required"), true));
        CHECK(net.asked.size() == 1);
        CHECK(r.mgr->login_reach_answer("v1", net.asked[0], "no DNS answer", 2000).is_ok());
        CHECK(!r.s("v1").sign_in_held && !r.mgr->account_signed_out("acct-a"));
        CHECK(r.s("v1").last_error_code == "unreachable");
        CHECK(r.s("v1").last_error_message.find("Can't reach ") == 0 &&
              r.s("v1").last_error_message.find("no DNS answer") != std::string::npos);
        const std::size_t spawns = r.host.spawns;
        CHECK(r.mgr->submit_prompt("v1", "q-mail", nullptr, true, 2100).is_ok());
        r.poll("v1", 6900);
        CHECK(net.asked.size() == 1 && r.host.spawns == spawns);
        r.poll("v1", 7000);  // 5 s, then 30: v1's recovery backoff
        CHECK(net.asked.size() == 2);
        CHECK(r.mgr->login_reach_answer("v1", net.asked[1], "no DNS answer", 7100).is_ok());
        const std::size_t told = r.s("v1").transcript.size();
        r.poll("v1", 37000);
        CHECK(net.asked.size() == 2);
        r.poll("v1", 37100);
        CHECK(net.asked.size() == 3 && r.s("v1").transcript.size() == told && r.host.spawns == spawns);
        rpc_answers(r, h, {});
        CHECK(r.mgr->login_reach_answer("v1", net.asked[2], "", 37200).is_ok());
        for (std::uint64_t t = 37201; t < 37206; ++t) r.poll("v1", t);
        CHECK(r.host.spawns == spawns + 1);
        // The prompt the boot's refusal left waiting goes, by itself; the message is next.
        CHECK(r.s("v1").open_turn != 0 && r.s("v1").queue.size() == 1 && r.s("v1").queue.front().text == "q-mail");

        // Cut again, and the person types: their prompt tries at once, whatever is being asked.
        Rig p;
        Reach asked;
        asked.on(p);
        rpc_turn(p, h, open_answered_by(h, error_body(-32000, "Authentication required"), true));
        CHECK(p.mgr->login_reach_answer("v1", asked.asked[0], "connection refused", 2000).is_ok());
        const std::size_t before = p.host.spawns;
        CHECK(p.mgr->submit_prompt("v1", "q-person", nullptr, false, 2100).is_ok());
        CHECK(p.host.spawns == before + 1);
    }
}

// A /restart that waits for the network, while another AI's session on the account finds that the login is lost: once the
// provider answers, the restart goes on, and it ends, up or refused. It never waits for ever.
void a_restart_cut_by_the_network_ends_though_the_account_is_signed_out() {
    for (Harness h : kRpcLogins) {
        Rig r;
        Reach net;
        net.on(r);
        rpc_turn(r, h, {});
        REQUIRE(prompt_written(r, h));
        r.add("v2", "bo", "acct-a", h);
        Answers signed_out = open_answered_by(h, error_body(-32000, "Authentication required"), true);
        if (h == Harness::Muse) signed_out["session/resume"] = signed_out["session/start"];
        rpc_answers(r, h, signed_out);
        CHECK(r.mgr->restart_driver("v1", 2000).is_ok());
        for (std::uint64_t t = 2001; t < 2600; t += 100) r.poll("v1", t);
        REQUIRE(net.asked.size() == 1);
        CHECK(r.mgr->login_reach_answer("v1", net.asked[0], "no DNS answer", 2600).is_ok());
        CHECK(r.s("v1").stopped_by_person && r.mgr->start_waits("v1"));
        // The network is back for the other session: its host answers, so its refusal is believed.
        CHECK(r.mgr->submit_prompt("v2", "hello", nullptr, false, 2700).is_ok());
        for (std::uint64_t t = 2701; t < 2706; ++t) r.poll("v2", t);
        REQUIRE(net.asked.size() == 2);
        CHECK(r.mgr->login_reach_answer("v2", net.asked[1], "", 2710).is_ok());
        CHECK(r.mgr->account_signed_out("acct-a"));
        // The restart's own question again, and it is answered.
        for (std::uint64_t t = 2800; t < 9000 && net.asked.size() < 3; t += 200) r.poll("v1", t);
        REQUIRE(net.asked.size() == 3);
        CHECK(r.mgr->login_reach_answer("v1", net.asked[2], "", 9000).is_ok());
        for (std::uint64_t t = 9001; t < 9300; t += 10) r.poll("v1", t);
        if (net.asked.size() == 4) CHECK(r.mgr->login_reach_answer("v1", net.asked[3], "", 9300).is_ok());
        for (std::uint64_t t = 9301; t < 9600; t += 10) r.poll("v1", t);
        CHECK(!r.mgr->start_waits("v1"));
        CHECK(r.s("v1").stopped_by_person && r.s("v1").last_turn_errored);  // the login is lost: the restart failed, and says so
    }
}

// reach.py Tail: what the harness wrote to stderr is read before anything is asked.
void rpc_refusal_whose_stderr_names_the_network() {
    for (Harness h : kRpcLogins) {
        Rig r;
        Reach net;
        net.on(r);
        r.host.stderr_line = "E1203 token refresh: Post \"https://oauth.example\": dial tcp: lookup oauth.example: no such host";
        rpc_turn(r, h, open_answered_by(h, error_body(-32000, "Authentication required"), true));
        CHECK(net.asked.empty());
        CHECK(!r.s("v1").sign_in_held && r.s("v1").last_error_code == "unreachable");
    }
}

// backends.py:1736-1745 (Codex: account/read with refreshToken false before the turn; no account, or an API key
// account, is no-credential and revoked; the prompt is never sent), driver.py:553-558 for account/read's own error.
// v1 test: test_driver.py:607 (test_reject_credentials, codex: {"account":{"type":"apiKey"}} -> no-credential, no
// `sent`, receipt removed).
void codex_account_read_signed_out() {
    const std::function<std::string(std::uint64_t)> answers[] = {
        [](std::uint64_t id) { return rpc_result(id, R"({"account":null,"requiresOpenaiAuth":true})"); },
        [](std::uint64_t id) { return rpc_result(id, R"({"account":{"type":"apiKey"}})"); },
        [](std::uint64_t id) { return rpc_error(id, -32000, "Not logged in"); },
    };
    for (const auto& answer : answers) {
        Rig r;
        rpc_turn(r, Harness::Codex, Answers{{"account/read", answer}});
        CHECK_V1(r.s("v1").sign_in_held);
        CHECK(r.host.wrote("\"turn/start\"") == 0);
    }
}

// backends.py:1736-1745 and codex_account.py:467-469 (a ChatGPT account: the turn goes). v1 test: test_driver.py:607
// (the good receipt's turn is ok).
void codex_chatgpt_account_is_signed_in() {
    Rig r;
    rpc_turn(r, Harness::Codex, {});
    CHECK(prompt_written(r, Harness::Codex));
    CHECK(!r.s("v1").sign_in_held);
    CHECK(r.host.wrote("\"turn/start\"") == 1);
}

// muse_account.py:444-457 (subscription_tier: account/read loggedOut, or envKey/apiKey, is no-credential and revoked;
// usage/refresh with subscriptionActive false likewise). v1 tests: test_driver.py:607 (muse: {"state":"loggedOut",
// "credentialRequired":true}), test_muse_account.py:254.
void muse_account_read_signed_out() {
    const Answers cases[] = {
        {{"account/read", [](std::uint64_t id) { return rpc_result(id, R"({"state":"loggedOut","credentialRequired":true})"); }}},
        {{"account/read", [](std::uint64_t id) { return rpc_result(id, R"({"state":"apiKey"})"); }}},
        {{"usage/refresh", [](std::uint64_t id) { return rpc_result(id, R"({"subscriptionActive":false,"tierName":"x"})"); }}},
    };
    for (const auto& a : cases) {
        Rig r;
        rpc_turn(r, Harness::Muse, a);
        CHECK_V1(r.s("v1").sign_in_held);
    }
}

// The turn failed for a harness failure with the login kept: not held, the account not signed out, the turn closed
// with the check's own words, and the next prompt goes (v1: the failure is the turn's, its receipt kept).
void failed_keeping_the_login(Rig& r, std::string_view words) {
    CHECK(!r.s("v1").sign_in_held);
    CHECK(!r.mgr->account_signed_out("acct-a"));
    CHECK(r.s("v1").open_turn == 0);
    CHECK(r.s("v1").last_turn_errored);
    if (r.s("v1").last_error_message.find(words) == std::string::npos) {
        std::fprintf(stderr, "said: %s\n", r.s("v1").last_error_message.c_str());
    }
    CHECK(r.s("v1").last_error_message.find(words) != std::string::npos);
}

// muse_account.py:450-457 (an uncertain answer is a harness failure: the login is kept). v1 test:
// test_muse_account.py:63 (test_uncertain_subscription_preserves_login: revoked False). v1 raises before session/start,
// so its prompt is never sent, and neither is v2's (muse_host.cpp).
void muse_uncertain_subscription_keeps_the_login() {
    Rig r;
    rpc_turn(r, Harness::Muse,
             Answers{{"usage/refresh", [](std::uint64_t id) { return rpc_result(id, R"({"tierName":"old observation"})"); }}});
    CHECK(r.host.wrote("\"usage/refresh\"") == 1);
    failed_keeping_the_login(r, "Muse could not verify an active subscription.");
}

// backends.py:2252-2253 and :380-392 (Grok: _x.ai/billing after session/new; a free tier is no-credential, revoked).
// v1 test: test_driver.py:607 (grok: subscription_tier "free").
void grok_free_tier() {
    Rig r;
    rpc_turn(r, Harness::Grok,
             Answers{{"_x.ai/billing", [](std::uint64_t id) {
                 return rpc_result(id, R"({"subscription_tier":"free","on_demand_enabled":false})");
             }}});
    CHECK_V1(r.s("v1").sign_in_held);
}

// backends.py:2247-2248 and :380-392 (Antigravity: session/new's _meta.antigravity.tier; free is no-credential).
// v1 test: test_driver.py:607 (antigravity: tier {"name":"free"}).
void antigravity_free_tier() {
    Rig r;
    rpc_turn(r, Harness::Antigravity,
             open_answered_by(Harness::Antigravity, R"({"sessionId":"vend-1","_meta":{"antigravity":{"tier":{"name":"free"}}}})", false));
    CHECK_V1(r.s("v1").sign_in_held);
}

// backends.py:372-377 (PAID_PLANS): a paid tier is signed in. v1 test: test_driver.py:607 (the good fixture's turn).
void paid_tiers_are_signed_in() {
    {
        Rig r;
        rpc_turn(r, Harness::Antigravity,
                 open_answered_by(Harness::Antigravity,
                                  R"({"sessionId":"vend-1","_meta":{"antigravity":{"tier":{"name":"Google AI Pro"}}}})", false));
        CHECK(prompt_written(r, Harness::Antigravity));
        CHECK(!r.s("v1").sign_in_held);
    }
    {
        Rig r;
        rpc_turn(r, Harness::Grok, {});
        CHECK(prompt_written(r, Harness::Grok));
        CHECK(!r.s("v1").sign_in_held);
    }
}

// backends.py:225-230, :276-285, :324-334 (Antigravity's "Verify your account to continue." is account-verification:
// not revoked, the receipt kept, not fatal). v1 tests: drivers/rpc/test_antigravity_verify.py
// (test_an_rpc_error_that_says_validation_required_is_one_too, test_the_failure_names_no_link).
void antigravity_verification_is_not_sign_in() {
    Rig r;
    Answers a;
    a["session/prompt"] = [](std::uint64_t id) { return rpc_error(id, -32603, "Verify your account to continue."); };
    rpc_turn(r, Harness::Antigravity, a);
    CHECK(prompt_written(r, Harness::Antigravity));
    CHECK(!r.s("v1").sign_in_held);
}

// ---------------------------------------------------------------------------------------------------------------
// Each further branch of v1's account checks (row 2.5 part 3).
// ---------------------------------------------------------------------------------------------------------------

// The Codex session's boot failed with its login kept: not held, the driver down for the boot, no prompt sent, the
// person's prompt still queued (v1: a harness failure; the turn's prompt was never sent).
void codex_boot_failed_keeping_the_login(Rig& r, std::string_view words) {
    CHECK(!r.s("v1").sign_in_held);
    CHECK(!r.mgr->account_signed_out("acct-a"));
    CHECK(r.host.wrote("\"turn/start\"") == 0);
    CHECK(r.host.wrote("\"thread/start\"") == 0);
    CHECK(r.s("v1").last_error_code == "codex_startup");
    if (r.s("v1").last_error_message.find(words) == std::string::npos) {
        std::fprintf(stderr, "said: %s\n", r.s("v1").last_error_message.c_str());
    }
    CHECK(r.s("v1").last_error_message.find(words) != std::string::npos);
    CHECK(r.s("v1").queue.size() == 1 && r.s("v1").queue.front().text == "hi");
}

// backends.py:1736 with driver.py:553-576 (account/read's error: a login refusal only for -32000/-32001 and one of the
// seven words; any other error is "harness", in refused()'s words, driver.py:272-276). v1 test: test_driver.py:1394
// (test_temporary_provider_failure_keeps_enrollment: an error that is no refusal keeps the receipt).
void codex_account_read_error_keeps_the_login() {
    Rig r;
    rpc_turn(r, Harness::Codex, Answers{{"account/read", [](std::uint64_t id) {
                 return rpc_error(id, -32603, "internal   error\nreading auth");
             }}});
    codex_boot_failed_keeping_the_login(r, "The harness refused account/read: internal error reading auth");
}

// reach.py:41-50 and :172-189 on account/read: a refusal whose data says the network failed is unreachable, the login
// kept. v1 test: drivers/rpc/test_reach.py RefusalCut.test_the_refusals_data_is_read.
void codex_account_read_unreachable_keeps_the_login() {
    Rig r;
    rpc_turn(r, Harness::Codex, Answers{{"account/read", [](std::uint64_t id) {
                 return rpc_error(id, -32000, "Authentication required",
                                  R"({"cause":"dial tcp: lookup auth.openai.com: no such host"})");
             }}});
    codex_boot_failed_keeping_the_login(r, "could not be checked");
}

// backends.py:1739-1740 (an account whose type is not "chatgpt": "Codex did not confirm a ChatGPT account.", a harness
// failure) and :392 (a ChatGPT plan v1 does not know: "The provider did not identify a supported paid
// subscription", a harness failure); :387-388 (an unpaid plan: no-credential, revoked). v1 tests: test_driver.py:607
// states only the apiKey and chatgpt answers; these branches are stated from the code.
void codex_account_kinds() {
    {
        Rig r;
        rpc_turn(r, Harness::Codex, Answers{{"account/read", [](std::uint64_t id) {
                     return rpc_result(id, R"({"account":{"type":"enterprise","email":"person@example.com"}})");
                 }}});
        codex_boot_failed_keeping_the_login(r, "Codex did not confirm a ChatGPT account.");
    }
    {
        Rig r;
        rpc_turn(r, Harness::Codex, Answers{{"account/read", [](std::uint64_t id) {
                     return rpc_result(id, R"({"account":{"type":"chatgpt","planType":"mystery"}})");
                 }}});
        codex_boot_failed_keeping_the_login(r, "did not identify a supported paid subscription");
    }
    {
        Rig r;
        rpc_turn(r, Harness::Codex, Answers{{"account/read", [](std::uint64_t id) {
                     return rpc_result(id, R"({"account":{"type":"chatgpt","planType":"free"}})");
                 }}});
        CHECK(r.s("v1").sign_in_held);
        CHECK(r.mgr->account_signed_out("acct-a"));
        CHECK(r.host.wrote("\"thread/start\"") == 0);
    }
    for (const char* plan : {"Plus", "pro_lite", "business", "edu-plus"}) {
        Rig r;
        const std::string body = std::string(R"({"account":{"type":"chatgpt","planType":")") + plan + "\"}}";
        rpc_turn(r, Harness::Codex, Answers{{"account/read", [body](std::uint64_t id) { return rpc_result(id, body); }}});
        CHECK(!r.s("v1").sign_in_held);
        CHECK(r.host.wrote("\"turn/start\"") == 1);
    }
}

// driver.py:518-529 (account/read waits its answer up to 45 s, then TimeoutError: "harness", :1888-1898), as v2 bounds
// each step of the Codex boot (sessions.cpp kCodexBootStepTimeoutMs, as initialize and the thread): no answer
// fails the boot with the login kept and the prompt queued.
void codex_account_read_never_answered() {
    Rig r;
    rpc_turn(r, Harness::Codex, Answers{{"account/read", [](std::uint64_t) { return std::string(); }}});
    CHECK(r.host.wrote("\"account/read\"") == 1);
    r.poll("v1", 1010 + 44'000);
    CHECK(r.s("v1").last_error_code.empty());
    CHECK(r.s("v1").queue.size() == 1);
    r.poll("v1", 1010 + 46'000);
    codex_boot_failed_keeping_the_login(r, "account check timed out");
}

// A check that fails ends the driver it was made on: the prompts after it, one that waited and one given later, go only to
// a driver that passed its own (v1 raises before each prompt).
void failed_check_ends_the_driver() {
    for (const Harness h : {Harness::Grok, Harness::Muse}) {
        Rig r;
        bool good = false;
        const std::string method = h == Harness::Grok ? "_x.ai/billing" : "usage/refresh";
        rpc_turn(r, h, Answers{{method, [&good, h](std::uint64_t id) {
                     if (h == Harness::Grok) return rpc_result(id, good ? R"({"subscription_tier":"SuperGrok"})" : R"({"subscription_tier":"Basic"})");
                     return rpc_result(id, good ? R"({"subscriptionActive":true})" : R"({})");
                 }}});
        CHECK(r.s("v1").last_turn_errored && !r.s("v1").sign_in_held && !r.s("v1").driver_alive);
        CHECK(r.host.wrote("\"" + method + "\"") == 1);
        good = true;
        // A minute later: the new driver's check has its own 45 s, whatever became of the old one's.
        const std::uint64_t turn = r.person("v1", "again", 62'000);
        for (std::uint64_t t = 62'001; t < 62'014; ++t) r.poll("v1", t);
        CHECK(turn != 0 || r.s("v1").open_turn != 0);
        CHECK(r.host.wrote("\"" + method + "\"") == 2);     // the new driver is checked by itself
        CHECK(r.s("v1").driver_alive && r.s("v1").open_turn != 0);
    }
}

// Grok: a check that is never answered fails the turn at v1's 45 s, and its driver ends. (Muse's is a step of its start:
// muse_host_test.cpp a_step_not_answered_fails_the_start.)
void account_check_never_answered() {
    for (const Harness h : {Harness::Grok}) {
        Rig r;
        const std::string method = h == Harness::Grok ? "_x.ai/billing" : "account/read";
        rpc_turn(r, h, Answers{{method, [](std::uint64_t) { return std::string(); }}});
        CHECK(r.host.wrote("\"" + method + "\"") == 1 && r.s("v1").open_turn != 0);
        r.poll("v1", 1001 + 44'000);
        CHECK(r.s("v1").open_turn != 0);
        r.poll("v1", 1004 + 46'000);
        failed_keeping_the_login(r, "The harness did not answer " + method);
        CHECK(!r.s("v1").driver_alive);
    }
}

// A /restart while a check is not answered yet ends that driver and starts another, whose check has its own 45 s.
void restart_while_a_check_waits() {
    Rig r;
    rpc_turn(r, Harness::Grok, Answers{{"_x.ai/billing", [](std::uint64_t) { return std::string(); }}});
    REQUIRE(r.s("v1").open_turn != 0);
    const std::int64_t old = r.pid("v1");
    REQUIRE(r.mgr->restart_driver("v1", 45'500).is_ok());
    for (std::uint64_t t = 45'501; t < 45'504; ++t) r.poll("v1", t);
    CHECK(r.s("v1").open_turn == 0 && r.pid("v1") != old && r.s("v1").driver_alive);
    (void)r.person("v1", "after", 48'000);
    for (std::uint64_t t = 48'001; t < 48'004; ++t) r.poll("v1", t);
    const std::uint64_t turn = r.s("v1").open_turn;
    CHECK(turn != 0);
    r.poll("v1", 90'000);       // long past the old check's deadline, and inside the new one's
    CHECK(r.s("v1").open_turn == turn);
}

// supervisor.cpp:961-971 (signedIn clears held_, whatever set it): three starts failed for another reason, and the login
// that lands tries them again, for a session that was never held for it as well.
void sign_in_lifts_the_hold_of_failed_starts() {
    Rig r;
    bool good = false;
    r.host.respond = [&good](const std::string& method, std::uint64_t id) -> std::vector<std::string> {
        if (method == "initialize") return {good ? rpc_result(id, "{}") : rpc_error(id, -32603, "no network")};
        if (method == "account/read") return {rpc_result(id, R"({"account":{"type":"chatgpt","planType":"plus"}})")};
        if (method == "thread/start") return {rpc_result(id, R"({"thread":{"id":"th-1"}})")};
        return {};
    };
    r.add("v1", "ada", "acct-a", Harness::Codex);
    (void)r.person("v1", "one", 1000);
    for (std::uint64_t t = 1001; t < 1006; ++t) r.poll("v1", t);
    for (int i = 0; i < 2; ++i) {
        (void)r.mgr->start_driver("v1");  // two more, by no prompt: a prompt would count from 0 again
        for (std::uint64_t t = 2001; t < 2006; ++t) r.poll("v1", t);
    }
    REQUIRE(r.s("v1").starts_held);
    REQUIRE(!r.s("v1").sign_in_held && !r.s("v1").driver_alive && r.host.wrote("\"turn/start\"") == 0);
    good = true;
    const std::size_t spawns = r.host.spawns;
    (void)r.mgr->clear_account_sign_in_hold("acct-a", 4000);
    for (std::uint64_t t = 4001; t < 4010; ++t) r.poll("v1", t);
    CHECK(r.host.spawns == spawns + 1);
    CHECK(r.host.wrote("\"turn/start\"") == 1);
}

// What a refused driver wrote after its check is nobody's: no child of it is counted on a session with no driver.
void nothing_is_read_after_a_failed_check() {
    Rig r;
    rpc_turn(r, Harness::Grok, Answers{{"_x.ai/billing", [](std::uint64_t id) {
                 return rpc_result(id, R"({"subscription_tier":"Basic"})") + "\n" +
                        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"vend-1","update":{"sessionUpdate":"tool_call","toolCallId":"c1","kind":"subagent","title":"late","status":"in_progress"}}})";
             }}});
    CHECK(!r.s("v1").driver_alive && r.s("v1").child_count == 0 && r.s("v1").last_turn_errored);
}

// Hub::holdReason (hub.cpp:2091-2095) asks the account, not the session: what holds another AI's message for a session
// whose sibling was refused says so too, and nothing steers into the person's own turn there.
void a_siblings_refusal_holds_other_ais_mail() {
    Rig r;
    r.add("s1", "ada", "acct-a");
    r.add("s2", "bo", "acct-a");
    r.add("s3", "cy", "acct-b");
    REQUIRE(r.person("s2", "bo-work", 900) == 1);
    r.held("s1");
    REQUIRE(!r.s("s2").sign_in_held && r.s("s2").open_turn == 1);
    const auto hold = [&](const char* id) {
        return peer_start(r.s(id), r.mgr->held_for_sign_in(id), 1300).hold;
    };
    CHECK(hold("s1") == PeerHold::SignedOut);
    CHECK(hold("s2") == PeerHold::SignedOut);
    CHECK(hold("s3") == PeerHold::None);
    CHECK(!r.mgr->held_for_sign_in("no-such-session"));
    CHECK(!r.mgr->steer_open_turn("s2", "mail-steer", false, nullptr, 1300).is_ok());
    r.poll("s2", 1310);
    CHECK(r.host.wrote("mail-steer") == 0);
    (void)r.mgr->clear_account_sign_in_hold("acct-a", 1400);
    CHECK(hold("s2") == PeerHold::None);
}

// supervisor.cpp:1893-1929: a driver that ends before a turn is a failed start, and after three in a row nexus starts
// it no more. A Muse that fails its account check before its session opens is one: else mail would start it for ever.
void a_check_failed_at_the_start_is_a_failed_start() {
    Rig r;
    rpc_turn(r, Harness::Muse, Answers{{"session/start", [](std::uint64_t) { return std::string(); }},
                                       {"account/read", [](std::uint64_t id) { return rpc_result(id, R"({"state":"x"})"); }}});
    REQUIRE(!r.s("v1").driver_alive && !r.s("v1").sign_in_held);
    CHECK(r.s("v1").failed_starts == 1 && !r.s("v1").starts_held);
    for (std::uint64_t t : {2000ULL, 3000ULL}) {
        REQUIRE(r.mgr->start_for_message("v1").is_ok());
        r.poll("v1", t);
        r.poll("v1", t + 1);
        CHECK(!r.s("v1").driver_alive);
    }
    CHECK(r.s("v1").failed_starts == 3 && r.s("v1").starts_held);
}

// A missing login is its own hold (supervisor.cpp:1428-1442), never a failed start: three refusals of Codex's account
// leave nothing held once the login lands.
void a_missing_login_is_no_failed_start() {
    Rig r;
    bool in = false;
    rpc_turn(r, Harness::Codex, Answers{{"account/read", [&in](std::uint64_t id) {
                 return rpc_result(id, in ? R"({"account":{"type":"chatgpt","email":"person@example.com","planType":"plus"}})"
                                          : R"({"account":null,"requiresOpenaiAuth":true})");
             }}});
    REQUIRE(r.s("v1").sign_in_held);
    for (std::uint64_t t : {2000ULL, 3000ULL, 4000ULL}) {
        (void)r.person("v1", "again", t);
        for (std::uint64_t k = 1; k < 5; ++k) r.poll("v1", t + k);
        REQUIRE(r.s("v1").sign_in_held);
    }
    CHECK(r.s("v1").failed_starts == 0 && !r.s("v1").starts_held);
    in = true;
    (void)r.mgr->clear_account_sign_in_hold("acct-a", 5000);
    for (std::uint64_t t = 5001; t < 5006; ++t) r.poll("v1", t);
    CHECK(r.s("v1").open_turn != 0);
}

// Drivers::signedIn (drivers.cpp:1678-1688) lets every held supervisor of the account go, one held after its failed
// starts too: what waited there opens its turn.
void sign_in_frees_a_sibling_held_after_failed_starts() {
    Rig r;
    bool good = false;
    rpc_turn(r, Harness::Muse, Answers{{"account/read", [&good](std::uint64_t id) {
                 return rpc_result(id, good ? R"({"state":"accountLogin","credentialRequired":true})" : R"({"state":"x"})");
             }}, {"session/start", [&good](std::uint64_t id) {
                 return good ? rpc_result(id, R"({"sessionId":"vend-1"})") : std::string();
             }}});
    for (std::uint64_t t : {2000ULL, 3000ULL}) {
        REQUIRE(r.mgr->start_for_message("v1").is_ok());
        for (std::uint64_t k = 0; k < 3; ++k) r.poll("v1", t + k);
    }
    REQUIRE(r.s("v1").starts_held && r.s("v1").queue.size() == 1);
    r.add("s1", "bo", "acct-a");
    REQUIRE(r.person("s1", "q-first", 4000) == 1);
    r.error("s1", proto::ErrorCode::NoCredential, 1, 4100);
    REQUIRE(r.s("s1").sign_in_held && !r.s("v1").sign_in_held);
    good = true;
    (void)r.mgr->clear_account_sign_in_hold("acct-a", 5000);
    for (std::uint64_t t = 5001; t < 5008; ++t) r.poll("v1", t);
    CHECK(!r.s("v1").starts_held && r.s("v1").open_turn != 0 && r.s("v1").queue.empty());
}

// A refusal that names no turn leaves the open one going (supervisor.cpp:1371-1373); the person's prompt then waits
// behind it and goes at its end, on a fresh driver.
void a_refusal_of_no_turn_strands_no_prompt() {
    Rig r;
    r.add("s1", "ada", "acct-a");
    REQUIRE(r.person("s1", "q-first", 1000) == 1);
    r.error("s1", proto::ErrorCode::NoCredential, std::nullopt, 1100);
    REQUIRE(r.s("s1").sign_in_held && r.s("s1").open_turn == 1);
    const std::int64_t old = r.pid("s1");
    CHECK(r.person("s1", "q-second", 1200) == 0);
    CHECK(r.pid("s1") == old && r.s("s1").open_turn == 1);
    r.done("s1", 1, proto::Outcome::Ok, 1300);
    CHECK(r.s("s1").open_turn == 2 && r.host.wrote("q-second") == 1 && r.pid("s1") != old);
}

// supervisor.cpp:1841-1860: what a driver's end cut is told with the next prompt, a child agent as much as a turn. The
// driver whose login was refused ends at the next turn, and its child agents with it.
void child_agents_of_a_refused_driver_are_told_of() {
    for (const bool agents : {true, false}) {
        Rig r;
        r.add("s1", "ada", "acct-a");
        REQUIRE(r.person("s1", "q-first", 1000) == 1);
        if (agents) {
            proto::ChildAgents kids;
            kids.count = 1;
            kids.labels = {"audit"};
            r.say("s1", kids, 1050);
            REQUIRE(r.s("s1").child_count == 1);
        }
        REQUIRE(r.person("s1", "q-second", 1060) == 0);
        r.error("s1", proto::ErrorCode::NoCredential, 1, 1100);
        REQUIRE(r.s("s1").sign_in_held);
        const std::int64_t old = r.pid("s1");
        (void)r.mgr->clear_account_sign_in_hold("acct-a", 2000);
        for (std::uint64_t t = 2001; t < 2004; ++t) r.poll("s1", t);
        CHECK(r.pid("s1") != old && r.s("s1").child_count == 0);
        CHECK(r.host.wrote("q-second") == 1);
        CHECK(r.host.wrote("notice ended-work-") == (agents ? 1u : 0u) && r.host.wrote("RETURNED") == 0);
        CHECK(r.host.wrote("audit") == (agents ? 1u : 0u));
        r.done("s1", 2, proto::Outcome::Ok, 2100);
        CHECK(r.s("s1").ended.empty() && r.s("s1").return_owed == 0);
    }
}

// backends.py:1736-1745: Codex's account is read before its thread. A stop then drops what waited, and the answer that
// comes after opens the thread and no turn.
void a_stop_while_codex_reads_its_account() {
    Rig r;
    std::uint64_t asked = 0;
    rpc_turn(r, Harness::Codex, Answers{{"account/read", [&asked](std::uint64_t id) {
                 asked = id;
                 return std::string();
             }}});
    REQUIRE(asked != 0 && r.mgr->codex_boot_state("v1") == "account" && r.s("v1").queue.size() == 1);
    CHECK(r.mgr->blank_slate("v1").is_ok());
    CHECK(r.s("v1").queue.empty() && r.s("v1").stopped_by_person);
    if (r.pid("v1") > 0)
        r.host.say(r.pid("v1"), rpc_result(asked, R"({"account":{"type":"chatgpt","planType":"plus"}})"));
    for (std::uint64_t t = 1100; t < 1105; ++t) r.poll("v1", t);
    CHECK(r.s("v1").open_turn == 0 && r.host.wrote("\"turn/start\"") == 0 && !r.s("v1").sign_in_held);
}

// /restart then: the driver whose account was not yet read goes, a fresh one reads it again, and nothing that waited
// opens a turn. An answer to the old one's question is nobody's.
void a_restart_while_codex_reads_its_account() {
    Rig r;
    std::uint64_t asked = 0;
    bool answers = false;
    rpc_turn(r, Harness::Codex, Answers{{"account/read", [&](std::uint64_t id) {
                 asked = id;
                 return answers ? rpc_result(id, R"({"account":{"type":"chatgpt","planType":"plus"}})") : std::string();
             }}});
    REQUIRE(asked != 0 && r.mgr->codex_boot_state("v1") == "account");
    const std::int64_t old = r.pid("v1");
    answers = true;
    CHECK(r.mgr->restart_driver("v1", 1100).is_ok());
    r.host.say(old, rpc_result(asked, R"({"account":null})"));
    for (std::uint64_t t = 1101; t < 1108; ++t) r.poll("v1", t);
    CHECK(r.pid("v1") > 0 && r.pid("v1") != old);
    CHECK(r.host.wrote("\"account/read\"") == 2 && r.mgr->codex_boot_state("v1") == "ready");
    CHECK(!r.s("v1").sign_in_held && r.s("v1").queue.empty() && r.host.wrote("\"turn/start\"") == 0);
}

// driver.py:541-542 (only the answer with the request's own id is its answer; v1 fails the turn on another). v2 reads
// a Codex boot answer by its id alone (advance_codex_boot), so a signed-out answer under another id is not taken for
// the account's, and the account's own answer then lets the turn go.
void codex_account_answer_by_its_id_only() {
    Rig r;
    std::uint64_t asked = 0;
    rpc_turn(r, Harness::Codex, Answers{{"account/read", [&asked](std::uint64_t id) {
                 asked = id;
                 return rpc_result(id + 100, R"({"account":null})");
             }}});
    REQUIRE(asked != 0);
    CHECK(!r.s("v1").sign_in_held);
    CHECK(r.host.wrote("\"turn/start\"") == 0);
    r.host.say(r.pid("v1"), rpc_result(asked, R"({"account":{"type":"chatgpt","planType":"plus"}})"));
    r.poll("v1", 1005);
    r.poll("v1", 1006);
    CHECK(!r.s("v1").sign_in_held);
    CHECK(r.host.wrote("\"turn/start\"") == 1);
}

// drivers.cpp:1678-1688 (signedIn) and backends.py:1736 (every turn's driver reads the account): after the login
// lands the session's new driver reads the account again, and its oldest waiting prompt, and only it, goes first.
// v1 test: supervisor_test.cpp:1653-1668 with test_driver.py:607 (the good receipt's turn is ok).
void codex_sign_in_reads_the_account_again() {
    Rig r;
    bool signed_in = false;
    rpc_turn(r, Harness::Codex, Answers{{"account/read", [&signed_in](std::uint64_t id) {
                 return signed_in ? rpc_result(id, R"({"account":{"type":"chatgpt","planType":"plus"}})")
                                  : rpc_result(id, R"({"account":null})");
             }}});
    REQUIRE(r.s("v1").sign_in_held);
    // Signed out: the driver was ended (no thread, no prompt), the person's prompt kept.
    CHECK(r.host.ended.size() == 1);
    CHECK(!r.s("v1").driver_alive);
    CHECK(r.s("v1").last_error_code == "no_credential");
    CHECK(r.s("v1").queue.size() == 1 && r.s("v1").queue.front().text == "hi");
    const std::size_t spawns = r.host.spawns;
    signed_in = true;
    const std::vector<std::string> released = r.mgr->clear_account_sign_in_hold("acct-a", 1020);
    CHECK(released.size() == 1);
    for (std::uint64_t t : {1021ULL, 1022ULL, 1023ULL, 1024ULL}) r.poll("v1", t);
    CHECK(r.host.spawns == spawns + 1);
    CHECK(r.host.wrote("\"account/read\"") == 2);
    CHECK(!r.s("v1").sign_in_held);
    CHECK(r.host.wrote("\"turn/start\"") == 1);
    CHECK(r.s("v1").open_turn != 0);
    CHECK(r.s("v1").queue.empty());
}

// The same, with two prompts waiting: the login landing sends the oldest, and only it; the other keeps its place
// (v1 writeNext, supervisor.cpp:2378-2379: the queue's front). A Codex driver boots first, so the prompt is taken
// only once its thread is ready (a prompt taken out at the sign-in would go back behind the other).
void codex_sign_in_sends_the_oldest_prompt() {
    Rig r;
    bool signed_in = false;
    r.host.respond = [&signed_in](const std::string& method, std::uint64_t id) -> std::vector<std::string> {
        if (method == "initialize") return {rpc_result(id, R"({"userAgent":"fixture"})")};
        if (method == "account/read") {
            return {signed_in ? rpc_result(id, R"({"account":{"type":"chatgpt","planType":"plus"}})")
                              : rpc_result(id, R"({"account":null})")};
        }
        if (method == "thread/start") return {rpc_result(id, R"({"thread":{"id":"th-1"}})")};
        return {};
    };
    r.add("v1", "ada", "acct-a", Harness::Codex);
    REQUIRE(r.person("v1", "q-one", 1000) == 0);
    REQUIRE(r.person("v1", "q-two", 1000) == 0);
    REQUIRE(r.s("v1").queue.size() == 2);
    r.poll("v1", 1001);
    r.poll("v1", 1002);
    REQUIRE(r.s("v1").sign_in_held);
    signed_in = true;
    (void)r.mgr->clear_account_sign_in_hold("acct-a", 1010);
    for (std::uint64_t t : {1011ULL, 1012ULL, 1013ULL, 1014ULL}) r.poll("v1", t);
    CHECK(r.host.wrote("\"turn/start\"") == 1);
    CHECK(r.host.wrote("q-one") == 1);
    CHECK(r.host.wrote("q-two") == 0);
    CHECK(r.s("v1").queue.size() == 1 && r.s("v1").queue.front().text == "q-two");
}

// muse_account.py:444-447 (account/read's own error: a refusal is no-credential, driver.py:553-558; any other a harness
// failure), :450-451 (an account login that does not say its credential is required: a harness failure, the login
// kept), and usage/refresh is never asked once account/read refused (it is v1's next call). v1 tests:
// test_driver.py:1222 (the refusal) and :1394 (any other error keeps the receipt).
void muse_account_read_answers() {
    {
        Rig r;
        rpc_turn(r, Harness::Muse, Answers{{"account/read", [](std::uint64_t id) {
                     return rpc_error(id, -32001, "Not authenticated.");
                 }}});
        CHECK(r.s("v1").sign_in_held);
        CHECK(r.host.wrote("\"usage/refresh\"") == 0);
    }
    {
        Rig r;
        rpc_turn(r, Harness::Muse, Answers{{"account/read", [](std::uint64_t id) {
                     return rpc_result(id, R"({"state":"loggedOut"})");
                 }}});
        CHECK(r.s("v1").sign_in_held);
        CHECK(r.host.wrote("\"usage/refresh\"") == 0);
    }
    {
        Rig r;
        rpc_turn(r, Harness::Muse, Answers{{"account/read", [](std::uint64_t id) {
                     return rpc_error(id, -32603, "backend unavailable");
                 }}});
        failed_keeping_the_login(r, "The harness refused account/read: backend unavailable");
        CHECK(r.host.wrote("\"usage/refresh\"") == 0);
    }
    {
        Rig r;
        rpc_turn(r, Harness::Muse, Answers{{"account/read", [](std::uint64_t id) {
                     return rpc_result(id, R"({"state":"accountLogin","credentialRequired":false})");
                 }}});
        failed_keeping_the_login(r, "Muse could not verify the browser-linked account.");
        CHECK(r.host.wrote("\"usage/refresh\"") == 0);
    }
    {
        // Signed in: usage/refresh follows account/read's answer, and the turn goes on.
        Rig r;
        rpc_turn(r, Harness::Muse, {});
        CHECK(r.host.wrote("\"account/read\"") == 1);
        CHECK(r.host.wrote("\"usage/refresh\"") == 1);
        CHECK(!r.s("v1").sign_in_held);
        CHECK(!r.s("v1").last_turn_errored);
        CHECK(r.s("v1").open_turn != 0);
    }
}

// backends.py:2252-2253 with :380-392 (:392, a tier Grok names that v1 does not know, or none: a harness failure, the login
// kept), driver.py:553-558 (_x.ai/billing's refusal: no-credential), and the billing asked only once the session is
// answered (v1: after session/new or session/load returns; a failed open asks nothing). v1 test: test_driver.py:607
// (grok "free" and "SuperGrok"), :1222 (the refusal).
void grok_billing_answers() {
    {
        Rig r;
        rpc_turn(r, Harness::Grok, Answers{{"_x.ai/billing", [](std::uint64_t id) {
                     return rpc_result(id, R"({"subscription_tier":"Basic"})");
                 }}});
        failed_keeping_the_login(r, "did not identify a supported paid subscription");
    }
    {
        Rig r;
        rpc_turn(r, Harness::Grok, Answers{{"_x.ai/billing", [](std::uint64_t id) {
                     return rpc_result(id, R"({"on_demand_enabled":true})");
                 }}});
        failed_keeping_the_login(r, "did not identify a supported paid subscription");
    }
    {
        Rig r;
        rpc_turn(r, Harness::Grok, Answers{{"_x.ai/billing", [](std::uint64_t id) {
                     return rpc_error(id, -32000, "Unauthorized");
                 }}});
        CHECK(r.s("v1").sign_in_held);
    }
    {
        Rig r;
        rpc_turn(r, Harness::Grok, Answers{{"_x.ai/billing", [](std::uint64_t id) {
                     return rpc_result(id, R"({"subscription_tier":"SuperGrok Heavy"})");
                 }}});
        CHECK(!r.s("v1").sign_in_held);
        CHECK(!r.s("v1").last_turn_errored);
        CHECK(r.host.wrote("\"_x.ai/billing\"") == 1);
    }
    {
        Rig r;
        rpc_turn(r, Harness::Grok, open_answered_by(Harness::Grok, error_body(-32603, "no session"), true));
        CHECK(r.host.wrote("\"_x.ai/billing\"") == 0);
    }
}

// A /restart whose fresh driver's account check is refused while the provider cannot be reached: it waits for the network, as
// one whose session is refused so does, and is up once the provider answers.
void a_restart_whose_account_check_is_cut_waits() {
    Rig r;
    Reach net;
    net.on(r);
    rpc_turn(r, Harness::Grok, {});
    REQUIRE(prompt_written(r, Harness::Grok));
    rpc_answers(r, Harness::Grok, Answers{{"_x.ai/billing", [](std::uint64_t id) {
                    return rpc_error(id, -32000, "Authentication required");
                }}});
    CHECK(r.mgr->restart_driver("v1", 2000).is_ok());
    for (std::uint64_t t = 2001; t < 2600; t += 100) r.poll("v1", t);
    REQUIRE(net.asked.size() == 1);
    CHECK(r.mgr->start_waits("v1") && r.s("v1").last_error_code != "start_failed");
    CHECK(r.mgr->login_reach_answer("v1", net.asked[0], "no DNS answer", 2600).is_ok());
    CHECK(r.mgr->start_waits("v1") && !r.s("v1").sign_in_held && r.s("v1").last_error_code == "unreachable");
    rpc_answers(r, Harness::Grok, {});
    for (std::uint64_t t = 2800; t < 9000 && net.asked.size() < 2; t += 200) r.poll("v1", t);
    REQUIRE(net.asked.size() == 2);
    CHECK(r.mgr->login_reach_answer("v1", net.asked[1], "", 9000).is_ok());
    for (std::uint64_t t = 9001; t < 9300; t += 10) r.poll("v1", t);
    CHECK(!r.mgr->start_waits("v1") && r.s("v1").driver_alive && !r.s("v1").stopped_by_person);
}

// What the network cut is asked about and goes on from by itself (sign_in.cpp): the recovery of a failed turn or a failed
// start (recovery.cpp) is not owed beside it, or a second "go on" would be sent, and starts made while nothing answers.
void what_the_network_cut_owes_no_recovery() {
    {
        Rig r;  // in a turn
        claude_turn_fails(r, "authentication_failed", "getaddrinfo ENOTFOUND console.anthropic.com");
        CHECK(!r.s("c1").go_on_owed && !r.s("c1").sign_in_held && r.s("c1").last_error_code == "unreachable");
        CHECK(r.s("c1").next_turn == 2);  // the result that follows the error is the same turn's end
        for (std::uint64_t t = 2000; t < 60'000; t += 500) r.poll("c1", t);
        CHECK(r.host.wrote("The session was interrupted") == 1);  // sign_in.cpp's one, once it is tried again
    }
    for (Harness h : kRpcLogins) {  // as its session opens
        Rig r;
        Reach net;
        net.on(r);
        const Answers cut = open_answered_by(h, error_body(-32000, "Authentication required",
                                                           R"({"cause":"dial tcp: lookup auth.x.ai: no such host"})"), true);
        rpc_turn(r, h, cut);
        const std::size_t spawns = r.host.spawns;
        CHECK(!r.s("v1").sign_in_held && !r.s("v1").go_on_owed && r.s("v1").failed_starts == 0);
        for (std::uint64_t t = 2000; t < 120'000; t += 500) r.poll("v1", t);
        CHECK(r.host.spawns == spawns && net.asked.size() == 1);  // asked, and nothing starts until that is answered
        // The provider answers each time, and the harness says each time that it does not: that ends.
        rpc_answers(r, h, cut);
        std::size_t answered = 0;
        for (std::uint64_t t = 120'000; t < 900'000; t += 500) {
            while (answered < net.asked.size()) CHECK(r.mgr->login_reach_answer("v1", net.asked[answered++], "", t).is_ok());
            r.poll("v1", t);
        }
        const std::size_t ended = r.host.spawns;
        for (std::uint64_t t = 900'000; t < 1'800'000; t += 500) r.poll("v1", t);
        if (ended > spawns + 8) std::printf("%s: %zu starts\n", std::string(harness_name(h)).c_str(), ended - spawns);
        CHECK(ended <= spawns + 8 && r.host.spawns == ended);
        CHECK(!r.s("v1").sign_in_held && !r.s("v1").driver_alive && r.s("v1").last_turn_errored);
    }
}

// Two prompts of the person's around a turn that is cut (by the network, or by a login refused until the provider was asked):
// they go in the order they were typed.
void prompts_around_a_cut_turn_keep_their_order() {
    for (const char* said : {"getaddrinfo ENOTFOUND console.anthropic.com", "Not logged in"}) {
        Rig r;
        r.add("c1", "ada", "acct-a", Harness::Claude);
        REQUIRE(r.person("c1", "q-one", 1000) == 1);
        CHECK(r.mgr->submit_prompt("c1", "q-two", nullptr, false, 1010).is_ok());
        r.mgr->set_login_gate([](const SessionConfig&, std::string&) { return DriverSessionManager::StartAnswer::Waits; });
        r.host.say(r.pid("c1"), claude_assistant_error("authentication_failed", said));
        r.host.say(r.pid("c1"), claude_result_error(said));
        r.poll("c1", 1100);
        CHECK(r.host.wrote("q-two") == 0);
        CHECK(r.mgr->submit_prompt("c1", "q-three", nullptr, false, 1200).is_ok());
        r.mgr->set_login_gate({});
        (void)r.mgr->clear_account_sign_in_hold("acct-a", 1300);
        (void)r.mgr->login_answered("acct-a", 1300);
        for (std::uint64_t t = 1301; t < 20'000 && r.host.wrote("q-two") + r.host.wrote("q-three") == 0; t += 100) r.poll("c1", t);
        CHECK(r.host.wrote("q-two") == 1 && r.host.wrote("q-three") == 0);
        CHECK(r.s("c1").queue.size() == 1 && r.s("c1").queue.front().text == "q-three");
    }
}

struct Case {
    const char* name;
    void (*run)();
};

const Case kCases[] = {
    {"hold_on_no_credential", hold_on_no_credential},
    {"prompts_around_a_cut_turn_keep_their_order", prompts_around_a_cut_turn_keep_their_order},
    {"what_the_network_cut_owes_no_recovery", what_the_network_cut_owes_no_recovery},
    {"a_restart_whose_account_check_is_cut_waits", a_restart_whose_account_check_is_cut_waits},
    {"held_driver_is_ended", held_driver_is_ended},
    {"person_prompt_after_hold_starts_again", person_prompt_after_hold_starts_again},
    {"person_prompt_on_the_held_primary_is_refused", person_prompt_on_the_held_primary_is_refused},
    {"peer_prompt_while_held_is_kept", peer_prompt_while_held_is_kept},
    {"wake_while_held_waits", wake_while_held_waits},
    {"hold_covers_every_session_on_the_account", hold_covers_every_session_on_the_account},
    {"sign_in_releases_every_session_on_the_account", sign_in_releases_every_session_on_the_account},
    {"exactly_one_waiting_prompt_after_sign_in", exactly_one_waiting_prompt_after_sign_in},
    {"sign_in_with_nothing_waiting_starts_nothing", sign_in_with_nothing_waiting_starts_nothing},
    {"cut_turn_gets_one_go_on_after_sign_in", cut_turn_gets_one_go_on_after_sign_in},
    {"cold_start_keeps_a_turn_cut_by_login_refusal", cold_start_keeps_a_turn_cut_by_login_refusal},
    {"stop_cancels_pending_login_recovery", stop_cancels_pending_login_recovery},
    {"late_login_failure_does_not_revive_stopped_turn", late_login_failure_does_not_revive_stopped_turn},
    {"waiting_prompt_settles_the_go_on", waiting_prompt_settles_the_go_on},
    {"output_never_lifts_the_account_hold", output_never_lifts_the_account_hold},
    {"restart_forgets_the_hold", restart_forgets_the_hold},
    {"sign_in_while_out_of_credits_is_not_down", sign_in_while_out_of_credits_is_not_down},
    {"admin_start_never_passes_a_sign_in_hold", admin_start_never_passes_a_sign_in_hold},
    {"signin_command_does_not_lift_the_hold", signin_command_does_not_lift_the_hold},
    {"sign_in_opens_its_turn_on_a_fresh_driver", sign_in_opens_its_turn_on_a_fresh_driver},
    {"a_fresh_drivers_answered_turn_signs_the_account_in", a_fresh_drivers_answered_turn_signs_the_account_in},
    {"any_driver_started_after_the_refusal_proves_the_login", any_driver_started_after_the_refusal_proves_the_login},
    {"a_clear_in_between_loses_no_proof", a_clear_in_between_loses_no_proof},
    {"a_turn_with_no_model_answer_proves_nothing", a_turn_with_no_model_answer_proves_nothing},
    {"a_siblings_old_driver_is_replaced_too", a_siblings_old_driver_is_replaced_too},
    {"the_replaced_drivers_last_lines_are_dropped", the_replaced_drivers_last_lines_are_dropped},
    {"unreachable_is_not_a_hold", unreachable_is_not_a_hold},
    {"claude_authentication_failed", claude_authentication_failed},
    {"claude_account_refusals", claude_account_refusals},
    {"claude_auth_failed_without_network_is_unreachable", claude_auth_failed_without_network_is_unreachable},
    {"claude_limits_are_not_sign_in", claude_limits_are_not_sign_in},
    {"rpc_session_refusal_grok", rpc_session_refusal_grok},
    {"rpc_session_refusal_antigravity", rpc_session_refusal_antigravity},
    {"rpc_session_refusal_muse", rpc_session_refusal_muse},
    {"rpc_refusal_other_words_is_not_sign_in", rpc_refusal_other_words_is_not_sign_in},
    {"rpc_prompt_refusal_is_not_sign_in", rpc_prompt_refusal_is_not_sign_in},
    {"rpc_refusal_without_network_is_unreachable", rpc_refusal_without_network_is_unreachable},
    {"rpc_refusal_is_believed_once_the_provider_answers", rpc_refusal_is_believed_once_the_provider_answers},
    {"rpc_refusal_the_network_explains_is_tried_again", rpc_refusal_the_network_explains_is_tried_again},
    {"a_restart_cut_by_the_network_ends_though_the_account_is_signed_out", a_restart_cut_by_the_network_ends_though_the_account_is_signed_out},
    {"rpc_refusal_whose_stderr_names_the_network", rpc_refusal_whose_stderr_names_the_network},
    {"codex_account_read_signed_out", codex_account_read_signed_out},
    {"codex_chatgpt_account_is_signed_in", codex_chatgpt_account_is_signed_in},
    {"muse_account_read_signed_out", muse_account_read_signed_out},
    {"muse_uncertain_subscription_keeps_the_login", muse_uncertain_subscription_keeps_the_login},
    {"grok_free_tier", grok_free_tier},
    {"antigravity_free_tier", antigravity_free_tier},
    {"paid_tiers_are_signed_in", paid_tiers_are_signed_in},
    {"antigravity_verification_is_not_sign_in", antigravity_verification_is_not_sign_in},
    {"codex_account_read_error_keeps_the_login", codex_account_read_error_keeps_the_login},
    {"codex_account_read_unreachable_keeps_the_login", codex_account_read_unreachable_keeps_the_login},
    {"codex_account_kinds", codex_account_kinds},
    {"codex_account_read_never_answered", codex_account_read_never_answered},
    {"codex_account_answer_by_its_id_only", codex_account_answer_by_its_id_only},
    {"codex_sign_in_reads_the_account_again", codex_sign_in_reads_the_account_again},
    {"codex_sign_in_sends_the_oldest_prompt", codex_sign_in_sends_the_oldest_prompt},
    {"muse_account_read_answers", muse_account_read_answers},
    {"grok_billing_answers", grok_billing_answers},
    {"failed_check_ends_the_driver", failed_check_ends_the_driver},
    {"account_check_never_answered", account_check_never_answered},
    {"restart_while_a_check_waits", restart_while_a_check_waits},
    {"sign_in_lifts_the_hold_of_failed_starts", sign_in_lifts_the_hold_of_failed_starts},
    {"nothing_is_read_after_a_failed_check", nothing_is_read_after_a_failed_check},
    {"a_siblings_refusal_holds_other_ais_mail", a_siblings_refusal_holds_other_ais_mail},
    {"a_check_failed_at_the_start_is_a_failed_start", a_check_failed_at_the_start_is_a_failed_start},
    {"a_missing_login_is_no_failed_start", a_missing_login_is_no_failed_start},
    {"sign_in_frees_a_sibling_held_after_failed_starts", sign_in_frees_a_sibling_held_after_failed_starts},
    {"a_refusal_of_no_turn_strands_no_prompt", a_refusal_of_no_turn_strands_no_prompt},
    {"child_agents_of_a_refused_driver_are_told_of", child_agents_of_a_refused_driver_are_told_of},
    {"a_stop_while_codex_reads_its_account", a_stop_while_codex_reads_its_account},
    {"a_restart_while_codex_reads_its_account", a_restart_while_codex_reads_its_account},
    {"a_late_answer_is_not_the_new_accounts", a_late_answer_is_not_the_new_accounts},
};

} // namespace

// app_drivers_sign_in_test <case>: runs one case (ctest runs each as its own test). --list names them all.
int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "--list") == 0) {
        for (const auto& c : kCases) std::printf("%s\n", c.name);
        return 0;
    }
    // --check-list a,b,...: the list CMake registers is exactly this one, in order, so no case goes unrun.
    if (argc == 3 && std::strcmp(argv[1], "--check-list") == 0) {
        std::string want;
        for (const auto& c : kCases) want += std::string(want.empty() ? "" : ",") + c.name;
        if (want == argv[2]) return 0;
        std::fprintf(stderr, "CMake registers:\n%s\nthe binary has:\n%s\n", argv[2], want.c_str());
        return 1;
    }
    if (argc != 2) {
        std::fprintf(stderr, "usage: app_drivers_sign_in_test <case> | --list | --check-list <a,b,...>\n");
        std::abort();
    }
    for (const auto& c : kCases) {
        if (std::strcmp(argv[1], c.name) != 0) continue;
        g_case = c.name;
        c.run();
        std::printf("PASS %s (%d checks)\n", c.name, g_checks);
        return 0;
    }
    std::fprintf(stderr, "unknown case: %s\n", argv[1]);
    std::abort();
}
