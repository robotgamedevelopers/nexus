// The trace walk of models/UsageAsks.tla over the real ClaudeUsageAsks (app/engine/claude_usage.h): seeded /usage in two
// conversations, switches, renewals, ends and time, and where the lookup is and who waits after each.
//   usage_asks_walk SEED STEPS OUT.tla [--faulty-old-answer]
#include "app/engine/claude_usage.h"
#include "app/outbound/tests/walk.h"

#include <array>
#include <cstdio>
#include <optional>

namespace {

using nexus::app::engine::ClaudeUsageAsks;

const std::string kAccount = "work";
const std::array<std::string, 2> kConversations{"one", "two"};
constexpr std::size_t kMostWaiting = 3;     // UsageAsksTrace.cfg

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    walk::Random random(args.seed);
    ClaudeUsageAsks asks;
    std::vector<std::string> records;
    std::uint64_t now = 1'800'000'000'000ULL;
    std::optional<std::uint64_t> last;      // the last request, until five minutes have passed
    std::uint64_t reset = 0;                // the reset time still ahead, 0 for none
    int waited = 0, late = 0, more = 0;     // what the walk must reach
    const auto emit = [&](const std::string& op) {
        const char* at = asks.in_flight(kAccount) ? "sent" : asks.waits_for_renewal(kAccount) ? "renewing" : "rest";
        records.push_back("[op |-> \"" + op + ", at |-> \"" + at + "\", waiting |-> [one |-> " +
                          std::to_string(asks.waiting(kAccount, "one")) + ", two |-> " +
                          std::to_string(asks.waiting(kAccount, "two")) + "]]");
    };
    // The engine's begin_claude_usage: at once, or after the account's renewal.
    const auto begin = [&] {
        if (random.below(3) == 0) {
            asks.renewing(kAccount);
        } else {
            if (last) ++more;
            asks.sent(kAccount, now);
            last = now;
        }
    };
    // Time, stopping where the rule changes.
    const auto pass = [&](std::uint64_t ms) {
        now += ms;
        if (reset != 0 && now >= reset) {
            reset = 0;
            emit("reset\"");
        }
        if (last && now - *last >= ClaudeUsageAsks::kEveryMs) {
            last.reset();
            emit("minutes\"");
        }
    };
    emit("init\"");
    while (static_cast<int>(records.size()) <= args.steps) {
        const std::string& c = kConversations[random.below(2)];
        switch (random.below(9)) {
            case 0:
            case 1:
            case 2: {
                if (asks.waiting(kAccount, c) >= kMostWaiting) break;
                if (asks.ask(kAccount, now)) begin();
                const bool waits = asks.on_its_way(kAccount);
                // --faulty-old-answer: the engine before 2026-12-28, which answered at once from an older reading.
                if (waits && args.faulty != "old-answer") asks.waits(kAccount, c, now);
                emit(waits ? "usage\", c |-> \"" + c + "\"" : "at-once\"");
                break;
            }
            case 3:
                if (!asks.ask(kAccount, now)) break;
                begin();
                emit("switch\"");
                break;
            case 4:
                if (!asks.waits_for_renewal(kAccount)) break;
                asks.sent(kAccount, now);
                last = now;
                emit("renewed\"");
                break;
            case 5: {
                if (!asks.on_its_way(kAccount)) break;
                const unsigned r = asks.in_flight(kAccount) ? random.below(3) : 0;
                if (r == 1) reset = 0;
                if (r == 2) reset = now + 60000 + 1000 * random.below(600);
                (void)asks.over(kAccount, r == 0 ? std::nullopt : std::make_optional(reset / 1000));
                emit(std::string("end\", r |-> \"") + (r == 0 ? "keep" : r == 1 ? "none" : "ahead") + "\"");
                break;
            }
            case 6:
                pass(7000);
                break;
            case 7: {
                const auto gone = asks.waited_out(now);
                if (gone.empty()) break;
                ++waited;
                late += asks.waiting(kAccount, "one") + asks.waiting(kAccount, "two") != 0;
                emit("waited\"");
                break;
            }
            case 8: {
                if (random.below(3) != 0) break;
                std::uint64_t to = last ? *last + ClaudeUsageAsks::kEveryMs : 0;
                if (reset != 0 && (to == 0 || reset < to)) to = reset;
                if (to > now) pass(to - now);
                break;
            }
        }
    }
    if (args.faulty.empty() && args.steps >= 600 && (waited == 0 || late == 0 || more == 0)) {
        std::fprintf(stderr, "usage_asks_walk: it reached too little: %d waited out, %d of them leaving others, %d after a reset\n",
                     waited, late, more);
        return 1;
    }
    return walk::write(args.out, "UsageAsksTraceData", records) ? 0 : 1;
}
