// Trace walk: drives the real driver supervisor (src/server/supervisor.h) with a seeded random walk and writes the trace
// as PeerTalkTraceData.tla, for TLC to check against models/PeerTalk.tla (models/PeerTalkTrace.tla): which entries are
// peer talk (docs/peer-talk.md). No processes, no clock, no sockets: the walk plays the person, the other AIs, the goal
// and the driver, keeps the time itself, and writes the session's transcript from the supervisor's effects, as
// Drivers::changes and Hub::receiveBus make entries of them (a bus message's entry carries its Prompt effect's mark).
//
//   peer_talk_walk <seed> <steps> <out.tla> [--faulty-keeps]
//
// The steps it records, each with the session after it (a turn open, the open turn's mark, the transcript's kinds and
// marks):
//   person  the person sends a prompt: it waits, or opens a turn with none open
//   peer    another AI's message over the bus (Supervisor::bus) that waits, or opens a turn with none open
//   goal    a goal's reminder (the server's prompt, not peer talk)
//   text    the driver streams a block of the AI's text and ends it
//   tool    the driver reports a tool line
//   steer   the person writes into the running turn (Supervisor::steer)
//   psteer  another AI's message over the bus that Supervisor::bus writes into the running turn (nothing waits)
//   done    the driver reports what was written into the turn taken in, settles and writes its done: the next opens
//
// The fault, for the test that shows the check can fail:
//   --faulty-keeps  the walk records the person's steer as if it left the turn's mark on: every entry after it in the
//                   turn is written marked (the bug JoinedIsPerson catches)

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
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

constexpr std::size_t kEntries = 400;

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "peer_talk_walk: %s\n", why.c_str());
    std::exit(1);
}

Config config() {
    Config c;
    c.name = "ada";
    c.command = {"drv"};
    c.cwd = "/w";
    c.configured = "the walk";
    c.limited = false;
    c.maxEntryBytes = 32 * 1024;
    return c;
}

class Walk {
public:
    Walk(std::uint64_t seed, bool keeps) : rng_{seed}, keeps_(keeps) {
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

    // The walk did what its check is about: a peer turn's text, the person writing into it, and text after that.
    bool fired() const { return joinedAfter_; }

    void write(const std::string& path, std::uint64_t seed) const {
        std::ofstream out(path);
        out << "---- MODULE PeerTalkTraceData ----\n"
            << "\\* Written by tests/server/peer_talk_walk.cpp, seed " << seed << (keeps_ ? ", --faulty-keeps" : "")
            << ".\nEXTENDS Naturals, Sequences\nTraceEntries == " << kEntries << "\nTrace == <<\n";
        for (std::size_t i = 0; i < trace_.size(); ++i) out << trace_[i] << (i + 1 < trace_.size() ? ",\n" : "\n");
        out << ">>\n====\n";
        if (!out) fail("cannot write " + path);
    }

private:
    std::vector<const char*> enabled() const {
        std::vector<const char*> ops;
        if (log_.size() + 2 >= kEntries) return ops;
        ops.insert(ops.end(), {"person", "peer", "peer", "goal"});
        if (sup_->phase() == Phase::Working && sup_->state().openTurn != 0) {
            ops.insert(ops.end(), {"text", "text", "tool", "done", "done"});
            if (!sup_->settledTurn() && sup_->untaken() < kMaxQueued) ops.insert(ops.end(), {"steer", "psteer"});
        }
        return ops;
    }

    // An output's effects into the transcript: each Prompt the walk caused under its own kind, the AI's text and tool
    // lines as the code marks them.
    void take(const Output& o) {
        for (const Effect& e : o.effects) {
            std::string kind;
            if (e.what == Effect::What::Prompt) {
                const auto k = kinds_.find(e.text);
                if (k == kinds_.end()) fail("a prompt the walk did not send: " + e.text);
                kind = k->second;
            } else if (e.what == Effect::What::Reply) {
                kind = "ai";
            } else if (e.what == Effect::What::Tool) {
                kind = "tool";
            } else {
                fail("an effect the walk does not expect: " + e.text);
            }
            bool peer = e.peer;
            if (keeps_ && keptOn_ && kind != "person") peer = true;
            log_.push_back("[k |-> \"" + kind + "\", peer |-> " + (peer ? "TRUE" : "FALSE") + "]");
            if (kind == "ai" && joined_ && peerOpened_) joinedAfter_ = true;
        }
    }

    // A turn that opened in this step: whose it is, as far as the walk's bookkeeping goes.
    void opened(std::uint64_t before) {
        const std::uint64_t now = sup_->state().openTurn;
        if (now != 0 && now != before) {
            const auto k = kinds_.find(sup_->openPrompt());
            peerOpened_ = k != kinds_.end() && k->second == "bus";
            joined_ = false;
            keptOn_ = false;
        }
    }

    void start() {
        if (sup_->phase() == Phase::Starting) take(sup_->message(Hello{1, "h", {"steer", "settled"}}, now_));
    }

    void step(std::string op) {
        ++now_;
        Supervisor& s = *sup_;
        const std::uint64_t turn = s.state().openTurn;
        const std::string text = op + std::to_string(++sent_);
        if (op == "peer" || op == "psteer") {
            // The server's one way in for another AI's message: into the running turn, or waiting (BusMail InOrder).
            kinds_[text] = "bus";
            const std::size_t written = s.written().size();
            take(s.bus(text, now_));
            op = s.written().size() == written + 1 ? "psteer" : "peer";
            start();
        } else if (op == "person" || op == "goal") {
            kinds_[text] = op;
            take(s.prompt(text, now_, op == "person"));
            start();
        } else if (op == "text") {
            take(s.message(Text{turn, "a" + std::to_string(sent_) + "|"}, now_));
            take(s.message(TextEnd{turn}, now_));
        } else if (op == "tool") {
            take(s.message(Tool{turn, "Bash", "t" + std::to_string(sent_)}, now_));
        } else if (op == "steer") {
            kinds_[text] = "person";
            const std::size_t written = s.written().size();
            take(s.steer(text, now_));
            if (s.written().size() != written + 1) fail("a message was not written into the running turn");
            joined_ = true;
            keptOn_ = peerOpened_;
        } else if (op == "done") {
            std::vector<std::uint64_t> into;
            for (const auto& w : s.written()) into.push_back(w.id);
            if (!into.empty()) {
                take(s.message(Queue{turn, into, {}}, now_));
                take(s.message(Queue{turn, {}, {}}, now_));
            }
            take(s.message(Settled{turn, false}, now_));
            take(s.message(Done{turn, Outcome::Ok, std::nullopt, std::nullopt}, now_));
            if (!s.state().waiting.empty() && s.state().openTurn == 0) fail("a prompt waits with no turn open");
        }
        opened(turn);
        record(op);
    }

    void record(const std::string& op) {
        const Supervisor& s = *sup_;
        std::ostringstream r;
        r << "[op |-> \"" << op << "\", open |-> " << (s.state().openTurn != 0 ? "TRUE" : "FALSE")
          << ", marked |-> " << (s.peerTurn() ? "TRUE" : "FALSE") << ", log |-> <<";
        for (std::size_t i = 0; i < log_.size(); ++i) r << (i ? ", " : "") << log_[i];
        r << ">>]";
        trace_.push_back(r.str());
    }

    test::Rng rng_;
    bool keeps_;
    Millis now_ = 1000;
    std::optional<Supervisor> sup_;
    std::size_t sent_ = 0;
    std::map<std::string, std::string> kinds_;
    bool peerOpened_ = false;
    bool joined_ = false;
    bool keptOn_ = false;
    bool joinedAfter_ = false;
    std::vector<std::string> log_;
    std::vector<std::string> trace_;
};

} // namespace

int main(int argc, char** argv) {
    const bool keeps = argc == 5 && std::strcmp(argv[4], "--faulty-keeps") == 0;
    if (argc < 4 || argc > 5 || (argc == 5 && !keeps)) {
        std::fprintf(stderr, "usage: peer_talk_walk <seed> <steps> <out.tla> [--faulty-keeps]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    // A walk that never had the person write into a peer turn would pass for the wrong reason: try the seed's next
    // attempts until one does.
    for (std::uint64_t attempt = 0; attempt < 1000; ++attempt) {
        Walk walk(seed * 1000 + attempt, keeps);
        walk.run(steps);
        if (walk.fired()) {
            walk.write(argv[3], seed);
            return 0;
        }
    }
    std::fprintf(stderr, "peer_talk_walk: no walk from seed %llu had the person write into a peer turn in 1000 "
                 "attempts\n", static_cast<unsigned long long>(seed));
    return 1;
}
