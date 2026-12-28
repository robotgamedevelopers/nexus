// Unit tests of how a usage lookup ended and its server log line (src/server/usage_lookup.h). Glenn, 2026-12-05: one
// account's /usage said "Unavailable" while another's worked, and the server log had no line about the lookup. Every
// end is named here, from fake command results: no process, no time, no socket, no network, no account directory.

#include <cstdio>
#include <string>
#include <tuple>
#include <vector>

#include "server/usage_lookup.h"
#include "sync/actions.h"
#include "sync/hub.h"

namespace {

using namespace nexus;
using sync::LookupEnd;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

CommandResult exited(int code, std::string out = {}, std::string err = {}) {
    CommandResult r;
    r.end = CommandResult::End::Exited;
    r.code = code;
    r.out = std::move(out);
    r.err = std::move(err);
    return r;
}

CommandResult ended(CommandResult::End end, int code = 0, std::string err = {}) {
    CommandResult r;
    r.end = end;
    r.code = code;
    r.err = std::move(err);
    return r;
}

bool has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

// A reading: the windows read, and the line says them.
void a_reading_is_read() {
    const auto r = exited(0, "40 -1 12 0 0\n");
    const auto o = usageLookupOutcome(r);
    CHECK(o.end.how == LookupEnd::Read && o.reading == (sync::UsageReading{40, -1, 12, false, 0}));
    const auto line = usageLookupLogLine("claude-main", o, &r);
    CHECK(line == "account claude-main: usage lookup read: weekly 40% used, Fable -, short window 12%");
}

// The helper answered and read no window at all: said so, never a bare nothing.
void a_reading_with_no_window_is_said() {
    const auto r = exited(0, "-1 -1 -1 0 0\n");
    const auto o = usageLookupOutcome(r);
    CHECK(o.end.how == LookupEnd::ReadNothing && o.reading.has_value());
    CHECK(usageLookupLogLine("a", o, &r) == "account a: usage lookup answered with no usage window");
    const auto r2 = exited(0, "-1 -1 -1 1 0\nbucket 300 25 gemini-4-carbon\n");
    const auto o2 = usageLookupOutcome(r2);
    CHECK(o2.end.how == LookupEnd::Read && o2.reading && o2.reading->buckets.size() == 1);
    CHECK(usageLookupLogLine("agy", o2, &r2) == "account agy: usage lookup read: 1 model quota bucket(s), extra usage on");
}

// Cut at the limit: timed out, with the limit named, never "unavailable" or a failure.
void a_timeout_is_timed_out() {
    const auto r = ended(CommandResult::End::TimedOut);
    const auto o = usageLookupOutcome(r);
    CHECK(o.end.how == LookupEnd::TimedOut && !o.reading);
    CHECK(usageLookupLogLine("a", o, &r) == "account a: usage lookup timed out at 15 s");
    CHECK(sync::kUsageLookupSeconds == 15);
}

// A non-zero exit: failed, with the code.
void an_exit_is_failed_with_its_code() {
    const auto r = exited(12);
    const auto o = usageLookupOutcome(r);
    CHECK(o.end.how == LookupEnd::Failed && o.end.code == 12 && !o.reading);
    CHECK(usageLookupLogLine("a", o, &r) == "account a: usage lookup failed: exited with code 12");
    // A stderr line is kept as a clue, its first line only, with what could be private redacted.
    const auto noisy = exited(13, {}, "Error: token sk-ant-oat01-AAAAAAAAAAAAAAAAAAAA for person@example.com refused\n"
                                      "second line\n");
    const auto line = usageLookupLogLine("a", usageLookupOutcome(noisy), &noisy);
    CHECK(line == "account a: usage lookup failed: exited with code 13; stderr: Error: token [redacted] for [email] "
                  "refused");
    CHECK(!has(line, "sk-ant") && !has(line, "example.com") && !has(line, "second line"));
}

// Never ran, or was killed: could not run, with why.
void a_run_that_never_ran_is_said() {
    for (const auto& [end, code, why, said] :
         {std::tuple{CommandResult::End::NotFound, 0, "not_found", "could not run: program not found"},
          std::tuple{CommandResult::End::NotStarted, 0, "not_started", "could not run: did not start"},
          std::tuple{CommandResult::End::Signaled, 9, "signal", "could not run: killed by signal 9"}}) {
        const auto r = ended(end, code);
        const auto o = usageLookupOutcome(r);
        CHECK(o.end == (sync::UsageLookupEnd{LookupEnd::CouldNotRun, code, why}) && !o.reading);
        CHECK(usageLookupLogLine("a", o, &r) == std::string("account a: usage lookup ") + said);
    }
}

// Output that is not the helpers' one line: unreadable, with its size and never its text.
void unreadable_output_is_said_without_its_text() {
    const auto r = exited(0, "{\"access_token\": \"secret\"}\n");
    const auto o = usageLookupOutcome(r);
    CHECK(o.end.how == LookupEnd::Unreadable && !o.reading);
    const auto line = usageLookupLogLine("a", o, &r);
    CHECK(line == "account a: usage lookup output unreadable (" + std::to_string(r.out.size()) + " bytes)");
    CHECK(!has(line, "secret"));
}

// No lookup at all: the reason word, nothing of the run.
void no_lookup_says_why() {
    const UsageLookupOutcome o{std::nullopt, {LookupEnd::NoLookup, 0, "no_helper"}};
    CHECK(usageLookupLogLine("a", o, nullptr) == "account a: usage lookup not run: no_helper");
}

// The redaction alone: addresses, long tokens, control bytes, length.
void redaction() {
    CHECK(redactedFirstLine("") == "");
    CHECK(redactedFirstLine("  \n  ") == "");
    CHECK(redactedFirstLine("Traceback (most recent call last):\n  File x") == "Traceback (most recent call last):");
    CHECK(redactedFirstLine("Bearer eyJhbGciOiJIUzI1NiJ9.payload") == "Bearer [redacted]");
    CHECK(redactedFirstLine("to=<a.b@c.d>") == "[email]");
    CHECK(redactedFirstLine("dir=/Users/x/.nexus/server/accounts/main") == "[redacted]");
    CHECK(redactedFirstLine("bell\a here") == "bell here");
    CHECK(redactedFirstLine("a " + std::string(200, 'y') + " z") == "a [redacted] z");
    std::string many;
    for (int i = 0; i < 100; ++i) many += "word ";
    const auto cut = redactedFirstLine(many);
    CHECK(cut.size() == 163 && cut.ends_with("..."));
}

// An ended access token is said as such, apart from a request that failed.
void an_ended_token_is_said() {
    const auto r = exited(kLoginTokenEnded);
    CHECK(usageLookupLogLine("a", usageLookupOutcome(r), &r) ==
          "account a: usage lookup failed: exited with code 14 (the login's access token has ended)");
}

// Which lookups wait for a renewal: Claude's whose token ended, once; each answer of the renewer moves on one waiting.
void only_an_ended_claude_token_waits() {
    using Next = UsageRenewals::Next;
    UsageRenewals u;
    CHECK(!u.waits("a", "claude", exited(13)) && !u.waits("a", "claude", exited(0, "1 2 3")));
    CHECK(!u.waits("a", "codex", exited(14)) && !u.waits("a", "claude", ended(CommandResult::End::Signaled, 14)));
    CHECK(u.next("a") == Next::None && !u.wanted("a"));
    u.renewed("a", "renewed");      // the renewer's own work, for no lookup
    CHECK(u.next("a") == Next::None);
    CHECK(u.waits("a", "claude", exited(14)) && u.wanted("a") && !u.wanted("b"));
    u.renewed("b", "renewed");
    CHECK(u.next("a") == Next::Wait);
    u.renewed("a", "not-due");
    CHECK(u.next("a") == Next::Again && !u.wanted("a"));
    CHECK(!u.waits("a", "claude", exited(14)) && u.next("a") == Next::None);    // the second: its end stands
    for (const char* outcome : {"deferred", "interrupted", "revoked", "refused: x", "cut: x", ""}) {
        CHECK(u.waits("a", "claude", exited(14)));
        u.renewed("a", outcome);
        CHECK(u.next("a") == Next::Failed && !u.wanted("a"));
        u.renewed("a", "renewed");  // later, for a driver: this lookup has failed
        CHECK(u.next("a") == Next::Failed);
        u.over("a");
        CHECK(u.next("a") == Next::None);
    }
}

// An idle session on a Claude account whose stored token has ended, and the server's loop over the real hub and
// UsageRenewals with a made-up helper: `renewal` is what its renewer answers, and `live` whether that leaves a token.
struct Idle {
    sync::MemoryStore store;
    sync::Hub hub{store};
    std::uint64_t now = 1'796'000'000'000;
    UsageRenewals renewals;
    bool live = false;
    int lookups = 0, renewed = 0;
    std::vector<std::string> log, quiet;

    Idle() {
        hub.goalsWith([this] { return now; });
        hub.quietLogWith([this](const std::string& line) { quiet.push_back(line); });
        hub.probeSignInWith([](const accounts::Account&) { return true; });
        sync::Action ensure;
        ensure.kind = sync::ActionKind::Ensure;
        ensure.aiName = "ada";
        CHECK(hub.apply(ensure));
        accounts::Registry registry;
        for (const char* name : {"acct", "other"}) {
            accounts::Account a;
            a.name = name;
            a.provider = "claude";
            a.email = std::string(name) + "@example.test";
            a.billing = accounts::Billing::Subscription;
            registry.accounts.push_back(a);
        }
        registry.ais = {accounts::AI{"ada", {"acct", "other"}, "acct"}};
        hub.useAccounts(registry, nullptr);
        hub.adoptDefaults();
        hub.takeUsageAsked();
    }
    void usage() {
        sync::Action a;
        a.kind = sync::ActionKind::Send;
        a.session = 1;
        a.text = "/usage";
        CHECK(hub.apply(a));
    }
    // Server::refreshSubscriptionUsage and Server::renewLogins, a pass at a time, until nothing is in flight.
    void serve(const std::string& renewal, bool leavesLive, const std::string& reading = "7 3 12 0 0\n") {
        for (const std::string& name : hub.takeUsageAsked()) {
            for (int pass = 0;; ++pass) {
                CHECK(pass < 5);
                if (pass == 5) return;
                ++lookups;
                now += 200;
                const CommandResult r = live ? exited(0, reading) : exited(14);
                if (renewals.waits(name, "claude", r)) {
                    CHECK(hub.creditChecks().flying().contains(name));      // in flight still, for the hub
                    CHECK(renewals.wanted(name));
                    ++renewed;
                    now += 900;
                    live = leavesLive;
                    renewals.renewed(name, renewal);
                    if (renewals.next(name) == UsageRenewals::Next::Again) continue;
                    renewals.over(name);
                }
                const auto o = usageLookupOutcome(r);
                log.push_back(usageLookupLogLine(name, o, &r));
                hub.usageLooked(name, o.reading, o.end);
                break;
            }
        }
    }
    std::size_t entries() { return store.find(1)->transcript.size(); }
    std::string last() { return store.find(1)->transcript.back()->text; }
};

// /usage in the idle session: one renewal, one lookup after it, and the card in the session that waits.
void an_ended_token_is_renewed_once_and_the_card_comes() {
    Idle w;
    const auto before = w.entries();
    w.usage();
    CHECK(w.entries() == before);
    w.serve("renewed", true);
    CHECK(w.renewed == 1 && w.lookups == 2);
    CHECK(w.entries() == before + 1 && w.last() == "**Usage**\nWeekly 7% used\nFable 3% used");
    CHECK(w.store.find(1)->transcript.back()->answer);      // drawn in hide mode
    CHECK(w.log == std::vector<std::string>{"account acct: usage lookup read: weekly 7% used, Fable 3%, short window 12%"});
    CHECK(w.quiet.empty() && w.hub.usageWaiting().empty());
}

// A renewal that leaves no live token: one line, no card, and no second renewal, whoever asks again within the rule.
void a_renewal_that_fails_ends_the_lookup() {
    for (const char* outcome : {"deferred", "interrupted", "revoked", "refused: x"}) {
        Idle w;
        const auto before = w.entries();
        w.usage();
        w.serve(outcome, false);
        w.usage();
        w.serve(outcome, false);
        CHECK(w.renewed == 1 && w.lookups == 1 && w.entries() == before && w.log.size() == 1);
        CHECK(has(w.log[0], "exited with code 14") && w.hub.usageWaiting().empty());
    }
    // Said renewed, and the token ended all the same: no loop.
    Idle w;
    w.usage();
    w.serve("renewed", false);
    CHECK(w.renewed == 1 && w.lookups == 2 && w.log.size() == 1);
}

// A person's switch to an account is the same lookup: its ended token is renewed, and its credits are shown.
void a_switch_to_an_ended_login_is_looked_up() {
    Idle w;
    sync::Action set;
    set.kind = sync::ActionKind::SetAccount;
    set.session = 1;
    set.text = "other";
    CHECK(w.hub.apply(set));
    CHECK(w.hub.creditChecks().flying().contains("other"));
    w.serve("renewed", true, "100 3 12 0 1796093600\n");
    CHECK(w.renewed == 1 && w.lookups == 2);
    CHECK(w.hub.creditChecks().shownRaw(1).has_value());
}

struct Case {
    const char* name;
    void (*fn)();
};

const Case kCases[] = {
    {"a_reading_is_read", a_reading_is_read},
    {"a_reading_with_no_window_is_said", a_reading_with_no_window_is_said},
    {"a_timeout_is_timed_out", a_timeout_is_timed_out},
    {"an_exit_is_failed_with_its_code", an_exit_is_failed_with_its_code},
    {"a_run_that_never_ran_is_said", a_run_that_never_ran_is_said},
    {"unreadable_output_is_said_without_its_text", unreadable_output_is_said_without_its_text},
    {"no_lookup_says_why", no_lookup_says_why},
    {"redaction", redaction},
    {"an_ended_token_is_said", an_ended_token_is_said},
    {"only_an_ended_claude_token_waits", only_an_ended_claude_token_waits},
    {"an_ended_token_is_renewed_once_and_the_card_comes", an_ended_token_is_renewed_once_and_the_card_comes},
    {"a_renewal_that_fails_ends_the_lookup", a_renewal_that_fails_ends_the_lookup},
    {"a_switch_to_an_ended_login_is_looked_up", a_switch_to_an_ended_login_is_looked_up},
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
