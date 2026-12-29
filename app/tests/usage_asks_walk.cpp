// The trace walk of models/UsageAsks.tla over the real ClaudeUsageAsks (app/engine/claude_usage.h): seeded /usage in two
// conversations on two accounts, their moves between them, renewals, ends and time, and after each where each lookup is,
// which cards it will write, and which the step drew and wrote. The cards themselves are the walk's, as the drivers keep
// them (show_usage, update_usage).
//   usage_asks_walk SEED STEPS OUT.tla [--faulty-waits | --faulty-moved]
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
    int more = 0, elsewhere = 0, dropped = 0, first = 0, twice = 0;   // what the walk must reach
    std::map<std::string, bool> known;                          // whether any figure of the account is
    std::map<std::uint64_t, std::pair<std::string, std::string>> cards;    // each card drawn: its conversation and account
    std::uint64_t number = 0;
    std::vector<std::string> drew;                              // by the step
    std::vector<std::pair<std::string, std::string>> wrote;
    const ClaudeUsageAsks::On where = [&](const std::string& c) { return on.at(c); };
    const auto pair = [](const std::string& c, const std::string& a) { return "<<\"" + c + "\", \"" + a + "\">>"; };
    const auto set = [](const std::vector<std::string>& items) {
        std::string out = "{";
        for (const std::string& item : items) out += (out.size() == 1 ? "" : ", ") + item;
        return out + "}";
    };
    const auto emit = [&](const std::string& op) {
        std::string at;
        for (const std::string& a : kAccounts) {
            at += (at.empty() ? "" : ", ") + a + " |-> \"" +
                  (asks.in_flight(a) ? "sent" : asks.waits_for_renewal(a) ? "renewing" : "rest") + "\"";
        }
        std::vector<std::string> open, drawn, written;
        for (const std::string& c : kConversations) {
            for (const std::string& a : kAccounts) {
                if (asks.open(a, c)) open.push_back(pair(c, a));
            }
        }
        for (const std::string& c : drew) drawn.push_back("\"" + c + "\"");
        for (const auto& [c, a] : wrote) written.push_back(pair(c, a));
        records.push_back("[op |-> \"" + op + ", at |-> [" + at + "], open |-> " + set(open) + ", drew |-> " + set(drawn) +
                          ", wrote |-> " + set(written) + "]");
        drew.clear();
        wrote.clear();
    };
    const auto draw = [&](const std::string& c) {
        cards[++number] = {c, on[c]};
        drew.push_back(c);
        return number;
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
                const bool shown = known[account] && args.faulty != "waits";    // --faulty-waits: the engine before
                const std::uint64_t card = shown ? draw(c) : 0;
                if (asks.ask(account, now)) begin(account);
                const bool then = asks.on_its_way(account);
                if (then) {
                    twice += asks.open(account, c);
                    asks.shows(account, c, card);
                }
                emit((then ? "usage\", c |-> \"" : "alone\", c |-> \"") + c + "\"");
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
                const bool read = r != 0 && random.below(2) != 0;       // else a reading with no window in it, or none
                const bool figure = r == 0 ? known[a] : read;           // is any known now
                std::vector<std::string> left;     // no card yet, and gone
                for (const std::string& who : kConversations) {
                    if (asks.open(a, who) && on[who] != a) left.push_back(who);
                }
                for (const auto& [who, card] : asks.over(a, r == 0 ? std::nullopt : std::make_optional(reset[a] / 1000), where)) {
                    left.erase(std::remove(left.begin(), left.end(), who), left.end());
                    if (!figure) continue;      // the drivers draw nothing, and change nothing
                    if (card == 0) {
                        draw(who);
                        ++first;
                        continue;
                    }
                    elsewhere += on[who] != a;
                    // --faulty-moved: the card gets the figures of the account its conversation is on.
                    wrote.emplace_back(cards.at(card).first, args.faulty == "moved" ? on[who] : cards.at(card).second);
                }
                dropped += static_cast<int>(left.size());
                if (r != 0) known[a] = read;
                emit("end\", a |-> \"" + a + "\", r |-> \"" + (r == 0 ? "keep" : r == 1 ? "none" : "ahead") +
                     "\", f |-> " + walk::boolean(read));
                break;
            }
            case 6:
                pass(7000);
                break;
            case 7:                                     // a turn on the account says a figure
                if (known[a] || random.below(20) != 0) break;
                known[a] = true;
                emit("learns\", a |-> \"" + a + "\"");
                break;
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
    if (args.faulty.empty() && args.steps >= 600 && (more == 0 || elsewhere == 0 || first == 0 || dropped == 0 || twice == 0)) {
        std::fprintf(stderr, "usage_asks_walk: it reached too little: %d after a reset, %d written where the conversation had "
                             "moved, %d drawn at the end, %d dropped, %d asked again meanwhile\n",
                     more, elsewhere, first, dropped, twice);
        return 1;
    }
    return walk::write(args.out, "UsageAsksTraceData", records) ? 0 : 1;
}
