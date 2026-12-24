// When Claude accounts' verified sign-ins are renewed, and who waits for the answer: the loop's book of
// claude_renewer.h's runs, as v1.0.80's server keeps it (src/server/server.cpp renewLogins, src/server/login_life.h
// RenewAsked). Model: models/ClaudeRenewals.tla, bound to this code by app/tests/claude_renewals_walk.cpp.
//
//   - An account in use (a driver runs on it) is looked at every minute; one nobody uses when it is next used.
//   - A driver's refused token is no lost login: its account is renewed at once, though not due (forced), and only the
//     answer asks the person to sign in. Every refusal is answered: by the run asked for it, or by the one already
//     running when it came. A run that ends with no answer (the endpoint not reached) leaves it owed, asked again at
//     the minute's pace. When kMaxAnswers answers came within kWindowMs of each other, a further refusal is the
//     login's end: the token the provider gives is refused too.
//   - A start that finds the stored token ended is owed an answer in the same way.
//   - While a run is on an account, or an answer is owed, nothing starts on the account's token (waits): a renewal
//     ends the token it replaces.
// v1 runs one helper at a time for all accounts; here each account has its own run. Nothing is stored: a server that
// starts again looks at each account in use at once. Pure, on the engine's loop; time is an argument.
#pragma once

#include "app/engine/claude_renewer.h"

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::engine {

class ClaudeRenewals {
public:
    static constexpr std::uint64_t kLookMs = 60ULL * 1000;         // v1 kRenewCheckMs
    static constexpr std::uint64_t kWindowMs = 10ULL * 60 * 1000;  // v1 RenewAsked
    static constexpr int kMaxAnswers = 2;
    static constexpr int kDeferredTell = 5;                        // v1 kRenewDeferredTell

    struct Use {
        std::string account;
        bool busy = false;  // work runs on the account's token: a turn, a start, a background agent
    };
    struct Run {
        std::string account;
        bool busy = false;
        bool forced = false;
    };
    // What a run's end means for the account's sessions.
    enum class Then : std::uint8_t {
        nothing,
        go_on,    // what came while the run was out goes on; nobody was owed an answer, and no hold is lifted
        release,  // the stored token works: every hold for the login is lifted and what waited goes; after a renewal
                  // drivers older than it end at their next turn
        sign_in,  // the login is lost: the person signs in again
    };
    struct Ended {
        Then then = Then::nothing;
        // The log is told: the first time an account's runs end so, and after kDeferredTell deferrals in a row.
        bool tell = false;
    };

    // A driver's token on `account` was refused. True: a renewal answers it. False: the login's end.
    bool refused(const std::string& account, std::uint64_t now_ms);
    // A start found `account`'s stored token ended: a run is wanted now, and the start waits for its answer.
    void ended_token(const std::string& account);
    // A start was given a token of `account`'s verified sign-in, or a sign-in was stored: it has one.
    void has_sign_in(const std::string& account);
    // A sign-in was stored for `account`: what waited goes on; the answer of a run still out is about the login before.
    void signed_in(const std::string& account);

    // Whether nothing may start on `account`'s token now.
    bool waits(const std::string& account) const;

    // The runs to start now, each marked running. `uses`: the accounts a driver runs on.
    std::vector<Run> due(const std::vector<Use>& uses, std::uint64_t now_ms);
    // Whether due would look at any account at `now_ms` whatever the uses are: something was asked and not yet tried.
    bool urgent() const;
    // The run for `account` ended.
    Ended ended(const std::string& account, RenewalOutcome outcome, std::uint64_t now_ms);

    struct View {
        bool running = false, forced = false, asked = false, owed = false, caught = false, start = false;
        bool replaced = false;
        int answers = 0;  // within the window at that time
    };
    View view(const std::string& account, std::uint64_t now_ms) const;  // the walk's

private:
    struct Account {
        bool running = false;
        bool forced = false;    // the run was asked by a refusal
        bool asked = false;     // a refusal wants a run now
        bool owed = false;      // a refusal's run ended with no answer: again at the minute's pace
        bool caught = false;    // a refusal came while a run was out: that run answers it
        bool start = false;     // a start waits for an answer
        bool start_now = false;  // and no run was tried for it yet
        bool none = false;      // the last run found no verified sign-in, and none was seen since
        bool replaced = false;  // a sign-in was stored while a run was out
        std::uint64_t next_ms = 0;
        std::uint64_t last_answer_ms = 0;
        int answers = 0;
        int deferred = 0;
        RenewalOutcome told = RenewalOutcome::not_due;
    };
    std::map<std::string, Account> accounts_;
};

}  // namespace nexus::app::engine
