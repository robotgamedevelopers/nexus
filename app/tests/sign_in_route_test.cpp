// The engine's side of the sign-in (roadmap row 2.5, part 4), as v1.0.80 does it, over the real objects: the real
// DriverSessionManager (in-memory store, mock drivers), the real WalledProcessRunner and AsyncJobCoordinator (manual
// executor, a fake process backend: no OS process), and SignInRoute with words that name the sign_in_words.star function
// and its arguments (the words themselves are tested in that module and in the desktop test). No real time, no
// sockets, no network; the seat's work directory is under this test's own working directory.
//
// Each case names the v1 behaviour it states (file:line at v1.0.80).
#include "app/drivers/protocol.h"
#include "app/drivers/sessions.h"
#include "app/drivers/wall_spec.h"
#include "app/engine/sign_in_route.h"
#include "app/store/fs.h"
#include "app/store/store.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace drv = nexus::app::drivers;
namespace eng = nexus::app::engine;
namespace st = nexus::app::store;
namespace cp = nexus::core::platform;
using Branch = drv::DriverSessionManager::HeldPromptBranch;

int g_checks = 0;

#define CHECK(x)                                                                          \
    do {                                                                                  \
        ++g_checks;                                                                       \
        if (!(x)) {                                                                       \
            std::fprintf(stderr, "SIGN-IN ROUTE CHECK FAILED at line %d: %s\n", __LINE__, #x); \
            std::exit(1);                                                                 \
        }                                                                                 \
    } while (0)

#define REQUIRE(x)                                                                 \
    do {                                                                           \
        if (!(x)) {                                                                \
            std::fprintf(stderr, "SETUP FAILED at line %d: %s\n", __LINE__, #x);   \
            std::abort();                                                          \
        }                                                                          \
    } while (0)

drv::Status pass_through_wall(const drv::SessionConfig&, const drv::HarnessLaunchOptions&, std::vector<std::string>&,
                              std::vector<int>&) {
    return drv::Status::ok();
}

class FakeWall final : public eng::SeatWallBuilder {
public:
    mutable std::vector<eng::SeatWallRequest> requests;
    cp::Status wrap_seat_argv(const eng::SeatWallRequest& req, std::vector<std::string>& argv,
                              std::vector<std::string>& environment, std::vector<int>&) const override {
        requests.push_back(req);
        std::vector<std::string> wrapped = {"/fake/wall", "--seat", req.seat_name, "--"};
        wrapped.insert(wrapped.end(), argv.begin(), argv.end());
        argv = std::move(wrapped);
        (void)environment;
        return cp::Status{};
    }
};

// The login's process, scripted: its output, then its end (or held until cancelled).
class FakeLogin final : public eng::WalledProcessBackend {
public:
    std::vector<std::string> chunks;
    int exit_code = 0;
    bool hold_until_cancelled = false;
    int runs = 0;
    eng::WalledPreparedSpawn last;

    cp::Status execute(const eng::WalledPreparedSpawn& prepared,
                       const std::vector<std::pair<std::string, nexus::app::vault::SecretBytes>>&, std::uint64_t,
                       const std::atomic<bool>& cancel_requested, const eng::WalledBackendCallbacks& cb,
                       eng::WalledBackendOutcome& out) override {
        ++runs;
        last = prepared;
        if (cb.on_spawned) cb.on_spawned();
        bool killed = false;
        if (cb.register_live_cancel && !cb.register_live_cancel([&killed] { killed = true; })) killed = true;
        out.launched = true;
        for (const auto& c : chunks) {
            if (cb.on_raw_chunk) cb.on_raw_chunk(eng::WalledStreamKind::Stdout, c);
        }
        if (killed || cancel_requested.load() || hold_until_cancelled) {
            out.cancelled = true;
            out.signaled = true;
            out.exit_code = 9;
        } else {
            out.exit_code = exit_code;
        }
        if (cb.clear_live_cancel) cb.clear_live_cancel();
        return cp::Status{};
    }
};

struct Rig {
    fs::path work;
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    drv::MockProcessHost host;
    std::unique_ptr<drv::DriverSessionManager> mgr;
    eng::AsyncJobCoordinator coord{/*manual_executor=*/true};
    FakeWall wall;
    std::shared_ptr<FakeLogin> login = std::make_shared<FakeLogin>();
    std::unique_ptr<eng::WalledProcessRunner> runner;
    std::unique_ptr<eng::SignInRoute> route;
    std::map<std::uint64_t, std::pair<std::string, std::string>> bound;  // connection -> (ai, session)
    std::uint64_t next_conn = 1000;
    std::vector<std::uint64_t> unbound;
    std::map<std::string, eng::SignInAccountFacts> accounts;
    std::set<std::string> primary;
    std::uint64_t now = 1000;

    explicit Rig(const char* name) {
        std::error_code ec;
        work = fs::current_path() / (std::string("sir-") + name);
        fs::remove_all(work, ec);
        fs::create_directories(work / "work" / "ada", ec);
        REQUIRE(st::Store::open(mem, "sign-in-route", st::OpenOptions{}, store).is_ok());
        REQUIRE(drv::DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok());
        mgr->set_wall_wrapper(pass_through_wall);
        mgr->set_admin_authority([](const std::string&) { return true; });
        mgr->set_driver_log([](std::string_view) {});

        eng::WalledRunnerConfig cfg;
        cfg.state_dir = work.string();
        cfg.wall_builder = &wall;
        cfg.backend = login;
        cfg.clock_ms = [this] { return now; };
        // The engine's seat lookup: a connection it bound to (ai, session), and nothing else.
        cfg.seat_lookup = [this](std::string_view ai, eng::AsyncConnectionTag conn) -> std::optional<eng::WalledSeatConfig> {
            const auto it = bound.find(conn.connection_id);
            if (it == bound.end() || it->second.first != ai) return std::nullopt;
            eng::WalledSeatConfig seat;
            seat.seat_name = std::string(ai);
            seat.session_id = it->second.second;
            seat.rw_roots = {(work / "work" / std::string(ai)).string()};
            return seat;
        };
        runner = std::make_unique<eng::WalledProcessRunner>(coord, cfg);

        eng::SignInRoute::Env env;
        env.drivers = mgr.get();
        env.words = [](std::string_view fn, const std::string& args) -> std::optional<std::string> {
            return std::string(fn) + "|" + args;
        };
        env.bind = [this](const std::string& ai, const std::string& sid) -> std::optional<eng::AsyncConnectionTag> {
            const eng::AsyncConnectionTag conn = coord.open_connection(next_conn++);
            bound[conn.connection_id] = {ai, sid};
            return conn;
        };
        env.unbind = [this](eng::AsyncConnectionTag conn) {
            unbound.push_back(conn.connection_id);
            bound.erase(conn.connection_id);
            coord.on_connection_closed(conn.connection_id);
        };
        env.account = [this](const std::string& a) -> std::optional<eng::SignInAccountFacts> {
            const auto it = accounts.find(a);
            if (it == accounts.end()) return std::nullopt;
            return it->second;
        };
        env.is_primary = [this](const std::string& sid) { return primary.count(sid) != 0; };
        env.now_ms = [this] { return now; };
        eng::SignInLogins::Hooks hooks;
        hooks.submit = [this](eng::WalledRunRequest req, eng::WalledRunCallback done, std::uint64_t* id) {
            return runner->submit(std::move(req), std::move(done), id);
        };
        hooks.cancel_job = [this](std::uint64_t id) { return coord.cancel_job(id); };
        route = std::make_unique<eng::SignInRoute>(std::move(env), std::move(hooks));
        mgr->set_held_prompt_branch([this](const drv::SessionConfig& c) { return route->branch(c); });
    }
    ~Rig() {
        route.reset();
        coord.shutdown();
        runner.reset();
        mgr->shutdown();
        std::error_code ec;
        fs::remove_all(work, ec);
    }

    void add(const char* id, const char* ai, const char* account, drv::Harness h = drv::Harness::Mock) {
        drv::SessionConfig cfg;
        cfg.session_id = id;
        cfg.ai_name = ai;
        cfg.account = account;
        cfg.harness = h;
        cfg.binary = h == drv::Harness::Mock ? "/bin/driver" : "/opt/vendor/bin/cli";
        cfg.project_dir = (work / "work" / ai).string();
        cfg.account_home = "/srv/accounts/" + std::string(account);
        cfg.include_project_tools = false;
        REQUIRE(mgr->create_or_update_session(cfg).is_ok());
    }

    const drv::SessionSnapshot& s(const char* id) const {
        const auto* snap = mgr->session(id);
        REQUIRE(snap != nullptr);
        return *snap;
    }

    // Turn 1 open, then queued behind it, then its driver's NoCredential: the session is held, the account signed out.
    void held(const char* id, std::vector<const char*> queued = {}) {
        std::uint64_t turn = 0;
        REQUIRE(mgr->submit_prompt(id, "q-first", &turn, false, now).is_ok() && turn == 1);
        for (const char* q : queued) REQUIRE(mgr->submit_prompt(id, q, &turn, false, now).is_ok());
        drv::proto::Error e;
        e.turn = 1;
        e.code = drv::proto::ErrorCode::NoCredential;
        e.cause = "The named account needs a provider sign-in.";
        host.enqueue_stdout_all(drv::proto::encode_driver_message(e));
        for (int i = 0; i < 4; ++i) (void)mgr->poll_session(id, 0, now + 10);
        REQUIRE(s(id).sign_in_held);
        REQUIRE(mgr->account_signed_out(s(id).config.account));
    }

    // The login runs (off the loop, here by hand), then its output and end come back on the loop.
    void run_login() {
        REQUIRE(coord.run_next_manual_work());
        (void)runner->drain_stream_chunks();
        (void)coord.drain_completions();
    }

    std::vector<std::string> notices(const char* id) const {
        std::vector<std::string> out;
        for (const auto& item : s(id).transcript) {
            if (item.kind == drv::SessionSnapshot::TranscriptItem::Kind::Notice) out.push_back(item.text);
        }
        return out;
    }
    std::size_t said(const char* id, std::string_view what) const {
        std::size_t n = 0;
        for (const auto& t : notices(id)) n += t.find(what) != std::string::npos ? 1 : 0;
        return n;
    }
};

bool has(const std::vector<std::string>& argv, std::string_view a) {
    return std::find(argv.begin(), argv.end(), a) != argv.end();
}

// v1 codex_account.py:102-106 login_command(device=True) and grok_account.py:223 (the device flows): inside the wall
// a browser flow's loopback callback cannot be bound, so Codex signs in by its device page, as Grok does.
void login_lines_are_device_flows() {
    drv::HarnessLaunchOptions o;
    o.account_home = "/srv/accounts/acct-a";
    o.binary = "/opt/vendor/bin/codex";
    o.harness = drv::Harness::Codex;
    o.login = true;
    drv::HarnessLaunchSpec spec;
    CHECK(drv::build_launch_spec(o, spec).is_ok());
    CHECK(spec.argv.size() > 2 && spec.argv[1] == "login" && has(spec.argv, "--device-auth"));
    CHECK(!has(spec.argv, "app-server"));
    o.harness = drv::Harness::Grok;
    CHECK(drv::build_launch_spec(o, spec).is_ok());
    CHECK(has(spec.argv, "login") && has(spec.argv, "--device-auth"));
    o.harness = drv::Harness::Muse;
    CHECK(drv::build_launch_spec(o, spec).is_ok());
    CHECK(spec.argv.size() == 2 && spec.argv[1] == "login");
    // v1 gives the login no browser to open on the server's desktop (enroll.py: BROWSER=/usr/bin/false).
    CHECK(spec.env["BROWSER"] == "/usr/bin/false" && spec.env["HOME"] == "/srv/accounts/acct-a");
}

// /signin starts the vendor's login in the seat's wall (v1: the start hook, server.cpp:1365-1426, run by the sign-in
// runner); its link and code reach the person (v1 signInUrl / the device page); its landing (v1: the helper's exit 0,
// then Hub::signInEnrolled, hub.cpp:4341-4409) signs the account in (Drivers::signedIn, drivers.cpp:1678-1688): the
// hold lifts and the session opens exactly one turn, its oldest waiting prompt.
void signin_runs_the_login_and_its_landing_signs_in() {
    Rig r("lands");
    r.add("7", "ada", "acct-a");
    r.add("8", "ada", "acct-a");
    r.held("7", {"q-waits", "q-later"});
    r.login->chunks = {"Starting sign-in\nOpen https://auth.example.com/device\n", "Enter the code WXYZ-1234\n"};
    CHECK(r.route->sign_in("7").is_ok());
    const eng::LoginRun* run = r.route->logins().run("acct-a");
    CHECK(run != nullptr && run->phase == eng::LoginPhase::Started && run->ai_name == "ada" && run->session_id == "7");
    CHECK(r.said("7", "login_started|[\"acct-a\",\"mock\"]") == 1);
    // Still held while it runs: nothing is written for the waiting prompts.
    CHECK(r.s("7").sign_in_held && r.s("7").open_turn == 0);

    r.run_login();
    // It ran in ada's wall, as her seat, under the connection bound to her session.
    CHECK(r.login->runs == 1);
    CHECK(r.wall.requests.size() == 1 && r.wall.requests[0].seat_name == "ada");
    CHECK(!r.login->last.unwalled && r.login->last.argv.front() == "/fake/wall" &&
          r.login->last.argv.back() == "/bin/driver");
    // Every whole line went to the words, which keep the link and the code (sign_in_words.star login_line).
    CHECK(r.said("7", "login_line|[\"mock\",\"Starting sign-in\"]") == 1);
    CHECK(r.said("7", "login_line|[\"mock\",\"Open https://auth.example.com/device\"]") == 1);
    CHECK(r.said("7", "login_line|[\"mock\",\"Enter the code WXYZ-1234\"]") == 1);
    CHECK(run->phase == eng::LoginPhase::Landed && run->lines == 3);
    CHECK(r.said("7", "login_ended|[\"acct-a\",\"\",\"landed\",\"\"]") == 1);
    // Signed in: held no more, the account signed in, one turn opened, the oldest waiting prompt; the rest wait.
    CHECK(!r.s("7").sign_in_held && !r.mgr->account_signed_out("acct-a"));
    CHECK(r.s("7").open_turn == 2);
    CHECK(r.s("7").queue.size() == 1 && r.s("7").queue.front().text == "q-later");
    // Its connection is closed with it.
    CHECK(r.unbound.size() == 1 && !r.coord.is_connection_active(run->conn));
}

// A login that does not land leaves the account signed out and the session held (v1: signInExited, hub.cpp:4454-4462,
// signs nothing in); the person is told how it ended, and may ask again.
void failed_or_cancelled_login_keeps_the_hold() {
    {
        Rig r("fails");
        r.add("7", "ada", "acct-a");
        r.held("7", {"q-waits"});
        r.login->exit_code = 1;
        CHECK(r.route->sign_in("7").is_ok());
        r.run_login();
        const eng::LoginRun* run = r.route->logins().run("acct-a");
        CHECK(run != nullptr && run->phase == eng::LoginPhase::Failed);
        CHECK(r.said("7", "login_ended|[\"acct-a\",\"\",\"failed\",\"login_exit_detail|[1,false]\"]") == 1);
        CHECK(r.s("7").sign_in_held && r.mgr->account_signed_out("acct-a") && r.s("7").open_turn == 0);
        CHECK(r.s("7").queue.size() == 1);
        // Asked again: a new run.
        r.login->exit_code = 0;
        CHECK(r.route->sign_in("7").is_ok());
        r.run_login();
        CHECK(r.route->logins().run("acct-a")->phase == eng::LoginPhase::Landed);
        CHECK(!r.s("7").sign_in_held && r.s("7").open_turn == 2);
    }
    {
        Rig r("cancelled");
        r.add("7", "ada", "acct-a");
        r.held("7");
        r.login->hold_until_cancelled = true;
        CHECK(r.route->sign_in("7").is_ok());
        CHECK(r.route->logins().cancel("acct-a"));
        (void)r.coord.run_next_manual_work();
        (void)r.runner->drain_stream_chunks();
        (void)r.coord.drain_completions();
        const eng::LoginRun* run = r.route->logins().run("acct-a");
        CHECK(run != nullptr && run->phase == eng::LoginPhase::Cancelled);
        CHECK(r.said("7", "login_ended|[\"acct-a\",\"\",\"cancelled\",\"\"]") == 1);
        CHECK(r.s("7").sign_in_held && r.mgr->account_signed_out("acct-a"));
        CHECK(!r.route->logins().cancel("acct-a"));
    }
}

// One login per account at a time (v1 needSignIn returns while a flow is live, hub.cpp:4221-4224): a second /signin,
// from this session or another on the account, starts nothing.
void one_login_per_account() {
    Rig r("one");
    r.add("7", "ada", "acct-a");
    r.add("8", "ada", "acct-a");
    r.held("7");
    CHECK(r.route->sign_in("7").is_ok());
    CHECK(r.route->sign_in("8").is_ok());
    CHECK(r.said("8", "login_running|[\"acct-a\"]") == 1);
    CHECK(r.coord.running_job_count() == 1);
    CHECK(r.unbound.size() == 1);  // the second's connection, never used
    r.run_login();
    CHECK(r.login->runs == 1);
    CHECK(!r.mgr->account_signed_out("acct-a"));
}

// What cannot start says why and starts nothing: Claude's login is the vault's (not run here), and a seat the runner
// does not know (its identity is the bound connection's alone) is refused by the runner.
void what_cannot_start_says_so() {
    {
        Rig r("claude");
        r.add("7", "ada", "acct-c", drv::Harness::Claude);
        CHECK(r.route->sign_in("7").is_ok());
        CHECK(r.said("7", "login_unavailable|[\"acct-c\",\"claude\",\"no-login\"]") == 1);
        CHECK(r.route->logins().run("acct-c") == nullptr && r.coord.running_job_count() == 0);
    }
    {
        Rig r("unbound");
        r.add("7", "ada", "acct-a");
        r.held("7");
        r.route = nullptr;
        // A route whose bind hands out a connection the seat lookup never bound.
        eng::SignInRoute::Env env;
        env.drivers = r.mgr.get();
        env.words = [](std::string_view fn, const std::string& args) -> std::optional<std::string> {
            return std::string(fn) + "|" + args;
        };
        env.bind = [&r](const std::string&, const std::string&) -> std::optional<eng::AsyncConnectionTag> {
            return r.coord.open_connection(77);
        };
        env.unbind = [&r](eng::AsyncConnectionTag c) { r.unbound.push_back(c.connection_id); };
        eng::SignInLogins::Hooks hooks;
        hooks.submit = [&r](eng::WalledRunRequest req, eng::WalledRunCallback done, std::uint64_t* id) {
            return r.runner->submit(std::move(req), std::move(done), id);
        };
        eng::SignInRoute route(std::move(env), std::move(hooks));
        CHECK(route.sign_in("7").is_ok());
        CHECK(route.logins().run("acct-a")->phase == eng::LoginPhase::Failed);
        CHECK(r.said("7", "login_unavailable|[\"acct-a\",\"mock\",\"wall refused") == 1);
        CHECK(r.unbound.size() == 1 && r.unbound[0] == 77);
        CHECK(r.coord.running_job_count() == 0 && r.login->runs == 0);
        CHECK(r.s("7").sign_in_held);
    }
}

// /account <name or email>: this session's own account signs in (v1 window.star:1286-1287, the switch signs in first);
// any other is the window's switch.
void account_command_signs_in_its_own_account() {
    Rig r("account");
    r.accounts["acct-a"] = {"mock", "Pat@Example.com"};
    r.add("7", "ada", "acct-a");
    r.held("7");
    CHECK(r.route->account("7", "acct-b").is_ok());
    CHECK(r.said("7", "account_not_this|[\"acct-a\"]") == 1 && r.coord.running_job_count() == 0);
    CHECK(r.route->account("7", "pat@example.com").is_ok());
    CHECK(r.coord.running_job_count() == 1);
    r.run_login();
    CHECK(!r.mgr->account_signed_out("acct-a"));
}

// v1's two branches for the person's prompt while held (hub.cpp:2770-2776, needsVerifiedLogin 3830-3835; supervisor.cpp:
// 927-932), answered by the engine for the drivers layer, and v1's words for the refusal.
void the_held_prompt_takes_v1s_branch() {
    Rig r("branch");
    r.accounts["acct-v"] = {"claude", "pat@example.com"};
    r.accounts["acct-c"] = {"claude", ""};
    r.accounts["acct-x"] = {"codex", ""};
    drv::SessionConfig c;
    c.session_id = "7";
    c.harness = drv::Harness::Claude;
    c.account = "acct-v";
    // v1 refuses a Claude account with an email. v2 runs no Claude login here yet, so refusing would leave the
    // session no way out: the prompt starts a driver again (sign_in_route.cpp branch()).
    CHECK(r.route->branch(c) == Branch::StartsAgain);
    c.account = "acct-c";
    CHECK(r.route->branch(c) == Branch::StartsAgain);
    r.primary.insert("7");
    CHECK(r.route->branch(c) == Branch::StartsAgain);  // Claude does not sign in through this route yet
    c.harness = drv::Harness::Codex;
    c.account = "acct-x";
    CHECK(r.route->branch(c) == Branch::Refused);  // the primary chat on an account that signs in through nexus
    c.session_id = "8";
    CHECK(r.route->branch(c) == Branch::StartsAgain);

    // Through the real manager: the primary chat refuses, with v1's words; a non-primary session starts again.
    r.add("7", "ada", "acct-x", drv::Harness::Mock);
    r.add("9", "bob", "acct-y", drv::Harness::Mock);
    r.held("7");
    std::uint64_t turn = 0;
    const drv::Status refused = r.mgr->submit_prompt("7", "q-refused", &turn, false, r.now + 20);
    CHECK(!refused.is_ok() && refused.message() == drv::DriverSessionManager::kSignedOutPersonRefused);
    r.route->tell_refused("7");
    CHECK(r.said("7", "prompt_refused|[\"acct-x\",\"\"]") == 1);
    CHECK(r.s("7").sign_in_held);
    r.held("9");
    const std::size_t spawns = r.host.spawned_specs().size();
    CHECK(r.mgr->submit_prompt("9", "q-again", &turn, false, r.now + 20).is_ok());
    CHECK(!r.s("9").sign_in_held && r.s("9").open_turn == 2 && r.host.spawned_specs().size() == spawns + 1);
    CHECK(r.mgr->account_signed_out("acct-y"));
    // A Claude account with an email: v1 names it by its email.
    r.accounts["acct-x"] = {"claude", "pat@example.com"};
    r.route->tell_refused("7");
    CHECK(r.said("7", "prompt_refused|[\"acct-x\",\"pat@example.com\"]") == 1);
}

// The bus's holds follow the drivers layer (v1 holdReason, hub.cpp:2091-2095): every session on a signed-out account,
// held or not, by its bus id with its account; none once the login lands.
void bus_holds_follow_the_account() {
    Rig r("bus");
    r.add("7", "ada", "acct-a");
    r.add("8", "ada", "acct-a");
    r.add("9", "bob", "acct-b");
    r.add("x-1", "bob", "acct-a");  // no bus id: never a bus hold
    CHECK(eng::SignInRoute::signed_out_sessions(*r.mgr)["ada"].empty());
    r.held("7");
    auto out = eng::SignInRoute::signed_out_sessions(*r.mgr);
    CHECK(out["ada"].size() == 2 && out["ada"][7] == "acct-a" && out["ada"][8] == "acct-a");
    CHECK(out.count("bob") == 1 && out["bob"].empty());
    CHECK(r.route->sign_in("7").is_ok());
    r.run_login();
    out = eng::SignInRoute::signed_out_sessions(*r.mgr);
    CHECK(out["ada"].empty() && out["bob"].empty());
}

struct Case {
    const char* name;
    void (*fn)();
};

const Case kCases[] = {
    {"login_lines_are_device_flows", login_lines_are_device_flows},
    {"signin_runs_the_login_and_its_landing_signs_in", signin_runs_the_login_and_its_landing_signs_in},
    {"failed_or_cancelled_login_keeps_the_hold", failed_or_cancelled_login_keeps_the_hold},
    {"one_login_per_account", one_login_per_account},
    {"what_cannot_start_says_so", what_cannot_start_says_so},
    {"account_command_signs_in_its_own_account", account_command_signs_in_its_own_account},
    {"the_held_prompt_takes_v1s_branch", the_held_prompt_takes_v1s_branch},
    {"bus_holds_follow_the_account", bus_holds_follow_the_account},
};

}  // namespace

int main(int argc, char** argv) {
    int ran = 0;
    for (const Case& c : kCases) {
        if (argc > 1 && std::strcmp(argv[1], c.name) != 0) continue;
        c.fn();
        ++ran;
        std::printf("  PASS %s\n", c.name);
    }
    if (ran == 0) {
        std::fprintf(stderr, "no case named %s\n", argc > 1 ? argv[1] : "");
        return 1;
    }
    std::printf("app_engine_sign_in_route_test: %d cases, %d checks\n", ran, g_checks);
    return 0;
}
