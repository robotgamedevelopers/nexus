// The notes' trace walk (models/NotesTrace.tla): a seeded random walk of wakes and the board's take, each step decided
// by the server's own code (src/sync/notes.h postWake, cancelWake, dueWakes, wakeStep, removeWake, batchId,
// receiptNames, takeNote, noteFor, encodeNotes and decodeNotes, as Hub::deliverNote, Drivers::serveWakes, Drivers::notesQuery and server/note_store.h
// call them), written as NotesTraceData.tla for TLC to check against models/Notes.tla.
//
//   notes_walk <seed> <steps> <out.tla> [--faulty-mid_turn | --faulty-fires_twice | --faulty-lost | --faulty-double_take]
//
// Each fault puts back one rule's opposite (models/Notes.tla Bug); each walk with one must be rejected.
//
// Asked for RepeatWakesTraceData.tla, it walks timers instead (repeatWalk below; models/RepeatWakesTrace.tla), with
// the faults of models/RepeatWakes.tla Bug: mid_turn, fires_twice, burst, drift, once, id_receipt, stack,
// cancel_memory.
//
// Two AIs, model "a" and "b" (ada and bo); up to three wakes, model 1 to 3 in posting order; one shared note on the
// board from the start. The notes file is a string; the store's receipts a set. No time, no OS.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "sync/notes.h"

namespace {

using namespace nexus::sync;

struct Rng {
    std::uint64_t s;
    std::uint64_t next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s;
    }
    unsigned below(unsigned n) { return static_cast<unsigned>(next() % n); }
};

const char* kAIs[] = {"ada", "bo"};
const char* modelAI(const std::string& ai) { return ai == "ada" ? "a" : ai == "bo" ? "b" : "none"; }
const char* flag(bool b) { return b ? "TRUE" : "FALSE"; }

std::string set(const std::set<int>& s) {
    std::string out = "{";
    for (int v : s) out += (out.size() > 1 ? ", " : "") + std::to_string(v);
    return out + "}";
}

std::string names(const std::set<std::string>& s) {
    std::string out = "{";
    for (const std::string& v : s) out += std::string(out.size() > 1 ? ", " : "") + "\"" + modelAI(v) + "\"";
    return out + "}";
}


// ---- Timers (models/RepeatWakes.tla): one AI, ada, sets up to three timers for itself, model 1 to 3 in posting order,
// over keys "j" and "k", each first due 1 or 2 ticks ahead and repeating every 2 or 3. A model tick is five minutes of
// the code's clock (the shortest period the code takes), counted from kBase; the clock stops at kHorizon ticks. The
// notes file is a string; the store's receipts a set of the code's delivery ids.
constexpr std::uint64_t kBase = 1'796'200'000'000;
constexpr std::uint64_t kTick = 5 * 60 * 1000;
constexpr int kHorizon = 40;

int repeatWalk(std::uint64_t seed, long steps, const std::string& outPath, const std::string& fault) {
    Rng rng{seed * 2654435761u + 11};
    int now = 0;
    const auto wall = [&] { return kBase + static_cast<std::uint64_t>(now) * kTick; };
    const auto tick = [](std::uint64_t ms) { return static_cast<int>((ms - kBase) / kTick); };
    std::string why;
    Notes mem;
    std::string file = encodeNotes(mem);
    std::set<std::string> receipts;           // the code's delivery ids (sync::deliveryId)
    std::map<std::string, int> model;         // wake id to model number
    std::map<int, std::string> keyOf;
    std::map<int, int> startOf, periodOf, lastAt;
    std::set<int> cancelled, replaced;
    std::set<std::pair<int, int>> fired;
    bool up = true, turn = false, unsaved = false;
    bool again = false, mid = false, burst = false, stale = false, skipped = false, late = false;

    const auto dues = [&](const Notes& n) {
        std::map<int, int> d;
        for (const Wake& w : n.wakes) d[model.at(w.id)] = tick(w.due);
        return d;
    };
    const auto tuple = [](const std::map<int, int>& m, int none) {
        std::string out = "<<";
        for (int k = 1; k <= 3; ++k) out += (k > 1 ? ", " : "") + std::to_string(m.contains(k) ? m.at(k) : none);
        return out + ">>";
    };
    const auto pairs = [](const std::set<std::pair<int, int>>& s) {
        std::string out = "{";
        for (const auto& [t, d] : s) out += (out.size() > 1 ? ", " : "") + ("<<" + std::to_string(t) + ", " +
                                            std::to_string(d) + ">>");
        return out + "}";
    };
    // A receipt as the model names it: <<timer, due>>, or <<timer, 0>> for one named by the wake's id alone.
    const auto receipt = [&](const std::string& id) {
        const auto at = id.find('@');
        const int t = model.at(id.substr(0, at));
        return std::pair{t, at == std::string::npos ? 0 : tick(std::stoull(id.substr(at + 1)))};
    };
    std::optional<Notes> inFile = decodeNotes(file);
    const auto record = [&] {
        std::set<std::pair<int, int>> rs;
        for (const std::string& id : receipts) rs.insert(receipt(id));
        std::ostringstream r;
        r << "[up |-> " << flag(up) << ", now |-> " << now << ", turn |-> " << flag(turn) << ", key |-> <<";
        for (int k = 1; k <= 3; ++k) r << (k > 1 ? ", " : "") << "\"" << (keyOf.contains(k) ? keyOf[k] : "none") << "\"";
        std::set<int> cs(cancelled), rp(replaced);
        r << ">>, start |-> " << tuple(startOf, 0) << ", period |-> " << tuple(periodOf, 0)
          << ", mem |-> " << tuple(up ? dues(mem) : std::map<int, int>{}, 0) << ", file |-> " << tuple(dues(inFile ? *inFile : mem), 0)
          << ", receipts |-> " << pairs(rs) << ", cancelled |-> " << set(cs) << ", replaced |-> " << set(rp)
          << ", fired |-> " << pairs(fired) << ", lastAt |-> " << tuple(lastAt, -1) << ", again |-> " << flag(again)
          << ", mid |-> " << flag(mid) << ", burst |-> " << flag(burst) << ", stale |-> " << flag(stale)
          << ", skipped |-> " << flag(skipped) << ", late |-> " << flag(late) << "]";
        return r.str();
    };
    // The notes written whole (NoteStore::save) and read back as the next server would.
    const auto save = [&] {
        file = encodeNotes(mem);
        inFile = decodeNotes(file);
    };
    // A delivered or passed timer moved on: the code's wakeDelivered, or the fault's rule in its place.
    const auto advance = [&](const Wake& w) {
        if (fault == "once") {
            removeWake(mem, w.id);
        } else if (fault == "burst" || fault == "drift") {
            for (Wake& m : mem.wakes)
                if (m.id == w.id) m.due = (fault == "burst" ? w.due : wall()) + w.every;
        } else {
            wakeDelivered(mem, w.id, wall());
        }
        for (const Wake& m : mem.wakes)
            if (m.id == w.id && tick(m.due) <= now) stale = true;
    };

    std::vector<std::string> trace{record()};
    int posts = 0, delivered = 0, passed = 0, crashes = 0, cancels = 0, replacedCount = 0;
    for (long step = 0; step < steps && inFile; ++step) {
        if (!up) {
            // The clock goes on while the server is down; then the next server reads its files.
            if (now < kHorizon && rng.below(3) == 0) {
                ++now;
            } else {
                up = true;
                mem = *inFile;
            }
            trace.push_back(record());
            continue;
        }
        if (unsaved) {
            // After a pass: the notes written (Drivers::serveWakes), or a crash first.
            unsaved = false;
            if (rng.below(2) == 0) {
                up = false;
                ++crashes;
                mem = {};
                turn = false;
            } else {
                save();
            }
            trace.push_back(record());
            continue;
        }
        const unsigned r = rng.below(40);
        if (r < 6) {
            if (posts < 3) {
                // nexus_bus_send with in, every and key (Drivers::postWake): the code's schedule and post.
                const int t = posts + 1;
                const std::string k = rng.below(2) == 0 ? "j" : "k";
                const std::uint64_t lead = 1 + rng.below(2), period = 2 + rng.below(2);
                const auto time = wakeSchedule("", durationText(lead * kTick), durationText(period * kTick), k, wall(),
                                               &why);
                std::string was;
                // stack: each post as if from a session of its own, so its key matches none pending.
                const std::string id = time ? postWake(mem, "ada", "ada", "Timer", "Body", time->due, wall(), false,
                                                       &why, k, &was, fault == "stack" ? t : 0, time->every)
                                            : std::string();
                if (!id.empty()) {
                    ++posts;
                    model[id] = t;
                    keyOf[t] = k;
                    for (const Wake& w : mem.wakes)
                        if (w.id == id) {
                            startOf[t] = tick(w.start);
                            periodOf[t] = static_cast<int>(w.every / kTick);
                        }
                    if (!was.empty()) {
                        replaced.insert(model.at(was));
                        ++replacedCount;
                    }
                    save();
                }
            }
        } else if (r < 7) {
            // Cancels in the walk's second half, so that its timers run a while first.
            if (!mem.wakes.empty() && step > steps / 2) {
                const Wake w = mem.wakes[rng.below(static_cast<unsigned>(mem.wakes.size()))];
                if (cancelWake(mem, "ada", w.id, &why)) {
                    cancelled.insert(model.at(w.id));
                    ++cancels;
                    if (fault != "cancel_memory") save();
                }
            }
        } else if (r < 13) {
            turn = !turn;
        } else if (r < 18) {
            if (now < kHorizon) ++now;
        } else if (r < 36) {
            // A pass over a due timer (Hub::deliverNote): its delivery's own receipt id.
            const std::vector<Wake> due = dueWakes(mem, wall());
            if (!due.empty()) {
                const Wake w = due[rng.below(static_cast<unsigned>(due.size()))];
                const int t = model.at(w.id);
                const std::pair slot{t, tick(w.due)};
                const std::string rid = fault == "id_receipt" ? w.id : deliveryId(w);
                const bool busy = fault == "mid_turn" ? false : turn;
                const bool done = fault == "fires_twice" ? false : receipts.contains(rid);
                switch (wakeStep(busy, done)) {
                case WakeStep::Wait:
                    break;
                case WakeStep::Done:
                    skipped = skipped || !fired.contains(slot);
                    advance(w);
                    ++passed;
                    unsaved = true;
                    break;
                case WakeStep::Deliver:
                    receipts.insert(rid);
                    again = again || fired.contains(slot);
                    fired.insert(slot);
                    mid = mid || turn;
                    burst = burst || (lastAt.contains(t) && lastAt[t] == now);
                    lastAt[t] = now;
                    late = late || cancelled.contains(t);
                    turn = true;
                    advance(w);
                    ++delivered;
                    unsaved = true;
                    break;
                }
            }
        } else if (r < 38) {
            up = false;
            ++crashes;
            mem = {};
            turn = false;
        }
        trace.push_back(record());
    }
    // A fault that puts a due off its cadence leaves a file this build will not read: the trace ends there, its last
    // step already one the spec cannot take (the step that moved the due; the file in its record is the notes as held).
    if (!inFile) std::printf("notes_walk: the notes file is not one this build reads; the trace ends there\n");

    std::ofstream out(outPath);
    out << "------------------------- MODULE RepeatWakesTraceData -------------------------\n"
        << "\\* Written by tests/server/notes_walk " << seed << " " << steps << " RepeatWakesTraceData.tla"
        << (fault.empty() ? "" : " --faulty-" + fault) << "\n"
        << "EXTENDS Integers\n"   // lastAt's -1
        << "Trace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) out << "    " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    out << ">>\n=============================================================================\n";
    std::printf("notes_walk (timers): %zu steps, %d posted, %d replaced, %d cancelled, %d delivered, %d passed as "
                "delivered, %d crashes, clock at %d\n", trace.size(), posts, replacedCount, cancels, delivered, passed,
                crashes, now);
    return out ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    std::string fault;
    std::vector<const char*> args;
    for (int i = 1; i < argc; ++i) {
        if (std::strncmp(argv[i], "--faulty-", 9) == 0) fault = argv[i] + 9;
        else args.push_back(argv[i]);
    }
    if (args.size() == 3 && std::filesystem::path(args[2]).stem() == "RepeatWakesTraceData") {
        static const std::set<std::string> faults{"", "mid_turn", "fires_twice", "burst", "drift", "once", "id_receipt",
                                                  "stack", "cancel_memory"};
        const long steps = std::strtol(args[1], nullptr, 10);
        if (!faults.contains(fault) || steps < 1) {
            std::fprintf(stderr, "usage: notes_walk <seed> <steps> RepeatWakesTraceData.tla [--faulty-mid_turn | "
                                 "--faulty-fires_twice | --faulty-burst | --faulty-drift | --faulty-once | "
                                 "--faulty-id_receipt | --faulty-stack | --faulty-cancel_memory]\n");
            return 2;
        }
        return repeatWalk(std::strtoull(args[0], nullptr, 10), steps, args[2], fault);
    }
    if (args.size() != 3 || (!fault.empty() && fault != "mid_turn" && fault != "fires_twice" && fault != "lost" &&
                             fault != "double_take")) {
        std::fprintf(stderr, "usage: notes_walk <seed> <steps> <out.tla> [--faulty-mid_turn | --faulty-fires_twice | "
                             "--faulty-lost | --faulty-double_take]\n");
        return 2;
    }
    Rng rng{std::strtoull(args[0], nullptr, 10) * 2654435761u + 7};
    const long steps = std::strtol(args[1], nullptr, 10);
    if (steps < 1) return 2;

    std::uint64_t now = 1'796'200'000'000;
    std::string why;
    Notes mem;
    // The shared note, on the board from the start (posted and written before the walk).
    postNote(mem, "ada", "", "Who takes the build?", {}, now, false, &why);
    std::string file = encodeNotes(mem);
    std::set<std::string> receipts;
    std::map<std::string, int> model;                  // wake id to model number
    std::map<int, std::string> recipient;              // model number to its recipient
    std::map<int, int> fired;
    std::set<int> cancelled;
    std::map<std::string, bool> turn{{"ada", false}, {"bo", false}};
    std::set<std::string> checked;
    bool up = true, mid = false, unsaved = false;
    int wins = 0;

    const auto wakeSet = [&](const Notes& n) {
        std::set<int> s;
        for (const Wake& w : n.wakes) s.insert(model.at(w.id));
        return s;
    };
    const auto record = [&] {
        const Notes inFile = *decodeNotes(file);
        const Notes& seen = up ? mem : inFile;
        std::set<int> rs;
        for (const auto& [id, k] : model)
            for (const std::string& receipt : receipts)
                if (receiptNames(receipt, id)) rs.insert(k);
        std::ostringstream r;
        r << "[up |-> " << flag(up) << ", turn |-> [a |-> " << flag(turn["ada"]) << ", b |-> " << flag(turn["bo"])
          << "], to |-> <<";
        for (int k = 1; k <= 3; ++k) r << (k > 1 ? ", " : "") << "\"" << (recipient.contains(k) ? modelAI(recipient[k]) : "none") << "\"";
        r << ">>, pending |-> " << set(up ? wakeSet(mem) : std::set<int>{}) << ", file |-> " << set(wakeSet(inFile))
          << ", receipts |-> " << set(rs) << ", cancelled |-> " << set(cancelled) << ", fired |-> <<";
        for (int k = 1; k <= 3; ++k) r << (k > 1 ? ", " : "") << fired[k];
        const std::string& taker = seen.board.at(0).takenBy;
        r << ">>, mid |-> " << flag(mid) << ", taken |-> \"" << (taker.empty() ? "none" : modelAI(taker))
          << "\", checked |-> " << names(checked) << ", wins |-> " << wins << "]";
        return r.str();
    };
    const auto save = [&] { file = encodeNotes(mem); };

    std::vector<std::string> trace{record()};
    int delivered = 0, dropped = 0, crashes = 0, takes = 0, refusedTakes = 0;
    for (long step = 0; step < steps; ++step) {
        ++now;
        if (!up) {
            // Restart: the next server reads its files (server/note_store.h open).
            up = true;
            mem = *decodeNotes(file);
            trace.push_back(record());
            continue;
        }
        if (unsaved) {
            // After a delivery: the notes written (Drivers::serveWakes), or a crash first.
            unsaved = false;
            if (rng.below(2) == 0) {
                up = false;
                ++crashes;
                mem = {};
                for (auto& [ai, open] : turn) open = false;
                checked.clear();
            } else {
                save();
            }
            trace.push_back(record());
            continue;
        }
        const unsigned r = rng.below(20);
        const std::string ai = kAIs[rng.below(2)];
        if (r < 3) {
            if (model.size() < 3) {
                const std::string to = kAIs[rng.below(2)];
                const std::string id = postWake(mem, ai, to, "Subject", "Body", now + 1, now, true, &why);
                if (!id.empty()) {
                    const int k = static_cast<int>(model.size()) + 1;
                    model[id] = k;
                    recipient[k] = to;
                    if (fault != "lost") save();
                }
            }
        } else if (r < 4) {
            if (!mem.wakes.empty()) {
                const Wake w = mem.wakes[rng.below(static_cast<unsigned>(mem.wakes.size()))];
                if (cancelWake(mem, rng.below(2) == 0 ? w.author : w.to, w.id, &why)) {
                    cancelled.insert(model.at(w.id));
                    save();
                }
            }
        } else if (r < 8) {
            turn[ai] = !turn[ai];
        } else if (r < 13) {
            // A pass over the first due wake (Hub::deliverNote).
            const std::vector<Wake> due = dueWakes(mem, now);
            const auto receipted = [&](const std::string& id) {
                if (fault == "fires_twice") return false;
                for (const std::string& receipt : receipts)
                    if (receiptNames(receipt, id)) return true;
                return false;
            };
            // Or, half the time, over every due wake to its recipient not yet given: two or more, overdue, go as one
            // turn with one receipt naming each (Drivers::serveWakes, sync::batchId; Notes.tla DeliverOverdue).
            std::vector<Wake> batch;
            if (!due.empty() && rng.below(2) == 0)
                for (const Wake& w : due)
                    if (w.to == due[0].to && !receipted(w.id)) batch.push_back(w);
            if (batch.size() >= 2) {
                const std::string to = batch[0].to;
                if (fault == "mid_turn" || !turn[to]) {
                    for (const Wake& w : batch) {
                        removeWake(mem, w.id);
                        ++fired[model.at(w.id)];
                    }
                    receipts.insert(batchId(batch));
                    mid = mid || turn[to];
                    turn[to] = true;
                    delivered += static_cast<int>(batch.size());
                    unsaved = true;
                }
            } else if (!due.empty()) {
                const Wake& w = due[0];
                const bool busy = fault == "mid_turn" ? false : turn[w.to];
                const bool done = receipted(w.id);
                switch (wakeStep(busy, done)) {
                case WakeStep::Wait:
                    break;
                case WakeStep::Done:
                    removeWake(mem, w.id);
                    ++dropped;
                    unsaved = true;
                    break;
                case WakeStep::Deliver:
                    removeWake(mem, w.id);
                    receipts.insert(w.id);
                    ++fired[model.at(w.id)];
                    mid = mid || turn[w.to];
                    turn[w.to] = true;
                    ++delivered;
                    unsaved = true;
                    break;
                }
            }
        } else if (r < 17) {
            // board take (Drivers::notesQuery): one step; with the fault, a check now and a mark later.
            if (fault != "double_take") {
                if (takeNote(mem, ai, "nb-1", now, &why)) {
                    ++wins;
                    ++takes;
                    save();
                } else {
                    ++refusedTakes;
                }
            } else if (checked.contains(ai)) {
                checked.erase(ai);
                for (BoardNote& n : mem.board) {
                    n.takenBy = ai;
                    n.takenAt = now;
                }
                ++wins;
                save();
            } else if (noteFor(mem, ai, "nb-1", &why) != nullptr) {
                checked.insert(ai);
            }
        } else if (r < 18) {
            up = false;
            ++crashes;
            mem = {};
            for (auto& [name, open] : turn) open = false;
            checked.clear();
        }
        trace.push_back(record());
    }

    std::ofstream out(args[2]);
    out << "---------------------------- MODULE NotesTraceData ----------------------------\n"
        << "\\* Written by tests/server/notes_walk " << args[0] << " " << args[1]
        << (fault.empty() ? "" : " --faulty-" + fault) << "\n"
        << "Trace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) out << "    " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    out << ">>\n=============================================================================\n";
    std::printf("notes_walk: %zu steps, %zu wakes, %d delivered, %d dropped as delivered, %d crashes, %d takes won, %d "
                "refused\n", trace.size(), model.size(), delivered, dropped, crashes, takes, refusedTakes);
    return out ? 0 : 1;
}
