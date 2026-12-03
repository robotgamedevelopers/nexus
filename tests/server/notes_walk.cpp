// The notes' trace walk (models/NotesTrace.tla): a seeded random walk of wakes and the board's take, each step decided
// by the server's own code (src/sync/notes.h postWake, cancelWake, dueWakes, wakeStep, removeWake, takeNote, noteFor,
// encodeNotes and decodeNotes, as Hub::deliverNote, Drivers::serveWakes, Drivers::notesQuery and server/note_store.h
// call them), written as NotesTraceData.tla for TLC to check against models/Notes.tla.
//
//   notes_walk <seed> <steps> <out.tla> [--faulty-mid_turn | --faulty-fires_twice | --faulty-lost | --faulty-double_take]
//
// Each fault puts back one rule's opposite (models/Notes.tla Bug); each walk with one must be rejected.
//
// Two AIs, model "a" and "b" (ada and bo); up to three wakes, model 1 to 3 in posting order; one shared note on the
// board from the start. The notes file is a string; the store's receipts a set. No time, no OS.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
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

}  // namespace

int main(int argc, char** argv) {
    std::string fault;
    std::vector<const char*> args;
    for (int i = 1; i < argc; ++i) {
        if (std::strncmp(argv[i], "--faulty-", 9) == 0) fault = argv[i] + 9;
        else args.push_back(argv[i]);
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
        for (const auto& [id, k] : model) if (receipts.contains(id)) rs.insert(k);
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
            if (!due.empty()) {
                const Wake& w = due[0];
                const bool busy = fault == "mid_turn" ? false : turn[w.to];
                const bool done = fault == "fires_twice" ? false : receipts.contains(w.id);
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
