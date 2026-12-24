// The engine's side of the sign-in (roadmap row 2.5, t-sp-sign-in, part 4), as v1.0.80 does it:
//
//   - /signin, and /account naming the session's own account, start the vendor's login for the session's account in
//     its seat's wall, through the walled runner (v1: the sign-in card's claim, `/account <email>` and `nexus-server
//     config sign-in`, which reach Hub::needSignIn / requestSignIn, hub.cpp:4221-4279, and the start hook,
//     server.cpp:1365-1426). Its link or code reaches the person in the session's conversation (sign_in_words.star).
//   - The login landing (its exit 0; v1 Hub::signInEnrolled, hub.cpp:4341-4409, after the helper's successful exit)
//     signs the account in: DriverSessionManager::clear_account_sign_in_hold, which gives each session on it one turn
//     (v1 Drivers::signedIn, drivers.cpp:1678-1688).
//   - The person's prompt on a session held for its login takes v1's hub branch, refused with v1's words
//     (hub.cpp:2770-2776; needsVerifiedLogin 3830-3835), for a Claude account with an email and for the AI's primary
//     chat on an account that signs in through nexus; otherwise v1's supervisor branch, which starts a driver again
//     (supervisor.cpp:927-932), and so does any harness whose login this route does not run yet (Claude). branch() is the drivers layer's input for it (set_held_prompt_branch).
//   - Other AIs' mail and wakes to a session whose account is signed out are held on the bus with v1's reason
//     (holdReason, hub.cpp:2091-2095; deliverNote, :1900-1912): sync_bus_holds, each engine tick.
//
// Every word the person sees comes from scripts/views/sign_in_words.star. Nothing here runs a program or waits: the
// login runs off the loop (SignInLogins over WalledProcessRunner), and its output and end come back on the loop.
#pragma once

#include "app/bus/bus.h"
#include "app/drivers/sessions.h"
#include "app/engine/sign_in_login.h"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::engine {

struct SignInAccountFacts {
    std::string provider;
    std::string email;
};

class SignInRoute {
public:
    struct Env {
        drivers::DriverSessionManager* drivers = nullptr;
        // A function of scripts/views/sign_in_words.star, called with its JSON argument list; its string answer, or
        // nothing when the words could not be had (then nothing is said).
        std::function<std::optional<std::string>(std::string_view fn, const std::string& args_json)> words;
        // A connection of the engine's own, bound to (ai, session): the identity the login runs under. And its close.
        std::function<std::optional<AsyncConnectionTag>(const std::string& ai, const std::string& session_id)> bind;
        std::function<void(AsyncConnectionTag conn)> unbind;
        // The account's provider and email (accounts.json); and whether a session is its AI's primary chat.
        std::function<std::optional<SignInAccountFacts>(const std::string& account)> account;
        std::function<bool(const std::string& session_id)> is_primary;
        // The environment a driver of this session starts from (driver_base_env), which the login starts from too.
        std::function<std::map<std::string, std::string>(const drivers::SessionConfig& cfg)> base_env;
        std::function<std::uint64_t()> now_ms;
    };

    SignInRoute(Env env, SignInLogins::Hooks runner);

    // /signin on a session: starts its account's login, and says so in the session.
    drivers::Status sign_in(const std::string& session_id);
    // /account <name or email>: the session's own account signs in; another is the window's switch.
    drivers::Status account(const std::string& session_id, const std::string& named);
    // The person's prompt was refused while signed out (DriverSessionManager::kSignedOutPersonRefused): v1's words.
    void tell_refused(const std::string& session_id);
    // Which of v1's branches the person's prompt takes on a session held for its login.
    drivers::DriverSessionManager::HeldPromptBranch branch(const drivers::SessionConfig& cfg) const;
    // The bus's holds follow the driver layer's: each AI's signed-out sessions, with their accounts.
    void sync_bus_holds(bus::BusEngine& bus) const;
    // Per AI (lower-cased) its sessions on a signed-out account, by their bus id, with the account.
    static std::map<std::string, std::map<std::uint64_t, std::string>> signed_out_sessions(
        const drivers::DriverSessionManager& drivers);

    // Whether v2 runs this harness's own sign-in (wall_spec.cpp's login lines). Claude's login is kept in the vault
    // by the vault's own flow, which this route does not run yet.
    static bool signs_in(drivers::Harness harness);

    SignInLogins& logins() { return logins_; }
    const SignInLogins& logins() const { return logins_; }

private:
    void say(const std::string& session_id, std::string_view fn, const std::string& args_json);
    void on_output(const LoginRun& run, std::string_view line);
    void on_ended(const LoginRun& run, const WalledRunResult& result);
    std::string email_of(const std::string& account) const;

    Env env_;
    SignInLogins logins_;
};

}  // namespace nexus::app::engine
