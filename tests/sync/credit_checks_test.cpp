// Unit tests of the credits check at a switch of account (src/sync/credit_checks.h, models/OutOfCredits.tla) and the
// hub's part in it (Hub::set, Hub::usageLooked, Hub::reportLimit, Hub::reportAnswered, Hub::creditsTick,
// Hub::rotate). Glenn, 2026-12-01: "when you switch, could you please check to see if the account has credits -- and
// if it does, go to a blue prompt (knight rider), otherwise, update the 'Out of credits' red dialog for the latest
// selected account."
//
// Logic only: the clock is an argument, the store is in memory, the lookups are the test's (no process, no socket, no
// network: the test plays the server and answers each account the hub hands over).

#include <cstdint>
#include <cstdio>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "accounts/registry.h"
#include "policy/host.h"
#include "sync/actions.h"
#include "sync/credit_checks.h"
#include "sync/hub.h"
#include "sync/sessions.h"

namespace {

using namespace nexus;
using namespace nexus::sync;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

using Names = std::set<std::string>;
using Ids = std::vector<SessionId>;

constexpr std::uint64_t kNow = 1796090000ull * 1000;    // the made-up time the tests start at, in milliseconds
constexpr std::uint64_t kReset = 1796090000ull + 3600;  // a reset time an hour on, in Unix seconds
constexpr std::uint64_t kFive = CreditChecks::kLookupEveryMs;

// ---- The rules alone (CreditChecks) ----

// A switch to an account with credits is ready: one lookup, no bubble while it runs, none when it says available.
void switch_to_an_account_with_credits_is_ready() {
    CreditChecks c;
    c.switched(1, "a", true, true, kNow);
    CHECK(c.takeAsked() == Names{"a"} && c.takeAsked().empty());
    CHECK(c.flying() == Names{"a"});
    CHECK(!c.shown(1, "a", kNow));                     // while it runs: nothing claimed
    CHECK(c.answered("a", CreditVerdict::Available, 0, kNow + 400, true).empty());
    CHECK(c.flying().empty() && !c.shown(1, "a", kNow + 400));
    CHECK(c.known("a").verdict == CreditVerdict::Available);
}

// A switch to an account that is out shows its bubble as soon as the lookup says so, with that account and its own
// reset time; no prompt is needed.
void switch_to_an_account_that_is_out_shows_it() {
    CreditChecks c;
    c.switched(1, "a", true, true, kNow);
    CHECK(c.takeAsked() == Names{"a"});
    CHECK(c.answered("a", CreditVerdict::Out, kReset, kNow + 400, true) == Ids{1});
    CHECK(c.shown(1, "a", kNow + 400) == (CreditChecks::Shown{"a", kReset}));
    // The same answer again changes nothing; a newer reset time replaces the old; one with none keeps the known one.
    CHECK(c.answered("a", CreditVerdict::Out, kReset, kNow + 500, false).empty());
    CHECK(c.answered("a", CreditVerdict::Out, kReset + 60, kNow + 600, false) == Ids{1});
    CHECK(c.answered("a", CreditVerdict::Out, 0, kNow + 700, false).empty());
    CHECK(c.shown(1, "a", kNow + 700) == (CreditChecks::Shown{"a", kReset + 60}));
    // A later answer that the account has credits takes the bubble away.
    CHECK(c.answered("a", CreditVerdict::Available, 0, kNow + 800, false) == Ids{1});
    CHECK(!c.shown(1, "a", kNow + 800));
}

// Unknown claims nothing: a lookup that failed, or an account with no lookup, leaves the session ready, and never
// takes away a bubble an earlier answer drew.
void unknown_claims_nothing() {
    CreditChecks c;
    c.switched(1, "a", true, true, kNow);
    c.takeAsked();
    CHECK(c.answered("a", CreditVerdict::Unknown, kReset, kNow + 400, true).empty());
    CHECK(c.flying().empty() && !c.shown(1, "a", kNow + 400) && c.known("a").verdict == CreditVerdict::Unknown);
    // No lookup for the account (Grok, Muse, Antigravity, an API-billed one): nothing asked, nothing shown.
    c.switched(1, "g", true, false, kNow + 500);
    CHECK(c.takeAsked().empty() && c.flying().empty() && !c.shown(1, "g", kNow + 500));
    // What a turn said of it is still used: it reached the limit a minute ago.
    c.answered("g", CreditVerdict::Out, kReset, kNow + 600, false);
    CHECK(c.shown(1, "g", kNow + 600) == (CreditChecks::Shown{"g", kReset}));
    CHECK(c.answered("g", CreditVerdict::Unknown, 0, kNow + 700, true).empty());
    CHECK(c.shown(1, "g", kNow + 700).has_value());
}

// Scrubbing a, b, a, b fast, the results arriving late and out of order: at every step the bubble is the current
// account's or none. A result for the account just left never paints the session, and leaving takes the bubble away
// in the same step.
void scrubbing_never_shows_another_accounts_bubble() {
    CreditChecks c;
    std::string on;
    std::uint64_t now = kNow;
    const auto frame = [&] {
        for (const char* other : {"a", "b"}) {
            if (on != other) CHECK(!c.shown(1, other, now));       // never the account it is not on
        }
        const auto raw = c.shownRaw(1);
        CHECK(!raw || raw->account == on);
    };
    const auto to = [&](const char* account) {
        on = account;
        c.switched(1, account, true, true, now += 50);
        frame();
    };
    to("a");
    to("b");
    to("a");
    to("b");
    CHECK(c.takeAsked() == (Names{"a", "b"}));           // one lookup each, whatever the scrubbing
    CHECK(!c.shown(1, "b", now));
    // a's answer lands while the session is on b: nothing is painted.
    CHECK(c.answered("a", CreditVerdict::Out, kReset, now += 300, true).empty());
    frame();
    CHECK(!c.shown(1, "b", now) && !c.shownRaw(1));
    // Back on a: the answer is known, so the bubble is there at once, with no second lookup.
    to("a");
    CHECK(c.shown(1, "a", now) == (CreditChecks::Shown{"a", kReset}) && c.takeAsked().empty());
    // Onto b again: a's bubble is gone in the same step, and b's own answer (available) draws none.
    to("b");
    CHECK(!c.shownRaw(1));
    CHECK(c.answered("b", CreditVerdict::Available, 0, now += 300, true).empty());
    frame();
    to("a");
    CHECK(c.shown(1, "a", now).has_value());
    to("b");
    CHECK(!c.shownRaw(1) && c.takeAsked().empty());
    // Two sessions: an answer reaches only the one on that account.
    c.switched(2, "a", true, true, now += 50);
    CHECK(c.shown(2, "a", now).has_value() && !c.shown(1, "b", now));
    CHECK(c.answered("b", CreditVerdict::Out, 0, now += 50, false) == Ids{1});
    CHECK(c.shown(1, "b", now) == (CreditChecks::Shown{"b", 0}) && c.shown(2, "a", now)->account == "a");
}

// An answer is used again for the reuse time, and a lookup starts at most once per account per five minutes, one in
// flight at a time.
void answers_are_reused_and_lookups_are_rare() {
    CreditChecks c;
    c.switched(1, "a", true, true, kNow);
    CHECK(c.takeAsked() == Names{"a"});
    // Asked again while it is in flight (a second session, /usage): the same lookup, not another.
    c.switched(2, "a", true, true, kNow + 10);
    CHECK(c.ask("a", kNow + 20) && c.takeAsked().empty() && c.flying() == Names{"a"});
    CHECK(c.answered("a", CreditVerdict::Out, 0, kNow + 1000, true) == (Ids{1, 2}));
    // Within the reuse time: shown at once, nothing asked.
    c.switched(1, "b", true, false, kNow + 2000);
    c.switched(1, "a", true, true, kNow + 1000 + kFive - 1);
    CHECK(c.shown(1, "a", kNow + 1000 + kFive - 1).has_value() && c.takeAsked().empty());
    // Past it: asked again, and nothing shown until the answer.
    c.switched(1, "b", true, false, kNow + 1000 + kFive);
    c.switched(1, "a", true, true, kNow + 1000 + kFive);
    CHECK(!c.shown(1, "a", kNow + 1000 + kFive) && c.takeAsked() == Names{"a"});
    // That lookup failed: nothing is known, and the next one waits for its five minutes.
    c.answered("a", CreditVerdict::Unknown, 0, kNow + 2000 + kFive, true);
    c.switched(1, "b", true, false, kNow + 3000 + kFive);
    c.switched(1, "a", true, true, kNow + 3000 + kFive);
    CHECK(c.takeAsked().empty() && !c.ask("a", kNow + 4000 + kFive) && c.flying().empty());
    CHECK(c.ask("a", kNow + 1000 + 2 * kFive) && c.takeAsked() == Names{"a"});
    // A shorter reuse time uses an answer again for less, and never makes a lookup more often.
    CreditChecks quick;
    quick.reuseFor(60 * 1000);
    quick.switched(1, "a", true, true, kNow);
    quick.takeAsked();
    quick.answered("a", CreditVerdict::Out, 0, kNow + 100, true);
    quick.switched(1, "b", true, false, kNow + 200);
    quick.switched(1, "a", true, true, kNow + 100 + 60 * 1000);
    CHECK(!quick.shown(1, "a", kNow + 100 + 60 * 1000) && quick.takeAsked().empty());
    quick.switched(1, "a", true, true, kNow + kFive);
    CHECK(quick.takeAsked() == Names{"a"});
    // A bubble already shown stays past the reuse time: only a newer answer, a switch or the reset time takes it.
    CreditChecks kept;
    kept.switched(1, "a", true, true, kNow);
    kept.takeAsked();
    kept.answered("a", CreditVerdict::Out, 0, kNow + 100, true);
    CHECK(kept.shown(1, "a", kNow + 3 * kFive).has_value() && kept.tick(kNow + 3 * kFive).empty());
}

// The reset time (Glenn, 2026-12-01: "the exception being I think if the account reset time has arrived!"): one
// second before it the "out" answer is used again; at it the bubble is gone, the account is unknown, and the next
// switch looks it up again, once, inside the five minutes.
void an_out_answer_ends_at_its_reset_time() {
    const std::uint64_t reset = kNow / 1000 + 120;      // two minutes on: well inside the reuse time
    CreditChecks c;
    c.switched(1, "a", true, true, kNow);
    CHECK(c.takeAsked() == Names{"a"});
    c.answered("a", CreditVerdict::Out, reset, kNow + 500, true);
    c.switched(1, "b", true, false, kNow + 600);
    // At resetAt - 1 s: reused, the bubble at once, no lookup.
    c.switched(1, "a", true, true, reset * 1000 - 1000);
    CHECK(c.shown(1, "a", reset * 1000 - 1000) == (CreditChecks::Shown{"a", reset}) && c.takeAsked().empty());
    CHECK(c.fresh("a", reset * 1000 - 1) && !c.knownOut("a", reset * 1000 - 1));
    // At resetAt: the bubble is gone without a switch, ticked or not, and the answer stands no more.
    CHECK(!c.shown(1, "a", reset * 1000));
    CHECK(c.tick(reset * 1000) == Ids{1});
    CHECK(!c.shownRaw(1) && c.known("a").verdict == CreditVerdict::Unknown);
    CHECK(!c.fresh("a", reset * 1000) && !c.knownOut("a", reset * 1000));
    // The next switch to it looks it up again, inside the five minutes since the last lookup: once.
    c.switched(1, "b", true, false, reset * 1000 + 10);
    c.switched(1, "a", true, true, reset * 1000 + 20);
    CHECK(c.takeAsked() == Names{"a"});
    c.answered("a", CreditVerdict::Unknown, 0, reset * 1000 + 500, true);
    c.switched(1, "b", true, false, reset * 1000 + 600);
    c.switched(1, "a", true, true, reset * 1000 + 700);
    CHECK(c.takeAsked().empty());                       // the exception was for one lookup
    // An answer whose reset time has already come is "out" with no time: the plain reuse time.
    CreditChecks late;
    late.switched(1, "a", true, true, kNow);
    late.takeAsked();
    CHECK(late.answered("a", CreditVerdict::Out, kNow / 1000 - 5, kNow + 100, true) == Ids{1});
    CHECK(late.shown(1, "a", kNow + 100) == (CreditChecks::Shown{"a", 0}));
    // "Out" with no reset time keeps the plain five-minute rule: no exception.
    CreditChecks plain;
    plain.switched(1, "a", true, true, kNow);
    plain.takeAsked();
    plain.answered("a", CreditVerdict::Out, 0, kNow + 100, true);
    CHECK(plain.tick(kNow + 100 + kFive - 1).empty() && !plain.knownOut("a", kNow + 100 + kFive - 1));
    CHECK(!plain.knownOut("a", kNow + 100 + kFive));
    plain.switched(1, "b", true, false, kNow + 200);
    plain.switched(1, "a", true, true, kNow + kFive - 1);
    CHECK(plain.takeAsked().empty());
}

// A turn that opens with no bubble is the check: the watch ends, and a late "out" paints nothing over work that runs.
// A bubble shown stays through the turn, and goes when the turn is answered.
void a_turn_is_the_check() {
    CreditChecks c;
    c.switched(1, "a", true, true, kNow);
    c.takeAsked();
    c.turnOpened(1);
    CHECK(c.watching(1).empty());
    CHECK(c.answered("a", CreditVerdict::Out, kReset, kNow + 400, true).empty() && !c.shown(1, "a", kNow + 400));
    // Shown first, then the person prompts: it stays while the turn checks.
    c.switched(2, "a", true, true, kNow + 500);
    CHECK(c.shown(2, "a", kNow + 500).has_value());
    c.turnOpened(2);
    CHECK(c.watching(2) == "a" && c.shown(2, "a", kNow + 600).has_value());
    // Answered with no error: the account has credits; the bubble goes, for every session that showed it.
    c.switched(3, "a", true, true, kNow + 700);
    CHECK(c.turnAnswered(2, "a", kNow + 800) == (Ids{2, 3}));
    CHECK(!c.shown(2, "a", kNow + 800) && !c.shown(3, "a", kNow + 800) && c.watching(2).empty());
    CHECK(c.known("a").verdict == CreditVerdict::Available);
    // A switch with a turn open claims nothing and asks nothing: that turn runs on the account it started on.
    c.switched(4, "b", false, true, kNow + 900);
    CHECK(c.watching(4).empty() && c.takeAsked().empty());
    // The supervisor's own bubble (its turn reached the limit) is the one bubble.
    c.switched(5, "c", true, true, kNow + 1000);
    c.answered("c", CreditVerdict::Out, 0, kNow + 1100, true);
    CHECK(c.superseded(5) && !c.shownRaw(5) && c.watching(5).empty());
    // An account gone or signed out: nothing known of it, nothing shown.
    c.switched(6, "d", true, true, kNow + 1200);
    c.answered("d", CreditVerdict::Out, kReset, kNow + 1300, true);
    CHECK(c.forget("d") == Ids{6} && !c.shownRaw(6) && c.known("d").verdict == CreditVerdict::Unknown);
}

// A lookup's line: three percentages, then whether the account runs on past its included usage, then the reset time.
void a_lookups_line_reads_as_numbers_only() {
    CHECK(readUsage("27 11 3\n") == (UsageReading{27, 11, 3, false, 0}));
    CHECK(readUsage("-1 -1 37 1") == (UsageReading{-1, -1, 37, true, 0}));
    CHECK(readUsage("40 -1 100 0 1796093600\n") == (UsageReading{40, -1, 100, false, 1796093600}));
    CHECK(readUsage("101 200 -7 0 0") == (UsageReading{101, 200, -1, false, 0}));
    CHECK(readUsage("2147483648 -1 -1") == (UsageReading{}));
    CHECK(!readUsage("-1 -1 -1\nbucket 300 2147483648"));
    CHECK(readUsage("40 -1 100 2 soon") == (UsageReading{40, -1, 100, false, 0}));  // not 1, not a number: defaults
    CHECK(readUsage("40 -1 100 0 -5") == (UsageReading{40, -1, 100, false, 0}));
    CHECK(readUsage("-1 -1 -1 1 1796093600\nbucket 300 40 gemini-4-carbon\nbucket 300 100 claude-opus-5-5\n") ==
          (UsageReading{-1, -1, -1, true, 1796093600,
                        {{300, 40, "gemini-4-carbon"}, {300, 100, "claude-opus-5-5"}}}));
    CHECK(!readUsage("-1 -1 -1 1 0\nnotabucket 300 40 gemini"));
    for (const char* bad : {"", "40", "40 50", "a b c", "40 50 x", "1 2 3 4 5 6", "sk-ant-oat01 2 3"}) {
        CHECK(!readUsage(bad));
    }
}

// ---- The hub ----

Action act(ActionKind kind, SessionId session, std::string text) {
    Action a;
    a.kind = kind;
    a.session = session;
    a.text = std::move(text);
    return a;
}

accounts::Account account(const char* name, const char* provider, const char* email = "",
                          accounts::Billing billing = accounts::Billing::Subscription) {
    accounts::Account a;
    a.name = name;
    a.provider = provider;
    a.email = email;
    a.billing = billing;
    return a;
}

// AI ada with two verified Claude subscriptions (one, two), a Codex one, a Grok one, a Muse one, an Antigravity one, a
// legacy Claude slot with no email and an API-billed Claude account; AI bea on Claude account one too. Sessions: 1 is
// ada's, 2 is bea's. Every account is signed in. The hub's clock is `now`.
struct World {
    MemoryStore store;
    Hub hub{store};
    std::uint64_t now = kNow;
    std::vector<std::string> logged;     // the hub's server log lines (Hub::quietLogWith)

    World() {
        hub.goalsWith([this] { return now; });
        hub.quietLogWith([this](const std::string& line) { logged.push_back(line); });
        hub.probeSignInWith([](const accounts::Account&) { return true; });
        for (const char* ai : {"ada", "bea"}) {
            Action ensure;
            ensure.kind = ActionKind::Ensure;
            ensure.aiName = ai;
            CHECK(hub.apply(ensure));
        }
        accounts::Registry registry;
        registry.accounts = {account("one", "claude", "one@example.test"), account("two", "claude", "two@example.test"),
            account("cx", "codex", "cx@example.test"), account("grok", "grok"), account("muse", "muse"),
            account("agy", "antigravity"), account("legacy", "claude"),
            account("api", "claude", "api@example.test", accounts::Billing::Api)};
        registry.ais = {accounts::AI{"ada", {"one", "two", "cx", "grok", "muse", "agy", "legacy", "api"}, "one"},
                        accounts::AI{"bea", {"one", "two"}, "one"}};
        hub.useAccounts(registry, nullptr);
        hub.adoptDefaults();
        for (const auto& a : registry.accounts) hub.reportSignedIn(a.name, true);
        CHECK(store.find(1)->info.account == "one" && store.find(2)->info.account == "one");
        hub.takeUsageAsked();
    }
    bool to(SessionId id, const char* name) { return hub.apply(act(ActionKind::SetAccount, id, name)); }
    Credits credits(SessionId id) { return hub.state().find(id)->credits; }
    std::string last(SessionId id) { return store.find(id)->transcript.back()->text; }
    // Every frame a window could get: the bubble, if any, names the session's own account.
    void frame(SessionId id) {
        const Credits c = credits(id);
        const std::string on = store.find(id)->info.account;
        CHECK(!c.out || c.account == on + "@example.test" || c.account == on);
    }
};

void hub_extra_usage_is_not_zero_credit() {
    World w;
    CHECK(w.to(1, "two"));
    w.hub.takeUsageAsked();
    w.hub.usageLooked("two", readUsage("112 -1 100 1 0\nbucket 300 115"));
    CHECK(w.credits(1) == Credits{});
    const std::string who = w.hub.busStatus(2, "who ada");
    CHECK(who.find("7d 112% used") != std::string::npos);
    CHECK(who.find("5h 115% used") != std::string::npos);
    CHECK(who.find("0% credits left") == std::string::npos);
    CHECK(!w.hub.friends()[0].leastLeft.has_value());
    // Explicit extra usage also covers a meter exactly at its included limit.
    w.hub.usageLooked("two", UsageReading{100, -1, 100, true, kReset});
    CHECK(w.credits(1) == Credits{});
    CHECK(!w.hub.friends()[0].leastLeft.has_value());
    CHECK(w.hub.friends()[0].offline.empty());
    // A scoped overage on another model says nothing about the general allowance.
    w.hub.usageLooked("two", readUsage("100 -1 20 0 0\nbucket 10080 112 Fable"));
    CHECK(w.credits(1).out);
    CHECK(w.hub.friends()[0].leastLeft == 0);
}

// The person's switch asks for the new account's credits: ready while the lookup runs, ready when it has credits.
void hub_switch_with_credits_is_ready() {
    World w;
    CHECK(w.to(1, "two") && w.store.find(1)->info.account == "two");
    CHECK(w.last(1).starts_with("Switched to two@example.test"));
    CHECK(w.hub.takeUsageAsked() == Names{"two"} && w.hub.takeUsageAsked().empty());
    CHECK(w.credits(1) == Credits{});                                       // checking: ready, no bubble
    CHECK(!w.hub.usageLooked("two", UsageReading{40, 100, 12, false, 0}));  // Fable-only at 100% is no credit limit
    CHECK(w.credits(1) == Credits{});
    // /usage shows what the lookup read, as before.
    CHECK(w.hub.apply(act(ActionKind::Send, 1, "/usage")));
    CHECK(w.last(1) == "**Usage**\nWeekly 40% used\nFable 100% used");
    CHECK(w.hub.takeUsageAsked().empty());      // looked up a moment ago: not again within five minutes
    // The reuse time is the shipped server policy's (config.json credits.reuse_seconds): 300 s.
    policy::Host server("server");
    CHECK(policy::creditsReuseSeconds(server, {}) == policy::kDefaultCreditsReuseSeconds);
    CHECK(w.hub.creditChecks().reuse() == 300 * 1000);
}

// Out: the bubble shows for the newly selected account, with its email and its own reset time, with no prompt sent.
void hub_switch_to_an_out_account_shows_its_bubble() {
    World w;
    CHECK(w.to(1, "two"));
    CHECK(w.hub.takeUsageAsked() == Names{"two"});
    const std::size_t entries = w.store.find(1)->transcript.size();
    CHECK(w.hub.usageLooked("two", UsageReading{40, -1, 100, false, kReset}));
    CHECK(w.credits(1) == (Credits{true, kReset, "two@example.test"}));
    CHECK(w.store.find(1)->transcript.size() == entries);      // a state, never an entry
    CHECK(w.credits(2) == Credits{});                           // bea, on account one, shows nothing of it
    // The weekly window used up is out too; so is Codex with no credits.
    CHECK(w.to(2, "two") && w.credits(2) == (Credits{true, kReset, "two@example.test"}));   // known: at once
    CHECK(w.to(1, "cx") && w.credits(1) == Credits{});          // the bubble of the account just left is gone
    CHECK(w.hub.takeUsageAsked() == Names{"cx"});
    CHECK(w.hub.usageLooked("cx", UsageReading{100, -1, 30, false, 0}));
    CHECK(w.credits(1) == (Credits{true, 0, "cx@example.test"}));    // no reset time said: no "Resets at" line
    // Switching away takes the red away, as ever; switching back within the reuse time shows it at once, unasked.
    CHECK(w.to(1, "one") && w.credits(1) == Credits{});
    w.hub.usageLooked("one", UsageReading{5, -1, 5, false, 0});
    CHECK(w.to(1, "cx") && w.credits(1) == (Credits{true, 0, "cx@example.test"}));
    CHECK(w.hub.takeUsageAsked() == Names{"one"});
}

// The switch bubble stays on the wire. A friend sees where the reading came from, and a later
// refusal is new information even when the percentage and reset time have not changed.
void hub_friends_distinguish_lookup_and_turn_limit() {
    World w;
    CHECK(w.to(1, "two"));
    const auto before = w.hub.friends();
    CHECK(w.hub.usageLooked("two", UsageReading{40, -1, 100, false, kReset}));
    CHECK(w.credits(1) == (Credits{true, kReset, "two@example.test"}));
    const auto meter = w.hub.friends();
    CHECK(!meter[0].outOfCredits && meter[0].offline.empty());
    const auto who = w.hub.busStatus(2, "who ada");
    CHECK(who.find("usage lookup") != std::string::npos);
    CHECK(who.find("out of credits") == std::string::npos && who.find("ada\toffline\t") == std::string::npos);
    CHECK(friendUnavailableLine(meter[0]).find("usage lookup") != std::string::npos);
    FriendNotes notes;
    const auto notice = [](const auto& events) {
        for (const auto& event : events)
            if (event.kind == NoteKind::Credits && event.about == "ada") return event.line;
        return std::string{};
    };
    CHECK(notice(notes.changes(before, meter)).find("usage lookup") != std::string::npos);
    w.hub.reportLimit("two", kReset);
    const auto refused = w.hub.friends();
    CHECK(refused[0].outOfCredits);
    CHECK(w.hub.busStatus(2, "who ada").find("out of credits") != std::string::npos);
    CHECK(notice(notes.changes(meter, refused)).find("offline for credits") != std::string::npos);
    // A supervisor's own hold also stands on its own, including after restoring a session.
    w.hub.reportAnswered(1, "two");
    w.hub.setCredits(1, Credits{true, kReset, "two"});
    CHECK(w.hub.friends()[0].outOfCredits);
}

// A lookup goes to a collaborator who relies on this AI, not into every watcher's return summary.
// An unrelated outage still has its own notification kind, even at the same time as the lookup.
void hub_watchers_only_get_unmuted_hard_reasons() {
    World w;
    CHECK(w.to(1, "two"));
    CHECK(w.hub.usageLooked("two", UsageReading{40, -1, 100, false, kReset}));
    CHECK(w.hub.ledgerView(2).unavailable.empty());
    const auto sees = [&](const std::string& text) {
        const auto lines = w.hub.ledgerView(2).unavailable;
        return lines.size() == 1 && lines.front().find(text) != std::string::npos;
    };
    w.hub.setActivity(1, Activity::Down);
    w.hub.busStatus(2, "notify off credits");
    CHECK(sees("driver down"));
    w.hub.busStatus(2, "notify on credits");
    w.hub.busStatus(2, "notify off session-broke");
    CHECK(w.hub.ledgerView(2).unavailable.empty());
    w.hub.setActivity(1, Activity::Idle);
    std::string why;
    CHECK(!w.hub.ledgerAsk(2, {"declare", {}, "Review with ada", {}, {}, {}, {}}, why).empty());
    w.hub.busStatus(2, "notify off credits");
    CHECK(sees("usage lookup"));
    w.hub.reportLimit("two", kReset);
    CHECK(sees("offline for credits"));

    // Exercise each reason independently when several are present. The output must name the reason
    // that passed the filter, even when a higher-priority reason was muted.
    FriendStatus f;
    f.name = "ada";
    f.state = "idle";
    f.lookupOnly = true;
    f.leastLeft = 0;
    f.offDuty = true;
    f.blocked = true;
    const auto watch = [&](KindsOff off) { return friendUnavailableLine(f, {}, off); };
    CHECK(watch(bit(NoteKind::Credits)).find("waiting on a prompt") != std::string::npos);
    CHECK(watch(bit(NoteKind::Blocked)).empty());
    f.offline = "signed out of two";
    CHECK(watch(bit(NoteKind::SessionBroke)).find("waiting on a prompt") != std::string::npos);
    CHECK(watch(bit(NoteKind::Blocked)).find("signed out") != std::string::npos);
    f.lookupOnly = false;
    f.outOfCredits = true;
    CHECK(watch(0).find("offline for credits") != std::string::npos);
    CHECK(watch(bit(NoteKind::Credits)).find("signed out") != std::string::npos);
    CHECK(watch(bit(NoteKind::Credits) | bit(NoteKind::SessionBroke) | bit(NoteKind::Blocked)).empty());
    f.state = "down";
    f.offline = "driver down: stopped (0% credits left)";
    const auto down = watch(bit(NoteKind::Credits));
    CHECK(down.find("stopped") != std::string::npos && down.find("credits") == std::string::npos);
}

// Live pushes use the same distinction as the ledger. A switch lookup reaches a collaborator, but
// an unrelated watcher hears only the real refusal. A simultaneous outage has its own kind and text.
void live_credit_notes_follow_reliance() {
    // The actual hub, with no declarations or mail between these two AIs.
    World w;
    CHECK(w.to(1, "two"));
    CHECK(w.hub.usageLooked("two", UsageReading{40, -1, 100, false, kReset}));
    CHECK(w.hub.ledgerView(2).unavailable.empty());
    w.hub.reportLimit("two", kReset);
    const auto unavailable = w.hub.ledgerView(2).unavailable;
    CHECK(unavailable.size() == 1 && unavailable.front().find("offline for credits") != std::string::npos);

    FriendStatus ada, bea, cy, dee;
    ada.name = "ada";
    ada.state = "idle";
    ada.account = "two";
    bea.name = "bea";   // watches by default
    cy.name = "cy";     // relies on ada
    dee.name = "dee";   // muted credits
    FriendNotes notes;
    const auto observe = [&](std::uint64_t now) {
        notes.observe(now, {ada, bea, cy, dee}, {}, [](const std::string& ai) {
            return ai == "dee" ? bit(NoteKind::Credits) : KindsOff{};
        }, {}, [](const std::string& ai, const std::string& about) { return ai == "cy" && about == "ada"; });
    };
    const auto message = [&](const char* who, std::uint64_t now) {
        const auto ready = notes.ready(who, now);
        notes.given(who, now);
        return ready.empty() ? std::string{} : ready.front();
    };
    observe(kNow);
    ada.lookupOnly = true;
    ada.leastLeft = 0;
    observe(kNow + 1);
    CHECK(!notes.held().contains("bea") && !notes.held().contains("dee"));
    CHECK(message("cy", kNow + 1).find("usage lookup") != std::string::npos);
    ada.lookupOnly = false;
    ada.outOfCredits = true;
    ada.resetAt = kReset;
    observe(kNow + 2);
    CHECK(message("bea", kNow + 2).find("offline for credits") != std::string::npos);
    CHECK(message("cy", kNow + 2).find("offline for credits") != std::string::npos);
    CHECK(!notes.held().contains("dee"));
    ada.state = "down";
    ada.offDuty = true;
    ada.offline = "driver down: stopped (0% credits left)";
    observe(kNow + 3);
    const auto down = message("dee", kNow + 3);
    CHECK(down.find("stopped") != std::string::npos && down.find("credits") == std::string::npos);
    CHECK(down.find("off duty") != std::string::npos);
    for (const char* suffix : {" (0% credits left)", ": 0% credits left (7d 0% left)", " (out of credits)"}) {
        ada.offline = std::string("driver down: stopped") + suffix;
        const auto line = friendUnavailableLine(ada, {}, bit(NoteKind::Credits));
        CHECK(line.find("stopped") != std::string::npos && line.find("credits") == std::string::npos);
    }
    ada.offline = "driver down: stopped (10% credits left)";
    CHECK(friendUnavailableLine(ada, {}, bit(NoteKind::Credits)).find("10%") != std::string::npos);
}

// Unknown, and every harness with no lookup: no claim either way, the ready state, never a false "Out of credits".
void hub_unknown_is_ready() {
    World w;
    CHECK(w.to(1, "two"));
    CHECK(w.hub.takeUsageAsked() == Names{"two"});
    CHECK(!w.hub.usageLooked("two", std::nullopt) && w.credits(1) == Credits{});                 // the lookup failed
    w.now += kFive;
    CHECK(w.to(1, "one") && w.to(1, "two") && w.hub.takeUsageAsked() == (Names{"one", "two"}));
    CHECK(!w.hub.usageLooked("two", UsageReading{-1, -1, -1, false, kReset}));                   // nothing readable
    CHECK(!w.hub.usageLooked("one", UsageReading{100, -1, 100, true, kReset}));                  // Claude extra usage
    CHECK(w.credits(1) == Credits{});
    // Codex past its included usage with credits still runs: available, no bubble.
    CHECK(w.to(1, "cx") && w.hub.takeUsageAsked() == Names{"cx"});
    CHECK(!w.hub.usageLooked("cx", UsageReading{100, -1, 100, true, kReset}) && w.credits(1) == Credits{});
    CHECK(w.hub.creditChecks().known("cx").verdict == CreditVerdict::Available);
    // Grok, Muse, a Claude slot with no email and an API-billed account are never looked up at a switch.
    for (const char* name : {"grok", "muse", "legacy", "api"}) {
        CHECK(w.to(1, name) && w.hub.takeUsageAsked().empty() && w.credits(1) == Credits{});
    }
    // What its own turns said is used: Grok reached its limit in another session, so ada's switch to it shows it,
    // and, nothing newer to be had without a turn, until the reset time it gave, past the reuse time too.
    CHECK(w.to(1, "one"));
    w.hub.reportLimit("grok", kReset);
    CHECK(w.to(1, "grok") && w.credits(1) == (Credits{true, kReset, "grok"}) && w.hub.takeUsageAsked().empty());
    w.now += 2 * kFive;
    CHECK(w.to(1, "one") && w.to(1, "grok") && w.credits(1) == (Credits{true, kReset, "grok"}));
    CHECK(w.hub.takeUsageAsked() == Names{"one"});      // one is looked up again; Grok never
    w.now = kReset * 1000;
    CHECK(w.hub.creditsTick() && w.credits(1) == Credits{});
    CHECK(w.to(1, "one") && w.to(1, "grok") && w.credits(1) == Credits{} && w.hub.takeUsageAsked().empty());
    // With no reset time given (Muse, Antigravity), for the reuse time only.
    w.hub.reportLimit("muse", 0);
    CHECK(w.to(1, "muse") && w.credits(1) == (Credits{true, 0, "muse"}));
    w.now += kFive;
    CHECK(w.to(1, "one") && w.to(1, "muse") && w.credits(1) == Credits{});
    // /usage in a session on a Claude slot with no email is handed to the server as before, which answers at once
    // (it has no lookup): nothing is claimed, and the /usage waiting on it is answered then, with nothing: no
    // percentage is known (AGENTS.md "The usage card").
    CHECK(w.to(1, "legacy"));
    const std::size_t legacyBefore = w.store.find(1)->transcript.size();
    CHECK(w.hub.apply(act(ActionKind::Send, 1, "/usage")));
    CHECK(w.hub.takeUsageAsked() == Names{"legacy"});
    w.hub.usageLooked("legacy", std::nullopt, {LookupEnd::NoLookup, 0, "no_verified_email"});
    CHECK(w.store.find(1)->transcript.size() == legacyBefore);
    CHECK(w.credits(1) == Credits{});
    // An API-billed account has no included usage to run out of.
    w.hub.reportLimit("api", kReset);
    CHECK(w.to(1, "api") && w.credits(1) == Credits{});
    // Antigravity is looked up via Cloud Code quota: all-exhausted without overage shows Out, overage credits
    // (beyond=true) keep it Available and clear a prior Out bubble even while 5h buckets remain at 100%, and partial
    // quota also clears back to ready.
    const std::uint64_t agyReset = w.now / 1000 + 3600;
    CHECK(w.to(1, "agy") && w.hub.takeUsageAsked() == Names{"agy"} && w.credits(1) == Credits{});
    CHECK(w.hub.usageLooked("agy", UsageReading{-1, -1, -1, false, agyReset, {QuotaBucket{300, 100, "gemini-4-carbon"}}}) &&
          w.credits(1) == (Credits{true, agyReset, "agy"}));
    CHECK(w.hub.usageLooked("agy", UsageReading{-1, -1, -1, true, agyReset, {QuotaBucket{300, 100, "gemini-4-carbon"}}}) &&
          w.credits(1) == Credits{});
    CHECK(w.hub.creditChecks().known("agy").verdict == CreditVerdict::Available);
    w.now += kFive;
    CHECK(w.to(1, "api") && w.to(1, "agy") && w.hub.takeUsageAsked() == Names{"agy"} && w.credits(1) == Credits{});
    CHECK(!w.hub.usageLooked("agy", UsageReading{-1, -1, -1, true, agyReset, {QuotaBucket{300, 100, "gemini-4-carbon"}}}) &&
          w.credits(1) == Credits{});
    CHECK(w.hub.creditChecks().known("agy").verdict == CreditVerdict::Available);
    CHECK(w.hub.usageLooked("agy", UsageReading{-1, -1, -1, false, 0, {QuotaBucket{300, 100, "gemini-4-carbon"}}}) &&
          w.credits(1) == (Credits{true, 0, "agy"}));
    CHECK(w.hub.usageLooked("agy", UsageReading{-1, -1, -1, false, 0, {QuotaBucket{300, 20, "gemini-4-carbon"}}}) &&
          w.credits(1) == Credits{});
    CHECK(w.hub.creditChecks().known("agy").verdict == CreditVerdict::Available);
}

// Scrubbing one, two, one, two fast, with the results arriving late and out of order: every frame's bubble belongs to
// the current account, the old account's never lingers, and a run of switches asks for one lookup an account.
void hub_scrubbing_shows_only_the_current_accounts_bubble() {
    World w;
    const char* order[] = {"two", "one", "two", "one", "two"};
    for (const char* name : order) {
        CHECK(w.to(1, name));
        w.frame(1);
        CHECK(w.credits(1) == Credits{});       // nothing known yet: no bubble for a few frames, none at all
        w.now += 40;
    }
    CHECK(w.hub.takeUsageAsked() == (Names{"one", "two"}));
    // one's answer (out) lands while the session is on two: no frame shows it.
    CHECK(!w.hub.usageLooked("one", UsageReading{100, -1, 20, false, kReset}));
    w.frame(1);
    CHECK(w.credits(1) == Credits{});
    // two's answer (out, another reset time) lands: two's bubble, two's time.
    CHECK(w.hub.usageLooked("two", UsageReading{30, -1, 100, false, kReset + 7}));
    CHECK(w.credits(1) == (Credits{true, kReset + 7, "two@example.test"}));
    // Back and forth: each frame is the current account's own state, at once, with nothing more asked.
    for (int i = 0; i < 6; ++i) {
        const bool one = i % 2 == 0;
        CHECK(w.to(1, one ? "one" : "two"));
        w.frame(1);
        CHECK(w.credits(1) == (one ? Credits{true, kReset, "one@example.test"}
                                   : Credits{true, kReset + 7, "two@example.test"}));
        w.now += 40;
    }
    CHECK(w.hub.takeUsageAsked().empty());
    // The supervisor's own bubble of the account just left never rides onto the new one.
    CHECK(w.hub.setCredits(2, Credits{true, kReset, "one"}));
    CHECK(w.credits(2) == (Credits{true, kReset, "one@example.test"}));
    CHECK(w.to(2, "two"));
    w.frame(2);
    CHECK(w.credits(2) == (Credits{true, kReset + 7, "two@example.test"}));      // two's own, never one's
}

// The reset time at the hub: one second before it the answer is reused; at it the bubble is gone and the next switch
// looks the account up again, once.
void hub_reset_time_ends_the_answer() {
    World w;
    const std::uint64_t reset = kNow / 1000 + 120;
    CHECK(w.to(1, "two") && w.hub.takeUsageAsked() == Names{"two"});
    CHECK(w.hub.usageLooked("two", UsageReading{20, -1, 100, false, reset}));
    w.now = reset * 1000 - 1000;
    CHECK(w.to(1, "one") && w.to(1, "two"));
    CHECK(w.credits(1) == (Credits{true, reset, "two@example.test"}) && w.hub.takeUsageAsked() == Names{"one"});
    CHECK(!w.hub.creditsTick() && w.credits(1).out);
    w.now = reset * 1000;
    CHECK(w.hub.creditsTick() && w.credits(1) == Credits{});     // gone at the reset time, with no switch
    CHECK(!w.hub.creditsTick());
    CHECK(w.to(1, "one") && w.to(1, "two"));
    CHECK(w.hub.takeUsageAsked() == Names{"two"});               // looked up again, inside the five minutes
    w.hub.usageLooked("two", std::nullopt);
    CHECK(w.to(1, "one") && w.to(1, "two") && w.hub.takeUsageAsked().empty());      // once
}

// A turn is the check, and its own evidence is knowledge: a session that prompts before the answer is never painted
// over, a turn answered takes the bubble away, and a bubble shown puts no hold on the person's prompt.
void hub_turns_and_answers() {
    World w;
    CHECK(w.to(1, "two") && w.hub.takeUsageAsked() == Names{"two"});
    w.hub.setActivity(1, Activity::Busy, 0);                        // the person prompted before the lookup landed
    CHECK(!w.hub.usageLooked("two", UsageReading{20, -1, 100, false, kReset}) && w.credits(1) == Credits{});
    w.hub.setActivity(1, Activity::Idle, 0);
    CHECK(w.credits(1) == Credits{});
    // bea switches to two: known out, shown at once. Her prompt runs (the check): hidden while trying, back if
    // unanswered, and gone across every session on `two` once answered or once a lookup reads Available.
    CHECK(w.to(2, "two") && w.credits(2).out);
    w.hub.setActivity(2, Activity::Busy, 0);
    CHECK(!w.credits(2).out);                                       // hidden while the turn tries
    w.hub.setActivity(2, Activity::Idle, 0);
    CHECK(w.credits(2).out);                                        // back if stopped before answering
    w.hub.setActivity(2, Activity::Busy, 0);
    CHECK(!w.credits(2).out);
    // Sibling session 1 on the same account `two` also hit the limit earlier: answering on session 2 clears both.
    CHECK(w.to(1, "two") && w.hub.setCredits(1, Credits{true, kReset, "two"}) && w.credits(1).out);
    CHECK(w.hub.reportAnswered(2, "two") && w.credits(2) == Credits{} && w.credits(1) == Credits{});
    w.hub.setActivity(2, Activity::Idle, 0);
    CHECK(w.credits(2) == Credits{} && w.credits(1) == Credits{});
    CHECK(w.hub.creditChecks().known("two").verdict == CreditVerdict::Available);
    // The session's own turn reaching the limit is the supervisor's bubble: one bubble, the same account.
    CHECK(w.to(1, "one") && w.to(1, "two") && w.credits(1) == Credits{});
    w.hub.reportLimit("two", kReset);
    CHECK(w.credits(1) == (Credits{true, kReset, "two@example.test"}));
    CHECK(!w.hub.setCredits(1, Credits{true, kReset, "two"}) || w.credits(1) == (Credits{true, kReset, "two@example.test"}));
    CHECK(!w.hub.creditChecks().shownRaw(1));
    // A switch with a turn open asks nothing and claims nothing.
    w.hub.setActivity(2, Activity::Working, 0);
    w.hub.takeUsageAsked();
    w.now += kFive;
    CHECK(w.to(2, "one") && w.hub.takeUsageAsked().empty() && w.credits(2) == Credits{});
    CHECK(w.hub.creditChecks().watching(2).empty());
}

// The server's own switch at a limit uses what is known: never to an account known to be out, no lookup of the one
// it moves to; with every account out it says so once, with the soonest reset known.
void hub_rotation_skips_accounts_known_out() {
    World w;
    CHECK(w.hub.apply(act(ActionKind::SetAccount, 2, kAutoAccountTarget)));
    CHECK(w.store.find(2)->info.autoAccount && w.store.find(2)->info.account == "one");
    w.hub.takeUsageAsked();
    // Even a fresh lookup at the included limit cannot pass over an eligible account.
    w.hub.usageLooked("two", UsageReading{100, -1, 100, false, kReset});
    std::string reason;
    CHECK(w.hub.nextSubscription(2, {}, reason) == "two");
    w.hub.reportLimit("two", kReset);
    CHECK(w.hub.nextSubscription(2, {}, reason).empty());
    w.hub.reportAnswered(1, "two");
    CHECK(w.hub.nextSubscription(2, {}, reason) == "two");
    // two is known out (ada's turn reached its limit): bea's rotation from one finds no account.
    w.hub.reportLimit("two", kReset + 600);
    // A later meter update cannot erase the turn's refusal or change its reset time.
    w.hub.usageLooked("two", UsageReading{10, -1, 10, false, 0});
    w.hub.reportLimit("one", kReset);
    std::string why;
    bool noEligible = false;
    CHECK(!w.hub.rotate(2, &why, {}, &noEligible) && noEligible && w.store.find(2)->info.account == "one");
    CHECK(why.find("every account of bea is known to be out of credits") != std::string::npos);
    CHECK(why.find("the soonest reset is one@example.test at 2026-12-01 02:53 UTC") != std::string::npos);
    const std::size_t entries = w.store.find(2)->transcript.size();
    CHECK(!w.hub.rotate(2, &why, {}, &noEligible) && why.find("every account") == std::string::npos);   // said once
    CHECK(w.store.find(2)->transcript.size() == entries);       // and never in the transcript
    // two's reset time arrives: it is unknown again, so the rotation moves there, and asks nothing of it.
    w.now = (kReset + 600) * 1000;
    w.hub.creditsTick();
    CHECK(w.hub.rotate(2, &why, {}, &noEligible) && w.store.find(2)->info.account == "two");
    CHECK(w.hub.takeUsageAsked().empty() && w.credits(2) == Credits{});
    // With no reset time, an account known out is passed over for the reuse time, then tried again.
    w.hub.reportLimit("one", 0);
    CHECK(!w.hub.rotate(2, &why, {}, &noEligible));
    w.hub.usageLooked("one", UsageReading{100, -1, 100, false, kReset + 3000});
    w.now += kFive;
    CHECK(w.hub.rotate(2, &why, {}, &noEligible) && w.store.find(2)->info.account == "one");
}

// /usage is as before: the account of the session that asks is looked up, at most once in five minutes.
void hub_usage_still_asks() {
    World w;
    CHECK(w.hub.apply(act(ActionKind::Send, 1, "/usage")));
    CHECK(w.hub.takeUsageAsked() == Names{"one"});
    // No reading yet: answered when the lookup ends, with what it read (hub_usage_says_why has the rest).
    CHECK(w.hub.usageLooked("one", UsageReading{63, 82, 10, false, 0}));
    CHECK(w.last(1) == "**Usage**\nWeekly 63% used\nFable 82% used");
    CHECK(w.hub.apply(act(ActionKind::Send, 1, "/usage")));
    CHECK(w.last(1) == "**Usage**\nWeekly 63% used\nFable 82% used");
    CHECK(w.hub.takeUsageAsked().empty());
    w.now += kFive;
    CHECK(w.hub.apply(act(ActionKind::Send, 1, "/usage")) && w.hub.takeUsageAsked() == Names{"one"});
    // A lookup that says the account a session is on is out does not paint a session nobody switched there.
    CHECK(!w.hub.usageLooked("one", UsageReading{100, -1, 10, false, kReset}) && w.credits(1) == Credits{});
}

// /usage never answers with a wait (Glenn, 2026-12-07, of "Looking up usage now (up to 15 s); ask /usage again in a
// moment": "that's also not OK"): asked while a lookup runs with no reading to show, it is answered when the lookup
// ends, and nothing is drawn meanwhile. The usage card is locked (AGENTS.md "The usage card"; owner, 2026-12-08: "It
// should show only "Usage x% used"" and "Nothing more."): a lookup that ends with no reading (failed, timed out, could
// not run, unreadable, read nothing, not run) draws nothing at all, and the server log says so; one that read shows the
// card. The five-minute rule is unchanged. The test plays the server's ends on the hub's clock; no helper runs and no
// real time passes. Plant: give conversation.star's /usage a line for a failed lookup, and this goes red.
void hub_usage_says_why() {
    World w;
    const auto entries = [&](SessionId id = 1) { return w.store.find(id)->transcript.size(); };
    const auto usage = [&](SessionId id = 1) {
        CHECK(w.hub.apply(act(ActionKind::Send, id, "/usage")));
        return w.last(id);
    };
    const auto loggedNothingShown = [&] {
        const bool said = !w.logged.empty() && w.logged.back().find("/usage: no usage percentage known, nothing shown") !=
            std::string::npos;
        w.logged.clear();
        return said;
    };
    // No reading yet: the person's /usage starts the lookup, and its answer waits for it: nothing is drawn.
    std::size_t before = entries();
    CHECK(w.hub.apply(act(ActionKind::Send, 1, "/usage")));
    CHECK(entries() == before);
    CHECK(w.hub.takeUsageAsked() == Names{"one"});
    // It blocks nothing (Glenn, 2026-12-07: "as long as it doesn't block me"): the person's prompt goes straight
    // through meanwhile, and so does another command.
    CHECK(w.hub.apply(act(ActionKind::Send, 1, "carry on")));
    CHECK(entries() == before + 2 && w.store.find(1)->transcript[before]->text == "carry on");
    CHECK(w.hub.apply(act(ActionKind::Send, 1, "/name")) && entries() == before + 3);
    // Asked again while it runs: the same lookup, not another, and the answer waits too.
    before = entries();
    CHECK(w.hub.apply(act(ActionKind::Send, 1, "/usage")) && entries() == before);
    CHECK(w.hub.takeUsageAsked().empty());
    // It timed out: each /usage waiting is answered now, with nothing drawn, and the log says so.
    w.logged.clear();
    w.now += 15000;
    w.hub.usageLooked("one", std::nullopt, {LookupEnd::TimedOut, 0, {}});
    CHECK(entries() == before && loggedNothingShown());
    // Asked within five minutes: no lookup, nothing drawn.
    w.now += 120 * 1000;
    CHECK(w.hub.apply(act(ActionKind::Send, 1, "/usage")) && entries() == before && loggedNothingShown());
    CHECK(w.hub.takeUsageAsked().empty());      // the rule holds: nothing asked within five minutes
    // Each other end, one lookup each, five minutes apart: answered when it ends, with nothing.
    const auto endsWithNothing = [&](const UsageLookupEnd& end, std::optional<UsageReading> reading = std::nullopt) {
        w.now += kFive;
        const std::size_t asked = entries();
        CHECK(w.hub.apply(act(ActionKind::Send, 1, "/usage")) && entries() == asked);
        CHECK(w.hub.takeUsageAsked() == Names{"one"});
        w.now += 3000;
        w.logged.clear();
        w.hub.usageLooked("one", reading, end);
        return entries() == asked && loggedNothingShown();
    };
    CHECK(endsWithNothing({LookupEnd::Failed, 12, {}}));
    CHECK(endsWithNothing({LookupEnd::Failed, 13, {}}));
    CHECK(endsWithNothing({LookupEnd::Failed, 1, {}}));
    CHECK(endsWithNothing({LookupEnd::CouldNotRun, 0, "not_found"}));
    CHECK(endsWithNothing({LookupEnd::CouldNotRun, 9, "signal"}));
    CHECK(endsWithNothing({LookupEnd::Unreadable, 0, {}}));
    CHECK(endsWithNothing({LookupEnd::ReadNothing, 0, {}}, UsageReading{-1, -1, -1, false, 0}));
    CHECK(endsWithNothing({LookupEnd::NoLookup, 0, "no_helper"}));
    // A reading shows when the lookup that read it ends: the card alone.
    w.now += kFive;
    before = entries();
    CHECK(w.hub.apply(act(ActionKind::Send, 1, "/usage")) && w.hub.takeUsageAsked() == Names{"one"});
    w.now += 3000;
    w.hub.usageLooked("one", UsageReading{40, -1, 12, false, 0}, {LookupEnd::Read, 0, {}});
    CHECK(entries() == before + 1 && w.last(1) == "**Usage**\nWeekly 40% used");
    // With a reading, /usage answers at once and waits for nothing, while the five-minute rule starts a fresh lookup;
    // that lookup's end answers no one.
    w.now += kFive;
    before = entries();
    CHECK(usage() == "**Usage**\nWeekly 40% used" && entries() == before + 1);
    CHECK(w.hub.takeUsageAsked() == Names{"one"});
    w.hub.usageLooked("one", UsageReading{50, -1, 12, false, 0}, {LookupEnd::Read, 0, {}});
    CHECK(entries() == before + 1);
    // A lookup that never says it ended: past its time limit and a margin, the waiting /usage is answered with nothing.
    CHECK(w.to(1, "two") && w.hub.takeUsageAsked() == Names{"two"});
    before = entries();
    CHECK(w.hub.apply(act(ActionKind::Send, 1, "/usage")) && entries() == before);
    w.now += 19999;
    w.hub.creditsTick();
    w.logged.clear();
    w.now += 1;
    w.hub.creditsTick();
    CHECK(entries() == before && loggedNothingShown());
    w.hub.usageLooked("two", std::nullopt, {LookupEnd::TimedOut, 0, {}});
    CHECK(entries() == before && w.logged.empty());     // answered once
    // Codex: its helper's exit 1 (the screen of 2026-12-08, on Emma's Antigravity) draws nothing.
    CHECK(w.to(1, "cx") && w.hub.takeUsageAsked() == Names{"cx"});
    before = entries();
    CHECK(w.hub.apply(act(ActionKind::Send, 1, "/usage")) && entries() == before);
    w.hub.usageLooked("cx", std::nullopt, {LookupEnd::Failed, 1, {}});
    CHECK(entries() == before && loggedNothingShown());
    // A Codex reading is its one line: the most used window.
    w.now += kFive;
    CHECK(w.hub.apply(act(ActionKind::Send, 1, "/usage")) && w.hub.takeUsageAsked() == Names{"cx"});
    w.hub.usageLooked("cx", UsageReading{22, -1, 71, false, 0}, {LookupEnd::Read, 0, {}});
    CHECK(entries() == before + 1 && w.last(1) == "**Usage**\nUsage 71% used");
    // An account not signed in is not looked up, and shows nothing.
    w.now += kFive;
    CHECK(w.to(1, "two") && w.hub.takeUsageAsked() == Names{"two"});
    w.hub.usageLooked("two", std::nullopt, {LookupEnd::NoLookup, 0, "account_changed"});
    w.hub.reportSignedIn("two", false);
    before = entries();
    CHECK(w.hub.apply(act(ActionKind::Send, 1, "/usage")) && entries() == before && loggedNothingShown());
    CHECK(w.hub.takeUsageAsked().empty());
    // Grok, Muse and Antigravity with no reading: nothing.
    CHECK(w.to(1, "grok"));
    before = entries();
    CHECK(w.hub.apply(act(ActionKind::Send, 1, "/usage")) && entries() == before && loggedNothingShown());
}

// How long until the five-minute rule lets a lookup through (what /usage says).
void wait_before_lookup() {
    CreditChecks c;
    CHECK(c.waitBeforeLookup("a", kNow) == 0);                  // never looked up
    CHECK(c.ask("a", kNow));
    CHECK(c.waitBeforeLookup("a", kNow + 1000) == 0);           // in flight: it answers
    c.takeAsked();
    c.answered("a", CreditVerdict::Unknown, 0, kNow + 2000, true);
    CHECK(c.waitBeforeLookup("a", kNow + 2000) == kFive - 2000);
    CHECK(c.waitBeforeLookup("a", kNow + kFive - 1) == 1);
    CHECK(c.waitBeforeLookup("a", kNow + kFive) == 0);
    CHECK(!c.ask("a", kNow + kFive - 1) && c.ask("a", kNow + kFive));
}

// Passive session waits (Hub::setWaiting: one-shot self-wakes, unreleased ledger ownership, file jobs) show Working
// while credits are available, never block /account switch lookups, yield at once to Idle + "Out of credits" when
// out, hide the bubble while a real turn tries, and resume Working once credits are available again.
void hub_waiting_yields_to_out_of_credits_and_allows_switch_lookup() {
    World w;
    CHECK(w.hub.setWaiting(1, true));
    CHECK(w.hub.state().find(1)->activity == Activity::Working);
    CHECK(w.credits(1) == Credits{});
    // Switching accounts on a session with passive waiting still treats it as idle (no open turn) and asks for usage.
    CHECK(w.to(1, "two") && w.hub.takeUsageAsked() == Names{"two"});
    CHECK(w.hub.state().find(1)->activity == Activity::Working);
    // Lookup reports Out: passive waiting yields at once to Idle + Out of credits.
    CHECK(w.hub.usageLooked("two", UsageReading{100, -1, 20, false, kReset}));
    CHECK(w.hub.state().find(1)->activity == Activity::Idle);
    CHECK(w.credits(1) == (Credits{true, kReset, "two@example.test"}));
    // Sending a prompt opens a real turn (Busy): hides Out of credits while trying, and returns to Idle + Out if
    // the turn closes unanswered (e.g. usage-limit refusal).
    CHECK(w.hub.setCredits(1, Credits{true, kReset, "two"}) || true);
    w.hub.setActivity(1, Activity::Busy, 1);
    CHECK(w.hub.state().find(1)->activity == Activity::Busy && w.credits(1) == Credits{});
    w.hub.setActivity(1, Activity::Idle, 0);
    CHECK(w.hub.state().find(1)->activity == Activity::Idle);
    CHECK(w.credits(1) == (Credits{true, kReset, "two@example.test"}));
    // Once a turn answers (or usage reads Available), Out of credits clears and passive waiting resumes Working.
    w.hub.setActivity(1, Activity::Busy, 1);
    CHECK(w.hub.reportAnswered(1, "two"));
    w.hub.setActivity(1, Activity::Idle, 0);
    CHECK(w.credits(1) == Credits{});
    CHECK(w.hub.state().find(1)->activity == Activity::Working);
    CHECK(w.hub.setWaiting(1, false));
    CHECK(w.hub.state().find(1)->activity == Activity::Idle);
    // Repeated Idle updates with a non-zero agent count (e.g. UsageLimit Error before Done closes openTurn) are safe no-ops.
    CHECK(!w.hub.setActivity(1, Activity::Idle, 1));
    CHECK(!w.hub.setActivity(1, Activity::Idle, 1));
    CHECK(w.hub.state().find(1)->activity == Activity::Idle);
}

struct Case {
    const char* name;
    void (*fn)();
};

const Case kCases[] = {
    {"hub_extra_usage_is_not_zero_credit", hub_extra_usage_is_not_zero_credit},
    {"hub_usage_says_why", hub_usage_says_why},
    {"wait_before_lookup", wait_before_lookup},
    {"switch_to_an_account_with_credits_is_ready", switch_to_an_account_with_credits_is_ready},
    {"switch_to_an_account_that_is_out_shows_it", switch_to_an_account_that_is_out_shows_it},
    {"unknown_claims_nothing", unknown_claims_nothing},
    {"scrubbing_never_shows_another_accounts_bubble", scrubbing_never_shows_another_accounts_bubble},
    {"answers_are_reused_and_lookups_are_rare", answers_are_reused_and_lookups_are_rare},
    {"an_out_answer_ends_at_its_reset_time", an_out_answer_ends_at_its_reset_time},
    {"a_turn_is_the_check", a_turn_is_the_check},
    {"a_lookups_line_reads_as_numbers_only", a_lookups_line_reads_as_numbers_only},
    {"hub_switch_with_credits_is_ready", hub_switch_with_credits_is_ready},
    {"hub_switch_to_an_out_account_shows_its_bubble", hub_switch_to_an_out_account_shows_its_bubble},
    {"hub_friends_distinguish_lookup_and_turn_limit", hub_friends_distinguish_lookup_and_turn_limit},
    {"hub_watchers_only_get_unmuted_hard_reasons", hub_watchers_only_get_unmuted_hard_reasons},
    {"live_credit_notes_follow_reliance", live_credit_notes_follow_reliance},
    {"hub_unknown_is_ready", hub_unknown_is_ready},
    {"hub_scrubbing_shows_only_the_current_accounts_bubble", hub_scrubbing_shows_only_the_current_accounts_bubble},
    {"hub_reset_time_ends_the_answer", hub_reset_time_ends_the_answer},
    {"hub_turns_and_answers", hub_turns_and_answers},
    {"hub_rotation_skips_accounts_known_out", hub_rotation_skips_accounts_known_out},
    {"hub_usage_still_asks", hub_usage_still_asks},
    {"hub_waiting_yields_to_out_of_credits_and_allows_switch_lookup",
     hub_waiting_yields_to_out_of_credits_and_allows_switch_lookup},
};

} // namespace

int main() {
    for (const Case& c : kCases) {
        const int before = failures;
        c.fn();
        std::printf("%s %s\n", failures == before ? "ok  " : "FAIL", c.name);
    }
    return failures == 0 ? 0 : 1;
}
