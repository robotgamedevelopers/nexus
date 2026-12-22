// The vendor's login run for an account (roadmap row 2.5, t-sp-sign-in, part 4): the engine's half of v1.0.80's sign-in
// runner (src/server/signin_runner.h, started by the hub's start hook, src/server/server.cpp:1365-1426).
//
// One login runs per account at a time (v1 SignInDesk: needSignIn returns while a flow is live, hub.cpp:4221-4241). It
// runs off the engine loop through the walled runner (walled_runner.h), in the wall of the seat whose session asked,
// under a connection the engine bound to that seat and session: its identity is the connection's, never a request's
// (rule 4). Its states:
//
//   started -> output* -> landed | failed | cancelled
//
//   started    the run was submitted; nothing printed yet.
//   output     it printed a whole line (its link or its code), handed to the person through Hooks::output.
//   landed     it exited 0, unsignalled, neither cut by its deadline, cancelled nor stopped: the login is the vendor's
//              own and the account is signed in (v1: the helper's successful exit, then Hub::signInEnrolled; the
//              landing is Hooks::ended, where the engine calls DriverSessionManager::clear_account_sign_in_hold).
//   failed     anything else that ended it: an exit status, a signal, its deadline, the AI stopped, a refused start.
//   cancelled  cancel(account) (v1 SignInRunner::stop, the hub's stop hook).
//
// The three ends are final: a new login for the account is a new run. Output after an end is never handed on (the
// walled runner retires a run's stream at its completion). Nothing here waits or runs a program; every callback runs
// on the engine loop. The model is app/engine/models/SignInLogin.tla, bound to this code by
// app/tests/sign_in_login_walk.cpp.
#pragma once

#include "app/engine/walled_runner.h"

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::engine {

enum class LoginPhase : std::uint8_t { Started, Output, Landed, Failed, Cancelled };

const char* login_phase_name(LoginPhase phase) noexcept;
inline bool login_phase_live(LoginPhase phase) noexcept {
    return phase == LoginPhase::Started || phase == LoginPhase::Output;
}

struct LoginStart {
    std::string account;     // the account signed in: the session's, from the server's own records
    std::string provider;    // its harness's name, for the words
    std::string ai_name;     // the seat whose wall the login runs in
    std::string session_id;  // the session the person asked on: where the words go
    AsyncConnectionTag conn; // the engine's connection bound to (ai_name, session_id): the runner's identity
    std::vector<std::string> argv;       // the vendor's login line (drivers::build_launch_spec, opts.login)
    std::vector<std::string> server_env; // NAME=VALUE, the login's environment (HOME and the vendor's own)
    std::uint64_t timeout_ms = 0;        // 0: no deadline but cancel, the AI's stop and the engine's close
};

struct LoginRun {
    std::uint64_t id = 0;
    std::string account;
    std::string provider;
    std::string ai_name;
    std::string session_id;
    AsyncConnectionTag conn;
    std::uint64_t job_id = 0;
    LoginPhase phase = LoginPhase::Started;
    std::uint64_t lines = 0;  // whole lines handed on
};

class SignInLogins {
public:
    struct Hooks {
        // The walled runner's submit (WalledProcessRunner::submit).
        std::function<core::platform::Status(WalledRunRequest, WalledRunCallback, std::uint64_t*)> submit;
        // Cancels one running job (AsyncJobCoordinator::cancel_job): its completion then says cancelled.
        std::function<bool(std::uint64_t job_id)> cancel_job;
        // A whole line the login printed (redacted by the runner), on the loop. The person sees what the words keep.
        std::function<void(const LoginRun&, std::string_view line)> output;
        // The run ended (landed, failed or cancelled), on the loop, once.
        std::function<void(const LoginRun&, const WalledRunResult&)> ended;
    };

    explicit SignInLogins(Hooks hooks);

    enum class Begun : std::uint8_t { Started, AlreadyRunning, Refused };
    // Starts the account's login unless one runs for it. Refused: the runner refused it (why says so); the run is
    // then recorded failed, and Hooks::ended is not called (the caller words the refusal).
    Begun start(LoginStart start, std::string* why);
    // Cancels the account's live login; false when none runs.
    bool cancel(std::string_view account);

    // The account's latest run, any phase; nullptr when it never had one.
    const LoginRun* run(std::string_view account) const;
    const std::map<std::string, LoginRun, std::less<>>& runs() const { return runs_; }

    // The tool name every login run carries in the job coordinator.
    static constexpr std::string_view kToolName = "nexus.sign_in";

private:
    void on_chunk(std::uint64_t id, std::string_view chunk);
    void on_done(std::uint64_t id, WalledRunResult result);
    LoginRun* find(std::uint64_t id);

    Hooks hooks_;
    std::uint64_t next_id_ = 1;
    std::map<std::string, LoginRun, std::less<>> runs_;  // per account: its latest run
    std::map<std::uint64_t, std::string> partial_;       // a live run's line not yet ended
};

}  // namespace nexus::app::engine
