// When Claude accounts' verified sign-ins are renewed, and who waits for the answer: the loop's book of
// claude_renewer.h's runs, as v1.0.80's server keeps it (src/server/server.cpp renewLogins, src/server/login_life.h
// RenewAsked). Model: models/ClaudeRenewals.tla, bound to this code by app/tests/claude_renewals_walk.cpp.
//
//   - An account in use (a driver runs on it) is looked at every minute; one nobody uses when it is next used.
//   - A driver's refused token is no lost login: its account is renewed at once, though not due (forced), and only the
//     answer asks the person to sign in. Every refusal is answered: by the run asked for it, or by the one already
//     running when it came. A run that ends with no answer (the endpoint not reached) leaves it owed, asked again at
//     the minute's pace. Only a renewal is an answer (v1 took "not due" for one, though a sibling's turn was
//     all that kept the run from renewing). When kMaxAnswers answers came within kWindowMs of each other, a further
//     refusal is the login's end: the token the provider gives is refused too.
//   - A start that finds the stored token ended is owed an answer in the same way.
//   - While a run is out or asked for, nothing opens a turn on the account's token (waits): a renewal ends the token it
//     replaces. That is seconds. An answer still owed after a run holds only those who are owed it (owes_answer): the
//     sessions whose own token was refused, and the starts with no live token; the account's others go on.
//   - A person's look at the account's usage may want a run too, and is owed nothing: a login that such a run alone finds
//     lost is the log's (v1.0.82), and no session is asked to sign in for it.
// v1 runs one helper at a time for all accounts; here each account has its own run. Nothing is stored: a server that
// starts again looks at each account in use at once. Pure, on the engine's loop; time is an argument.
#pragma once

#include "app/engine/claude_renewer.h"

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::engine {

class ClaudeRenewals {
public:
    static constexpr std::uint64_t kLookMs = 60ULL * 1000;         // v1 kRenewCheckMs
    static constexpr int kDeferredSlow = 10;                       // so many deferrals in a row: then at kSlowMs' pace
    static constexpr std::uint64_t kSlowMs = 5ULL * 60 * 1000;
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
        // The run was a person's look's alone: no driver ran on the account, and no start and no refusal waited for it. A
        // login it finds lost is the log's alone; the next start meets the same answer in the journal, with nothing sent,
        // and asks for the sign-in then.
        bool look_alone = false;
    };

    // A driver's token on `account` was refused. True: a renewal answers it. False: the login's end.
    bool refused(const std::string& account, std::uint64_t now_ms);
    // A start found `account`'s stored token ended: a run is wanted now, and the start waits for its answer.
    void ended_token(const std::string& account);
    // A person asks what the account has used (claude_usage.h) and its stored token has ended: one run is wanted now. Nothing
    // is owed: a run that ends with no answer is not tried again for it.
    void look(const std::string& account);
    // A start was given a token of `account`'s verified sign-in, or a sign-in was stored: it has one.
    void has_sign_in(const std::string& account);
    // A sign-in was stored for `account`: what waited goes on; the answer of a run still out is about the login before.
    void signed_in(const std::string& account);

    // Nobody waits on `account` any more (its sessions closed, stopped, or moved to another): what was owed an answer is not
    // tried again for its own sake.
    void nobody_waits(const std::string& account);

    // Whether a run is out for `account`, or asked for and about to be: nothing may start on its token.
    bool waits(const std::string& account) const;
    // Whether a refusal on `account`, or a start that found the stored token ended, is still owed its answer.
    bool owes_refusal(const std::string& account) const;
    bool owes_start(const std::string& account) const;

    // Whether a driver may start on `account`'s stored token now (the start gate). refused: a turn of its session was cut by
    // a refusal and is owed its going on. `token_ended` looks at the stored token, and is asked only when all else allows
    // the start; when it says so the start is owed an answer.
    bool may_start(const std::string& account, bool refused, const std::function<bool()>& token_ended);

    // The runs to start now, each marked running. `uses`: the accounts a driver runs on.
    std::vector<Run> due(const std::vector<Use>& uses, std::uint64_t now_ms);
    // Whether due would look at any account at `now_ms` whatever the uses are: something was asked and not yet tried.
    bool urgent() const;
    // The run for `account` ended.
    Ended ended(const std::string& account, RenewalOutcome outcome, std::uint64_t now_ms);

    struct View {
        bool running = false, forced = false, asked = false, owed = false, caught = false, start = false;
        bool replaced = false, start_now = false, looked = false;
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
        bool start_now = false;  // and no run was tried for it yet; or a person's look wants one
        bool looked = false;    // the run that is out was started for a look alone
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
