// Trace walk: drives the real driver supervisor (src/server/supervisor.h) with a seeded random walk and writes the trace
// as SteerPlaceTraceData.tla, for TLC to check against models/SteerPlace.tla (models/SteerPlaceTrace.tla): where a
// message taken into a running turn stands among the AI's text (Glenn, 2026-11-30: "Ignore the CLA should have been
// below all that."). No processes, no clock, no sockets: the walk plays the person and the driver, keeps the time
// itself, and writes the session's transcript from the supervisor's effects, as Drivers::changes does.
//
//   steer_place_walk <seed> <steps> <out.tla> [--faulty-late]
//
// The steps it records, each with the session after it (a turn open, the pieces of text streamed, the pieces of the
// block still growing, and the stored transcript, entry by entry):
//   send   the person sends a prompt with no turn open: the driver says hello the first time, and the turn opens
//   text   the driver streams the next piece of the AI's text ("a1|", "a2|", ...)
//   end    the driver ends the text block (text-end)
//   steer  the person sends a message while the turn runs: written into it (Supervisor::steer)
//   take   the person queues a prompt and presses Enter on an empty prompt: the queue into the turn (takeQueue)
//   done   the driver reports what was written into the turn taken in, settles and writes the turn's done
//
// The fault, for the test that shows the check can fail:
//   --faulty-late  the transcript the old code made: a message taken in goes into it at once, and the AI's block that
//                  was growing then goes in only at its end, below the message (the bubble above the text)

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "driver/protocol.h"
#include "fake_mosh.h"
#include "server/supervisor.h"

namespace {

using namespace nexus;
using namespace nexus::server;
using namespace nexus::driver;

constexpr std::size_t kPieces = 200;
constexpr std::size_t kSteers = 60;
constexpr std::size_t kTurns = 40;

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "steer_place_walk: %s\n", why.c_str());
    std::exit(1);
}

Config config() {
    Config c;
    c.name = "ada";
    c.command = {"drv"};
    c.cwd = "/w";
    c.configured = "the walk";
    c.limited = false;
    c.maxEntryBytes = 32 * 1024;        // the hub's text limit: the walk's blocks never reach it
    return c;
}

// The pieces of text "a1|a2|" names, as the model's sequence <<1, 2>>.
std::string piecesOf(const std::string& text) {
    std::string out = "<<";
    std::size_t at = 0;
    bool first = true;
    while (at < text.size()) {
        const std::size_t bar = text.find('|', at);
        if (text[at] != 'a' || bar == std::string::npos) fail("text that is not the walk's: " + text);
        out += (first ? "" : ", ") + text.substr(at + 1, bar - at - 1);
        first = false;
        at = bar + 1;
    }
    return out + ">>";
}

class Walk {
public:
    Walk(std::uint64_t seed, bool late) : rng_{seed}, late_(late) {
        Output first;
        sup_.emplace(config(), sync::DriverState{}, now_, &first);
    }

    void run(std::size_t steps) {
        for (std::size_t i = 0; i < steps; ++i) {
            const auto ops = enabled();
            if (ops.empty()) break;
            step(ops[rng_.below(ops.size())]);
        }
    }

    // The walk did what its check is about: a message taken in while a block was growing, more text after it, and
    // the turn closed with both in the transcript.
    bool fired() const { return split_; }

    void write(const std::string& path, std::uint64_t seed) const {
        std::ofstream out(path);
        out << "---- MODULE SteerPlaceTraceData ----\n"
            << "\\* Written by tests/server/steer_place_walk.cpp, seed " << seed << (late_ ? ", --faulty-late" : "")
            << ".\nEXTENDS Naturals, Sequences\nTracePieces == " << kPieces << "\nTraceSteers == " << kSteers
            << "\nTraceTurns == " << kTurns << "\nTrace == <<\n";
        for (std::size_t i = 0; i < trace_.size(); ++i) out << trace_[i] << (i + 1 < trace_.size() ? ",\n" : "\n");
        out << ">>\n====\n";
        if (!out) fail("cannot write " + path);
    }

private:
    std::vector<const char*> enabled() const {
        std::vector<const char*> ops;
        const bool working = sup_->phase() == Phase::Working;
        if (!working && sup_->state().openTurn == 0 && turns_ < kTurns) ops.push_back("send");
        if (working) {
            if (pieces_ < kPieces) ops.insert(ops.end(), {"text", "text", "text", "text"});
            ops.insert(ops.end(), {"end", "done"});
            if (steers_ < kSteers && sup_->written().size() < kMaxQueued) ops.insert(ops.end(), {"steer", "steer", "take"});
        }
        return ops;
    }

    // An output's effects into the transcript, as Drivers::changes makes entries of them. With --faulty-late, a block
    // that closes (closes: text-end or the turn's done) takes what was held back at the front.
    void take(const Output& o, bool closes = false) {
        for (const Effect& e : o.effects) {
            if (e.what == Effect::What::Reply) {
                if (late_ && !held_.empty()) {
                    held_ += e.text;
                    log_.push_back(entryAI(held_, e.continues));
                    held_.clear();
                } else {
                    log_.push_back(entryAI(e.text, e.continues));
                }
            } else if (e.what == Effect::What::Prompt) {
                log_.push_back("[k |-> \"person\", ps |-> <<>>, seen |-> " + std::to_string(pieces_) + ", on |-> FALSE]");
            } else if (!e.deliveryStatus) { // this model tracks the placement of dialogue
                fail("an effect the walk does not expect: " + e.text);
            }
        }
        if (closes && !held_.empty()) {
            log_.push_back(entryAI(held_, false));
            held_.clear();
        }
    }

    // An AI entry, with whether it goes on the AI entry before it (Effect::continues).
    static std::string entryAI(const std::string& text, bool on) {
        return "[k |-> \"ai\", ps |-> " + piecesOf(text) + ", seen |-> 0, on |-> " + (on ? "TRUE" : "FALSE") + "]";
    }

    // The old code's order, for --faulty-late: a Reply that a message's entry closed is held back, and goes in with
    // the rest of its block at the block's end.
    void takeLate(Output o) {
        if (late_ && o.effects.size() == 2 && o.effects[0].what == Effect::What::Reply &&
            o.effects[1].what == Effect::What::Prompt) {
            held_ += o.effects[0].text;
            o.effects.erase(o.effects.begin());
        }
        take(o);
    }

    void step(const std::string& op) {
        ++now_;
        Supervisor& s = *sup_;
        const std::uint64_t turn = s.state().openTurn;
        if (op == "send") {
            ++turns_;
            take(s.prompt("p" + std::to_string(turns_), now_));
            if (s.phase() == Phase::Starting) take(s.message(Hello{1, "h", {"steer", "settled"}}, now_));
            if (s.phase() != Phase::Working) fail("a prompt with no turn open did not open one");
        } else if (op == "text") {
            ++pieces_;
            take(s.message(Text{turn, "a" + std::to_string(pieces_) + "|"}, now_));
        } else if (op == "end") {
            take(s.message(TextEnd{turn}, now_), true);
        } else if (op == "steer" || op == "take") {
            ++steers_;
            const bool growing = s.gathering();
            Output o;
            if (op == "steer") {
                o = s.steer("s" + std::to_string(steers_), now_);
            } else {
                s.queued("q" + std::to_string(steers_), now_);
                std::string join = "\n\n";
                o = s.takeQueue(join, now_);
            }
            if (s.written().empty()) fail("a message was not written into the running turn");
            growingAtSteer_ = growingAtSteer_ || growing;
            takeLate(std::move(o));
        } else if (op == "done") {
            std::vector<std::uint64_t> into;
            for (const auto& w : s.written()) into.push_back(w.id);
            if (!into.empty()) {
                take(s.message(Queue{turn, into, {}}, now_));
                take(s.message(Queue{turn, {}, {}}, now_));
            }
            take(s.message(Settled{turn, false}, now_));
            take(s.message(Done{turn, Outcome::Ok, std::nullopt, std::nullopt}, now_), true);
            if (s.state().openTurn != 0 || s.phase() != Phase::Idle) fail("the turn's done left a turn open");
            split_ = split_ || (growingAtSteer_ && pieces_ > 0);
            growingAtSteer_ = false;
        }
        record(op);
    }

    void record(const std::string& op) {
        const Supervisor& s = *sup_;
        std::ostringstream r;
        r << "[op |-> \"" << op << "\", turn |-> " << (s.state().openTurn != 0 ? "TRUE" : "FALSE") << ", pieces |-> "
          << pieces_ << ", open |-> " << piecesOf(late_ ? held_ + s.gathered() : s.gathered()) << ", log |-> <<";
        for (std::size_t i = 0; i < log_.size(); ++i) r << (i ? ", " : "") << log_[i];
        r << ">>, cont |-> " << (s.continuing() ? "TRUE" : "FALSE") << "]";
        trace_.push_back(r.str());
    }

    test::Rng rng_;
    bool late_;
    Millis now_ = 1000;
    std::optional<Supervisor> sup_;
    std::size_t pieces_ = 0;
    std::size_t steers_ = 0;
    std::size_t turns_ = 0;
    bool growingAtSteer_ = false;
    bool split_ = false;
    std::string held_;
    std::vector<std::string> log_;
    std::vector<std::string> trace_;
};

} // namespace

int main(int argc, char** argv) {
    const bool late = argc == 5 && std::strcmp(argv[4], "--faulty-late") == 0;
    if (argc < 4 || argc > 5 || (argc == 5 && !late)) {
        std::fprintf(stderr, "usage: steer_place_walk <seed> <steps> <out.tla> [--faulty-late]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    // A walk that never took a message in while a block grew would pass for the wrong reason: try the seed's next
    // attempts until one does.
    for (std::uint64_t attempt = 0; attempt < 1000; ++attempt) {
        Walk walk(seed * 1000 + attempt, late);
        walk.run(steps);
        if (walk.fired()) {
            walk.write(argv[3], seed);
            return 0;
        }
    }
    std::fprintf(stderr, "steer_place_walk: no walk from seed %llu took a message in while a block grew in 1000 "
                 "attempts\n", static_cast<unsigned long long>(seed));
    return 1;
}
