// The trace walk of models/UsageAsks.tla over the real ClaudeUsageAsks (app/engine/claude_usage.h): seeded /usage in two
// conversations on two accounts, their moves between them, renewals, ends and time, and where each lookup is and who
// waits for it after each.
//   usage_asks_walk SEED STEPS OUT.tla [--faulty-old-answer | --faulty-moved]
#include "app/engine/claude_usage.h"
#include "app/outbound/tests/walk.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <map>
#include <optional>

namespace {

using nexus::app::engine::ClaudeUsageAsks;

const std::array<std::string, 2> kConversations{"one", "two"};
const std::array<std::string, 2> kAccounts{"a", "b"};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    walk::Random random(args.seed);
    ClaudeUsageAsks asks;
    std::vector<std::string> records;
    std::uint64_t now = 1'800'000'000'000ULL;
    std::map<std::string, std::string> on{{"one", "a"}, {"two", "a"}};
    std::map<std::string, std::optional<std::uint64_t>> last;   // the last request, until five minutes have passed
    std::map<std::string, std::uint64_t> reset;                 // the reset time still ahead, 0 for none
    int waited = 0, late = 0, more = 0, went_on = 0, dropped = 0, second = 0;   // what the walk must reach
    std::vector<std::string> answered;                          // by the step
    // --faulty-moved: the engine that answered a conversation whatever account it was on by then.
    const ClaudeUsageAsks::On where = [&](const std::string& c) { return on.at(c); };
    const auto emit = [&](const std::string& op) {
        std::string at;
        for (const std::string& a : kAccounts) {
            at += (at.empty() ? "" : ", ") + a + " |-> \"" +
                  (asks.in_flight(a) ? "sent" : asks.waits_for_renewal(a) ? "renewing" : "rest") + "\"";
        }
        const auto set = [](const std::vector<std::string>& names) {
            std::string out = "{";
            for (const std::string& name : names) out += (out.size() == 1 ? "\"" : ", \"") + name + "\"";
            return out + "}";
        };
        std::vector<std::string> waits;
        for (const std::string& c : kConversations) {
            if (asks.waiting(c)) waits.push_back(c);
        }
        records.push_back("[op |-> \"" + op + ", at |-> [" + at + "], waiting |-> " + set(waits) + ", answered |-> " + set(answered) + "]");
        answered.clear();
    };
    // The engine's begin_claude_usage: at once, or after the account's renewal.
    const auto begin = [&](const std::string& a) {
        if (random.below(3) == 0) {
            asks.renewing(a);
        } else {
            if (last[a]) ++more;
            asks.sent(a, now);
            last[a] = now;
        }
    };
    // Time, stopping where a rule changes.
    const auto pass = [&](std::uint64_t ms) {
        now += ms;
        for (const std::string& a : kAccounts) {
            if (reset[a] != 0 && now >= reset[a]) {
                reset[a] = 0;
                emit("reset\", a |-> \"" + a + "\"");
            }
            if (last[a] && now - *last[a] >= ClaudeUsageAsks::kEveryMs) {
                last[a].reset();
                emit("minutes\", a |-> \"" + a + "\"");
            }
        }
    };
    emit("init\"");
    while (static_cast<int>(records.size()) <= args.steps) {
        const std::string& c = kConversations[random.below(2)];
        const std::string& a = kAccounts[random.below(2)];
        switch (random.below(9)) {
            case 0:
            case 1:
            case 2: {
                const std::string account = on[c];
                asks.asks_anew(c);
                if (asks.ask(account, now)) begin(account);
                const bool waits = asks.on_its_way(account);
                // --faulty-old-answer: the engine before 2026-12-28, which answered at once from an older reading.
                if (waits && args.faulty != "old-answer") asks.waits(c, now);
                if (!waits) answered = {c};
                emit((waits ? "usage\", c |-> \"" : "at-once\", c |-> \"") + c + "\"");
                break;
            }
            case 3:
                if (on[c] == a) break;
                on[c] = a;
                if (random.below(3) != 0 && asks.ask(a, now)) begin(a);     // else the server's own move
                emit("moves\", c |-> \"" + c + "\", a |-> \"" + a + "\"");
                break;
            case 4:
                if (!asks.waits_for_renewal(a)) break;
                asks.sent(a, now);
                last[a] = now;
                emit("renewed\", a |-> \"" + a + "\"");
                break;
            case 5: {
                if (!asks.on_its_way(a)) break;
                const unsigned r = asks.in_flight(a) ? random.below(3) : 0;
                if (r == 1) reset[a] = 0;
                if (r == 2) reset[a] = now + 60000 + 1000 * random.below(600);
                std::vector<std::string> before;
                for (const std::string& who : kConversations) {
                    if (asks.waiting(who) && on[who] != a) before.push_back(who);
                }
                answered = asks.over(a, r == 0 ? std::nullopt : std::make_optional(reset[a] / 1000), now,
                                     args.faulty == "moved" ? ClaudeUsageAsks::On([&](const std::string&) { return a; }) : where);
                for (const std::string& who : before) {
                    const bool card = std::count(answered.begin(), answered.end(), who) != 0;
                    ++(card ? second : asks.waiting(who) ? went_on : dropped);
                }
                emit("end\", a |-> \"" + a + "\", r |-> \"" + (r == 0 ? "keep" : r == 1 ? "none" : "ahead") + "\"");
                break;
            }
            case 6:
                pass(7000);
                break;
            case 7: {
                const auto still = [&] { return int(asks.waiting("one")) + int(asks.waiting("two")); };
                const int before = still();
                answered = asks.waited_out(now, where);
                if (still() == before) break;
                ++waited;
                late += still() != 0;
                emit("waited\"");
                break;
            }
            case 8: {
                if (random.below(3) != 0) break;
                std::uint64_t to = 0;
                for (const std::string& of : kAccounts) {
                    for (const std::uint64_t t : {last[of] ? *last[of] + ClaudeUsageAsks::kEveryMs : 0, reset[of]}) {
                        if (t > now && (to == 0 || t < to)) to = t;
                    }
                }
                if (to > now) pass(to - now);
                break;
            }
        }
    }
    if (args.faulty.empty() && args.steps >= 600 && (waited == 0 || late == 0 || more == 0 || went_on == 0 || dropped == 0 || second == 0)) {
        std::fprintf(stderr, "usage_asks_walk: it reached too little: %d waited out, %d of them leaving others, %d after a "
                             "reset, %d moved and waiting on, %d moved and sent away, %d answered on another account\n",
                     waited, late, more, went_on, dropped, second);
        return 1;
    }
    return walk::write(args.out, "UsageAsksTraceData", records) ? 0 : 1;
}
