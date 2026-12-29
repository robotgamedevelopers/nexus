// The trace walk of models/ClaudeRenewals.tla over the real book (app/engine/claude_renewals.h): seeded refusals,
// starts, minutes, runs and their ends, and the book's own view after each.
//   claude_renewals_walk SEED STEPS OUT.tla [--faulty-forget-refusal]
#include "app/engine/claude_renewals.h"
#include "app/outbound/tests/walk.h"

#include <cstdio>

namespace {

using nexus::app::engine::ClaudeRenewals;
using nexus::app::engine::RenewalOutcome;

const std::string kAccount = "work";

const char* told(ClaudeRenewals::Then then) {
    switch (then) {
        case ClaudeRenewals::Then::nothing: return "none";
        case ClaudeRenewals::Then::go_on: return "go-on";
        case ClaudeRenewals::Then::release: return "release";
        case ClaudeRenewals::Then::sign_in: return "sign-in";
    }
    return "none";
}

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    walk::Random random(args.seed);
    ClaudeRenewals book;
    std::vector<std::string> records;
    std::uint64_t now = 1'800'000'000'000ULL;
    std::uint64_t next_look = now;      // when the pace allows another run
    int deferred = 0;                   // deferrals in a row
    const auto emit = [&](const char* op, const char* then) {
        const auto v = book.view(kAccount, now);
        records.push_back(std::string("[op |-> \"") + op + "\", running |-> " + walk::boolean(v.running) + ", forced |-> " +
                          walk::boolean(v.forced) + ", asked |-> " + walk::boolean(v.asked) + ", owed |-> " +
                          walk::boolean(v.owed) + ", caught |-> " + walk::boolean(v.caught) + ", start |-> " + walk::boolean(v.start) + ", startNow |-> " + walk::boolean(v.start_now) + ", looked |-> " + walk::boolean(v.looked) + ", replaced |-> " +
                          walk::boolean(v.replaced) + ", answers |-> " + std::to_string(v.answers) + ", then |-> \"" + then +
                          "\", waits |-> " + walk::boolean(book.waits(kAccount)) + "]");
    };
    emit("init", "none");
    // First what chance alone seldom reaches: a look's own run, no driver on the account, that finds the login lost.
    book.look(kAccount);
    emit("look", "none");
    if (book.due({}, now).empty()) return 1;
    next_look = now + ClaudeRenewals::kLookMs;
    emit("run", "none");
    emit("bad", told(book.ended(kAccount, RenewalOutcome::revoked, now).then));
    while (static_cast<int>(records.size()) <= args.steps) {
        const auto v = book.view(kAccount, now);
        switch (random.below(11)) {
            case 0:
            case 1: {
                const bool faulty = args.faulty == "forget-refusal" && v.running && !v.caught && v.answers < 2;
                const bool answered = faulty || book.refused(kAccount, now);
                emit("refused", answered ? "none" : "sign-in");
                break;
            }
            case 2:
                book.ended_token(kAccount);
                emit("ended", "none");
                break;
            case 3:
                if (book.waits(kAccount)) break;
                emit("start", "none");
                break;
            case 4:
            case 5: {
                // Without a driver on the account now and then: then only what is asked for runs.
                std::vector<ClaudeRenewals::Use> uses;
                if (random.below(v.start_now ? 2 : 3) != 0) uses.push_back({kAccount, random.below(2) == 0});
                const auto runs = book.due(uses, now);
                if (runs.empty()) break;
                next_look = now + (deferred >= ClaudeRenewals::kDeferredSlow ? ClaudeRenewals::kSlowMs : ClaudeRenewals::kLookMs);
                emit("run", "none");
                break;
            }
            case 6:
                if (now >= next_look) break;
                now = next_look;
                if (v.answers > 0 && book.view(kAccount, now).answers == 0) emit("window", "none");
                emit("minute", "none");
                break;
            case 7: {
                if (!v.running) break;
                static constexpr RenewalOutcome kEnds[] = {
                    RenewalOutcome::renewed, RenewalOutcome::not_due, RenewalOutcome::revoked, RenewalOutcome::interrupted,
                    RenewalOutcome::deferred, RenewalOutcome::no_settings, RenewalOutcome::other_email, RenewalOutcome::none};
                // A look's own run often finds the login lost: what it then says is what is walked for.
                const unsigned i = v.looked && random.below(2) == 0 ? 2 + random.below(2) : random.below(8);
                // A bad answer about a login since replaced is none (ended).
                const bool replaced = v.replaced && kEnds[i] != RenewalOutcome::renewed;
                deferred = kEnds[i] == RenewalOutcome::deferred && !replaced ? deferred + 1 : 0;
                const auto end = book.ended(kAccount, kEnds[i], now);
                // No sign-in stored is a bad answer only to those who wait for one.
                const bool waited = v.forced || v.caught || v.start;
                emit(i == 0 ? "renewed" : i == 1 || (i == 7 && !waited) ? "live" : i < 4 || i == 7 ? "bad" : "none",
                     told(end.then));
                break;
            }
            case 10:
                if (random.below(4) != 0 || v.running || v.asked || v.start_now || !(v.start || v.owed)) break;
                book.nobody_waits(kAccount);
                emit("nobody", "none");
                break;
            case 9:
                book.look(kAccount);
                emit("look", "none");
                break;
            case 8:
                if (random.below(6) == 0) {
                    book.signed_in(kAccount);
                    next_look = now;
                    deferred = 0;
                    emit("signed-in", "release");
                } else if (!v.start && !v.asked && !v.owed) {     // a look with nothing else owed
                    book.look(kAccount);
                    emit("look", "none");
                }
                break;
        }
    }
    return walk::write(args.out, "ClaudeRenewalsTraceData", records) ? 0 : 1;
}
