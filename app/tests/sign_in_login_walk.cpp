// A seeded walk binding app/engine/models/SignInLogin.tla to the real objects (roadmap row 2.5, part 4): SignInRoute
// and SignInLogins over the real WalledProcessRunner and AsyncJobCoordinator (manual executor, a scripted process
// backend: no OS process, no clock, no thread, no sleep) and the real DriverSessionManager (in-memory store, mock
// drivers). After every step it records the code's own state, read back from the objects: each account's latest run's
// phase (SignInLogins::run), the runs the coordinator holds for it whose end it has not handed back yet
// (AsyncJobCoordinator::snapshot_jobs), whether
// the account is signed out (DriverSessionManager::account_signed_out) and whether its session is held (sign_in_held).
// TLC checks the trace against the model (SignInLoginTrace).
//
//   sign_in_login_walk SEED STEPS OUT.tla [--faulty-mismatch | --faulty-disabled-step]
#include "app/drivers/protocol.h"
#include "app/drivers/sessions.h"
#include "app/engine/sign_in_route.h"
#include "app/store/fs.h"
#include "app/store/store.h"
#include "walk.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace drv = nexus::app::drivers;
namespace eng = nexus::app::engine;
namespace st = nexus::app::store;
namespace cp = nexus::core::platform;

[[noreturn]] void fail_walk(const char* msg) {
    std::fprintf(stderr, "sign_in_login_walk FAIL: %s\n", msg);
    std::exit(1);
}

drv::Status pass_through_wall(const drv::SessionConfig&, const drv::HarnessLaunchOptions&, std::vector<std::string>&,
                              std::vector<int>&) {
    return drv::Status::ok();
}

class WalkWall final : public eng::SeatWallBuilder {
public:
    cp::Status wrap_seat_argv(const eng::SeatWallRequest& req, std::vector<std::string>& argv,
                              std::vector<std::string>&, std::vector<int>&) const override {
        std::vector<std::string> wrapped = {"/walk/wall", "--seat", req.seat_name, "--"};
        wrapped.insert(wrapped.end(), argv.begin(), argv.end());
        argv = std::move(wrapped);
        return cp::Status{};
    }
};

// The mock drivers, with a line said to ONE of them (the plain mock host says each line to every driver).
class OneHost final : public drv::ProcessHost {
public:
    drv::Status spawn(const drv::HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                      std::unique_ptr<drv::ProcessHandle>& out) override {
        std::unique_ptr<drv::ProcessHandle> h;
        drv::Status s = inner_.spawn(spec, preserve_fds, h);
        if (s.is_ok()) out = std::make_unique<Handle>(*this, std::move(h));
        return s;
    }
    void say(std::int64_t pid, std::string line) { pending_[pid].push_back(std::move(line)); }

private:
    class Handle final : public drv::ProcessHandle {
    public:
        Handle(OneHost& host, std::unique_ptr<drv::ProcessHandle> h) : host_(host), h_(std::move(h)) {}
        drv::Status write_line(std::string_view line) override { return h_->write_line(line); }
        drv::Status close_stdin() override { return h_->close_stdin(); }
        drv::Status read_lines(int t, std::vector<std::string>& lines, bool& eof) override {
            drv::Status s = h_->read_lines(t, lines, eof);
            auto& q = host_.pending_[h_->pid()];
            for (auto& line : q) lines.push_back(std::move(line));
            q.clear();
            return s;
        }
        drv::ProcessExit poll_exit() override { return h_->poll_exit(); }
        drv::Status terminate(bool force) override { return h_->terminate(force); }
        std::int64_t pid() const override { return h_->pid(); }

    private:
        OneHost& host_;
        std::unique_ptr<drv::ProcessHandle> h_;
    };
    drv::MockProcessHost inner_;
    std::map<std::int64_t, std::vector<std::string>> pending_;
};

// Each seat's next login: how it ends, and what it prints first.
class ScriptedLogin final : public eng::WalledProcessBackend {
public:
    std::map<std::string, int> exit_for_seat;  // by seat; absent: 0

    cp::Status execute(const eng::WalledPreparedSpawn& prepared,
                       const std::vector<std::pair<std::string, nexus::app::vault::SecretBytes>>&, std::uint64_t,
                       const std::atomic<bool>& cancel_requested, const eng::WalledBackendCallbacks& cb,
                       eng::WalledBackendOutcome& out) override {
        if (cb.on_spawned) cb.on_spawned();
        bool killed = false;
        if (cb.register_live_cancel && !cb.register_live_cancel([&killed] { killed = true; })) killed = true;
        const std::string seat = prepared.argv.size() > 2 ? prepared.argv[2] : std::string();
        out.launched = true;
        if (cb.on_raw_chunk) cb.on_raw_chunk(eng::WalledStreamKind::Stdout, "Open https://auth.example.com/device\n");
        if (killed || cancel_requested.load()) {
            out.cancelled = true;
            out.signaled = true;
            out.exit_code = 9;
        } else {
            const auto it = exit_for_seat.find(seat);
            out.exit_code = it == exit_for_seat.end() ? 0 : it->second;
        }
        if (cb.clear_live_cancel) cb.clear_live_cancel();
        return cp::Status{};
    }
};

struct Account {
    const char* name;     // the model's name
    const char* account;  // the code's account
    const char* session;  // its one session (a bus id)
    const char* ai;
};
constexpr std::array<Account, 2> kAccounts = {{{"a", "acct-a", "1", "xavi"}, {"b", "acct-b", "2", "yuki"}}};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "mismatch" && args.faulty != "disabled-step") {
        std::fprintf(stderr, "sign_in_login_walk: unknown fault '%s'\n", args.faulty.c_str());
        return 1;
    }
    bool fault_reached = false;

    std::error_code ec;
    const fs::path base = fs::current_path() / "sign-in-login-walk";
    fs::remove_all(base, ec);
    for (const auto& acct : kAccounts) fs::create_directories(base / "work" / acct.ai, ec);

    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    if (!st::Store::open(mem, "sign-in-login-walk", st::OpenOptions{}, store).is_ok()) fail_walk("store");
    OneHost host;
    std::unique_ptr<drv::DriverSessionManager> mgr;
    if (!drv::DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok()) fail_walk("manager");
    mgr->set_wall_wrapper(pass_through_wall);
    mgr->set_admin_authority([](const std::string&) { return true; });
    mgr->set_driver_log([](std::string_view) {});
    for (const auto& acct : kAccounts) {
        drv::SessionConfig cfg;
        cfg.session_id = acct.session;
        cfg.ai_name = acct.ai;
        cfg.account = acct.account;
        cfg.harness = drv::Harness::Mock;
        cfg.binary = "/bin/driver";
        cfg.project_dir = (base / "work" / acct.ai).string();
        cfg.include_project_tools = false;
        if (!mgr->create_or_update_session(cfg).is_ok()) fail_walk("session");
    }

    eng::AsyncJobCoordinator coord(/*manual_executor=*/true);
    WalkWall wall;
    auto backend = std::make_shared<ScriptedLogin>();
    std::map<std::uint64_t, std::pair<std::string, std::string>> bound;
    eng::WalledRunnerConfig rcfg;
    rcfg.state_dir = base.string();
    rcfg.wall_builder = &wall;
    rcfg.backend = backend;
    rcfg.clock_ms = [] { return std::uint64_t{1000}; };
    rcfg.seat_lookup = [&](std::string_view ai, eng::AsyncConnectionTag conn) -> std::optional<eng::WalledSeatConfig> {
        const auto it = bound.find(conn.connection_id);
        if (it == bound.end() || it->second.first != ai) return std::nullopt;
        eng::WalledSeatConfig seat;
        seat.seat_name = std::string(ai);
        seat.session_id = it->second.second;
        seat.rw_roots = {(base / "work" / std::string(ai)).string()};
        return seat;
    };
    eng::WalledProcessRunner runner(coord, rcfg);

    std::uint64_t next_conn = 500;
    // The seat a bind refuses (its connection left unbound): the runner then refuses the start.
    std::string refuse_bind_for;
    eng::SignInRoute::Env env;
    env.drivers = mgr.get();
    env.words = [](std::string_view fn, const std::string&) -> std::optional<std::string> { return std::string(fn); };
    env.bind = [&](const std::string& ai, const std::string& sid) -> std::optional<eng::AsyncConnectionTag> {
        const eng::AsyncConnectionTag conn = coord.open_connection(next_conn++);
        if (ai != refuse_bind_for) bound[conn.connection_id] = {ai, sid};
        return conn;
    };
    env.unbind = [&](eng::AsyncConnectionTag conn) {
        bound.erase(conn.connection_id);
        coord.on_connection_closed(conn.connection_id);
    };
    env.now_ms = [] { return std::uint64_t{1000}; };
    eng::SignInLogins::Hooks hooks;
    hooks.submit = [&](eng::WalledRunRequest req, eng::WalledRunCallback done, std::uint64_t* id) {
        return runner.submit(std::move(req), std::move(done), id);
    };
    hooks.cancel_job = [&](std::uint64_t id) { return coord.cancel_job(id); };
    eng::SignInRoute route(std::move(env), std::move(hooks));
    // Neither session is a primary chat nor on a Claude account with an email: v1's supervisor branch.
    mgr->set_held_prompt_branch([&](const drv::SessionConfig& c) { return route.branch(c); });

    // The code's state, read back.
    auto phase_of = [&](const Account& acct) -> std::string {
        const eng::LoginRun* run = route.logins().run(acct.account);
        return run == nullptr ? "none" : eng::login_phase_name(run->phase);
    };
    // A run the coordinator still holds for the account: its end not yet handed back to the loop (running, or ended
    // off the loop with its completion still queued).
    auto live_of = [&](const Account& acct) {
        int n = 0;
        for (const auto& job : coord.snapshot_jobs()) {
            if (job.session_id != acct.session || job.replies_delivered != 0) continue;
            if (job.state == eng::AsyncJobState::conn_closed || job.state == eng::AsyncJobState::ai_stopped ||
                job.state == eng::AsyncJobState::engine_closed) {
                continue;
            }
            ++n;
        }
        return n;
    };
    auto held_of = [&](const Account& acct) { return mgr->session(acct.session)->sign_in_held; };

    std::vector<std::string> records;
    auto emit = [&](const char* op, const Account* acct) {
        auto per_account = [&](auto get) {
            std::string s = "[";
            for (std::size_t i = 0; i < kAccounts.size(); ++i) {
                if (i) s += ", ";
                s += std::string(kAccounts[i].name) + " |-> " + get(kAccounts[i]);
            }
            return s + "]";
        };
        std::string rec = "[op |-> \"" + std::string(op) + "\", account |-> \"" +
                          std::string(acct ? acct->name : "a") + "\"";
        rec += ", phase |-> " + per_account([&](const Account& x) { return "\"" + phase_of(x) + "\""; });
        rec += ", live |-> " + per_account([&](const Account& x) { return std::to_string(live_of(x)); });
        rec += ", signedOut |-> " +
               per_account([&](const Account& x) { return walk::boolean(mgr->account_signed_out(x.account)); });
        bool corrupt = false;
        if (args.faulty == "mismatch" && acct != nullptr && std::string(op) == "refuse" && !fault_reached) {
            corrupt = true;
            fault_reached = true;
        }
        rec += ", held |-> " + per_account([&](const Account& x) {
                   const bool h = held_of(x);
                   return walk::boolean(corrupt && &x == acct ? !h : h);
               });
        rec += "]";
        records.push_back(std::move(rec));
    };
    emit("init", nullptr);

    std::uint64_t now = 1000;
    auto poll = [&](const Account& acct) {
        for (int i = 0; i < 4; ++i) (void)mgr->poll_session(acct.session, 0, now);
    };

    // A driver on the account refuses its login. With no turn open the person's prompt opens one first: on a held
    // session that is v1's supervisor branch, recorded as its own step.
    auto refuse = [&](const Account& acct) {
        if (mgr->session(acct.session)->open_turn == 0) {
            const bool was_held = held_of(acct);
            std::uint64_t turn = 0;
            if (!mgr->submit_prompt(acct.session, "walk prompt", &turn, false, now).is_ok() || turn == 0) {
                fail_walk("the person's prompt opened no turn");
            }
            if (was_held) emit("person_again", &acct);
        }
        drv::proto::Error e;
        e.turn = mgr->session(acct.session)->open_turn;
        e.code = drv::proto::ErrorCode::NoCredential;
        e.cause = "The named account needs a provider sign-in.";
        if (mgr->driver_pid(acct.session) <= 0) fail_walk("no driver to refuse");
        host.say(mgr->driver_pid(acct.session), drv::proto::encode_driver_message(e));
        poll(acct);
        if (!held_of(acct)) fail_walk("the refusal did not hold the session");
        emit("refuse", &acct);
    };

    auto start = [&](const Account& acct, bool refused_seat) {
        const bool was_live = eng::login_phase_live(route.logins().run(acct.account)
                                                        ? route.logins().run(acct.account)->phase
                                                        : eng::LoginPhase::Failed);
        refuse_bind_for = refused_seat ? acct.ai : std::string();
        if (!route.sign_in(acct.session).is_ok()) fail_walk("sign_in");
        refuse_bind_for.clear();
        if (was_live) {
            emit("already", &acct);
        } else {
            const eng::LoginRun* run = route.logins().run(acct.account);
            if (run == nullptr) fail_walk("no run recorded");
            emit(run->phase == eng::LoginPhase::Failed ? "start_refused" : "start", &acct);
        }
    };

    // The oldest queued login runs (the coordinator's order): its output and its end come back on the loop.
    auto run_next = [&](int exit_code) {
        std::map<std::string, std::string> before;
        std::map<std::string, std::uint64_t> lines_before;
        for (const auto& acct : kAccounts) {
            before[acct.name] = phase_of(acct);
            const eng::LoginRun* r = route.logins().run(acct.account);
            lines_before[acct.name] = r ? r->lines : 0;
            backend->exit_for_seat[acct.ai] = exit_code;
        }
        if (!coord.run_next_manual_work()) return;
        // Its lines first (the runner's stream, on the loop), then its end.
        (void)runner.drain_stream_chunks();
        for (const auto& acct : kAccounts) {
            const eng::LoginRun* r = route.logins().run(acct.account);
            if (r != nullptr && r->lines > lines_before[acct.name]) emit("output", &acct);
        }
        (void)coord.drain_completions();
        for (const auto& acct : kAccounts) {
            const eng::LoginRun* r = route.logins().run(acct.account);
            if (r == nullptr || eng::login_phase_live(r->phase) || !eng::login_phase_live(
                    before[acct.name] == "started" ? eng::LoginPhase::Started
                    : before[acct.name] == "output" ? eng::LoginPhase::Output : eng::LoginPhase::Failed)) {
                continue;
            }
            const char* end = r->phase == eng::LoginPhase::Landed ? "land"
                              : r->phase == eng::LoginPhase::Cancelled ? "cancel" : "fail";
            emit(end, &acct);
        }
    };

    walk::Random rnd(args.seed);
    int steps = 0;
    int guard = 0;
    while (steps < args.steps && guard++ < args.steps * 20) {
        const Account& acct = kAccounts[rnd.below(static_cast<unsigned>(kAccounts.size()))];
        const std::size_t size_before = records.size();
        switch (rnd.below(6)) {
            case 0: refuse(acct); break;
            case 1: start(acct, false); break;
            case 2: start(acct, rnd.below(4) == 0); break;
            case 3: run_next(0); break;
            case 4: run_next(1); break;
            case 5: {
                const eng::LoginRun* r = route.logins().run(acct.account);
                if (r != nullptr && eng::login_phase_live(r->phase) && route.logins().cancel(acct.account)) {
                    (void)coord.drain_completions();
                    if (route.logins().run(acct.account)->phase != eng::LoginPhase::Cancelled) fail_walk("cancel");
                    emit("cancel", &acct);
                }
                break;
            }
        }
        steps += static_cast<int>(records.size() - size_before);
        ++now;
    }
    if (args.faulty == "disabled-step") {
        // A landing of an account with no live run: the model has no such step.
        for (const auto& acct : kAccounts) {
            const eng::LoginRun* r = route.logins().run(acct.account);
            if (r == nullptr || !eng::login_phase_live(r->phase)) {
                emit("land", &acct);
                fault_reached = true;
                break;
            }
        }
    }
    if (!args.faulty.empty() && !fault_reached) {
        std::fprintf(stderr, "sign_in_login_walk: fault '%s' was never reached\n", args.faulty.c_str());
        return 1;
    }
    coord.shutdown();
    mgr->shutdown();
    fs::remove_all(base, ec);
    return walk::write(args.out, "SignInLoginTraceData", records, "") ? 0 : 1;
}
