// Trace walk: drives the real driver supervisor (src/server/supervisor.h) and the shipped server policy's take_queue
// (policy/rules/server.star, as the hub asks it: src/sync/hub.cpp Hub::takeQueueAction) with a seeded random walk, and
// writes the trace as TakeQueueTraceData.tla, for TLC to check against models/TakeQueue.tla (models/TakeQueueTrace.tla).
// No processes, no clock, no sockets: the walk plays the person and the driver, and keeps the time itself.
//
//   take_queue_walk <seed> <steps> <out.tla> [--faulty-stop | --faulty-stop-agents]
//
// The steps it records, each with the supervisor's state after it (its phase, the open turn's prompts, the prompts
// waiting, queued and written into the turn, by id, whether the next take is joined, the driver's exits and child
// agents, and whether it steers):
//   send     the person sends the next prompt ("p1", "p2", ...)
//   queue    the person queues the next prompt for later
//   stop     the person presses Command-Escape with a turn working
//   take     the person presses Enter on an empty prompt: the policy decides, the supervisor takes the queue
//   agent+   the driver reports one child agent more (child-agents)
//   agent-   the driver reports one fewer
//   done     the driver writes the open turn's done (stopped when a stop is out); a driver that steers first reports
//            what was written into the turn as taken in, or leaves it in its queue (all or none), and settles
//   exit     the driver exits (a turn open is cut, with what was written into it)
//   hello    a driver started for a waiting prompt says hello, naming steer and settled or neither
//
// The faults, for the tests that show the check can fail:
//   --faulty-stop         the empty Enter is a plain stop, as a server that read it as Command-Escape would leave it:
//                         the queue then goes one prompt per turn, and the trace is not a behaviour of the spec
//   --faulty-stop-agents  the empty Enter also stops the turn it leaves running, as the code of PRs #227 and #228 did
//                         whatever ran (it ended Rowan's child agents, 2026-11-30)

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "driver/protocol.h"
#include "fake_mosh.h"
#include "policy/host.h"
#include "server/supervisor.h"

namespace {

using namespace nexus;
using namespace nexus::server;
using namespace nexus::driver;

constexpr std::size_t kPrompts = 60;
constexpr std::size_t kMaxExits = 6;
constexpr std::uint32_t kMaxAgents = 2;

enum class Fault { None, Stop, StopAgents };

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "take_queue_walk: %s\n", why.c_str());
    std::exit(1);
}

Config config() {
    Config c;
    c.name = "ada";
    c.command = {"drv"};
    c.cwd = "/w";
    c.configured = "the walk";
    c.limited = false;
    c.maxFailedStarts = 1000;           // the walk's exits never hold starting back: the model has no hold
    c.maxEntryBytes = 32 * 1024;        // the hub's text limit: the walk's queues always fit one prompt
    return c;
}

// A prompt's text, or several joined by `join`, as the ids the model names them by.
std::string ids(const std::string& text, const std::string& join) {
    std::string out = "<<";
    std::size_t at = 0;
    bool first = true;
    while (true) {
        const std::size_t end = join.empty() ? std::string::npos : text.find(join, at);
        const std::string part = text.substr(at, end == std::string::npos ? std::string::npos : end - at);
        if (part.size() < 2 || part[0] != 'p') fail("a prompt that is not the walk's: " + part);
        out += (first ? "" : ", ") + part.substr(1);
        first = false;
        if (end == std::string::npos) break;
        at = end + join.size();
    }
    return out + ">>";
}

class Walk {
public:
    Walk(std::uint64_t seed, Fault fault) : rng_{seed}, fault_(fault), host_("server") {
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

    // The walk did what its check is about: the empty Enter took the queue into a steering driver's turn, and left a
    // turn running with child agents (the faulty walks: the fault fired).
    bool fired() const { return fault_ == Fault::None ? steered_ && keptAgents_ : fired_; }

    void write(const std::string& path, std::uint64_t seed) const {
        std::ofstream out(path);
        out << "---- MODULE TakeQueueTraceData ----\n"
            << "\\* Written by tests/server/take_queue_walk.cpp, seed " << seed
            << (fault_ == Fault::Stop ? ", --faulty-stop" : fault_ == Fault::StopAgents ? ", --faulty-stop-agents" : "")
            << ".\nEXTENDS Naturals, Sequences\nTracePrompts == " << kPrompts << "\nTraceMaxExits == " << kMaxExits
            << "\nTraceMaxAgents == " << kMaxAgents << "\nTrace == <<\n";
        for (std::size_t i = 0; i < trace_.size(); ++i) out << trace_[i] << (i + 1 < trace_.size() ? ",\n" : "\n");
        out << ">>\n====\n";
        if (!out) fail("cannot write " + path);
    }

private:
    // What the take told the driver is what the state after it says: a steer for each prompt written into the turn
    // (its turn, id and text), the open turn's stop when it left a working turn stopping, and nothing else. The trace
    // records the state, not the lines, so a line the state does not show would otherwise pass unseen.
    void checkTook(const Output& took, std::uint64_t turn, bool working, std::size_t into) const {
        const Supervisor& s = *sup_;
        std::vector<ServerMessage> want;
        for (std::size_t i = into; i < s.written().size(); ++i) {
            const auto& w = s.written()[i];
            want.push_back(Steer{turn, w.id, w.text, false, true});
        }
        if (working && s.phase() == Phase::Stopping) want.push_back(Stop{turn});
        std::vector<ServerMessage> got;
        for (const Command& c : took.commands) {
            if (c.kind != Command::Kind::Write) fail("the take gave the driver a command other than a line");
            std::string_view line = c.line;
            if (!line.empty() && line.back() == '\n') line.remove_suffix(1);
            auto decoded = decodeServerMessage(line);
            if (!decoded.message) fail("the take wrote a line the driver cannot read: " + decoded.error);
            got.push_back(*decoded.message);
        }
        if (got != want) {
            fail("the take wrote " + std::to_string(got.size()) + " line(s) to the driver where its state shows " +
                 std::to_string(want.size()) + " (steers written into the turn, and its stop), or other lines");
        }
        // One steer carries every prompt it joins, so prompts were dequeued exactly when a steer was written.
        if ((took.taken > 0) != (s.written().size() > into)) {
            fail("the take dequeued " + std::to_string(took.taken) + " prompt(s) but wrote " +
                 std::to_string(s.written().size() - into) + " steer(s)");
        }
    }

    std::vector<const char*> enabled() const {
        std::vector<const char*> ops = {"take", "take"};
        const Phase p = sup_->phase();
        if (next_ <= kPrompts) ops.insert(ops.end(), {"send", "queue", "queue", "queue"});
        if (p == Phase::Working) ops.push_back("stop");
        if (p == Phase::Working || p == Phase::Stopping) ops.insert(ops.end(), {"done", "done"});
        if ((p == Phase::Idle || p == Phase::Working || p == Phase::Stopping) && exits_ < kMaxExits) ops.push_back("exit");
        if ((p == Phase::Idle || p == Phase::Working || p == Phase::Stopping) && agents_ < kMaxAgents) ops.push_back("agent+");
        if (agents_ > 0) ops.push_back("agent-");
        if (p == Phase::Starting) ops.push_back("hello");
        return ops;
    }

    void step(const std::string& op) {
        ++now_;
        Supervisor& s = *sup_;
        if (op == "send") {
            s.prompt("p" + std::to_string(next_++), now_);
        } else if (op == "queue") {
            s.queued("p" + std::to_string(next_++), now_);
        } else if (op == "stop") {
            s.stop(now_);
        } else if (op == "take") {
            std::string join, why;
            const bool take = policy::takeQueue(host_, {}, s.state().openTurn != 0, s.queue().size(), join, why);
            if (!why.empty()) fail("the server policy's take_queue failed: " + why);
            if (take) {
                join_ = join;
                const bool working = s.phase() == Phase::Working;
                const std::size_t into = s.written().size();
                if (fault_ == Fault::Stop) {
                    s.stop(now_);
                    fired_ = true;
                } else {
                    const std::uint64_t turn = s.state().openTurn;
                    const Output took = s.takeQueue(join, now_);
                    checkTook(took, turn, working, into);
                    if (fault_ == Fault::StopAgents && s.phase() == Phase::Working) {
                        s.stop(now_);
                        fired_ = true;
                    }
                }
                steered_ = steered_ || s.written().size() > into;
                keptAgents_ = keptAgents_ || (working && agents_ > 0 && s.phase() == Phase::Working);
            }
        } else if (op == "agent+" || op == "agent-") {
            agents_ = op == "agent+" ? agents_ + 1 : agents_ - 1;
            s.message(ChildAgents{agents_}, now_);
        } else if (op == "done") {
            const auto turn = s.state().openTurn;
            const bool stopping = s.phase() == Phase::Stopping;
            if (s.driverSteers()) {
                std::vector<std::uint64_t> into;
                for (const auto& w : s.written()) into.push_back(w.id);
                if (!into.empty()) {
                    s.message(Queue{turn, into, {}}, now_);
                    if (rng_.below(2) == 0) s.message(Queue{turn, {}, {}}, now_);
                }
                s.message(Settled{turn, stopping}, now_);
            }
            s.message(Done{turn, stopping ? Outcome::Stopped : Outcome::Ok, std::nullopt, std::nullopt}, now_);
        } else if (op == "exit") {
            ++exits_;
            agents_ = 0;
            s.exited("exited with status 1", now_);
        } else if (op == "hello") {
            const bool steers = rng_.below(2) == 0;
            s.message(Hello{1, "h", steers ? std::vector<std::string>{"steer", "settled"} : std::vector<std::string>{}},
                now_);
        }
        record(op);
    }

    void record(const std::string& op) {
        const Supervisor& s = *sup_;
        std::string phase;
        switch (s.phase()) {
            case Phase::None:
            case Phase::Starting: phase = "none"; break;
            case Phase::Idle: phase = "idle"; break;
            case Phase::Working: phase = "working"; break;
            case Phase::Stopping: phase = "stopping"; break;
            case Phase::Ending: fail("the driver is being ended, which the walk never asks for");
        }
        const auto list = [&](const std::vector<std::string>& texts) {
            std::string out = "<<";
            for (std::size_t i = 0; i < texts.size(); ++i) out += (i ? ", " : "") + ids(texts[i], join_);
            return out + ">>";
        };
        std::vector<std::string> into;
        for (const auto& w : s.written()) into.push_back(w.text);
        const std::uint32_t agents = s.activeAgents() - (s.state().openTurn != 0 ? 1 : 0);
        if (agents != agents_) fail("the supervisor counts " + std::to_string(agents) + " child agents, the walk " +
                                    std::to_string(agents_));
        std::ostringstream r;
        r << "[op |-> \"" << op << "\", phase |-> \"" << phase << "\", turns |-> "
          << (s.state().openTurn != 0 ? "<<" + ids(s.openPrompt(), join_) + ">>" : std::string("<<>>"))
          << ", waiting |-> " << list(s.state().waiting) << ", queue |-> <<";
        for (std::size_t i = 0; i < s.queue().size(); ++i) r << (i ? ", " : "") << s.queue()[i].substr(1);
        r << ">>, join |-> " << (s.joining() ? "TRUE" : "FALSE") << ", exits |-> " << exits_ << ", agents |-> "
          << agents << ", steers |-> " << (s.driverSteers() ? "TRUE" : "FALSE") << ", into |-> " << list(into) << "]";
        trace_.push_back(r.str());
    }

    test::Rng rng_;
    Fault fault_;
    policy::Host host_;
    Millis now_ = 1000;
    std::optional<Supervisor> sup_;
    std::size_t next_ = 1;
    std::size_t exits_ = 0;
    std::uint32_t agents_ = 0;
    std::string join_ = "\n\n";
    bool fired_ = false;
    bool steered_ = false;
    bool keptAgents_ = false;
    std::vector<std::string> trace_;
};

} // namespace

int main(int argc, char** argv) {
    const bool faultArg = argc == 5 && (std::strcmp(argv[4], "--faulty-stop") == 0 ||
                                        std::strcmp(argv[4], "--faulty-stop-agents") == 0);
    if (argc < 4 || argc > 5 || (argc == 5 && !faultArg)) {
        std::fprintf(stderr, "usage: take_queue_walk <seed> <steps> <out.tla> [--faulty-stop | --faulty-stop-agents]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    const Fault fault = argc < 5 ? Fault::None
        : std::strcmp(argv[4], "--faulty-stop") == 0 ? Fault::Stop : Fault::StopAgents;
    // A walk that never did what its check is about would pass for the wrong reason: try the seed's next attempts until
    // one does.
    for (std::uint64_t attempt = 0; attempt < 1000; ++attempt) {
        Walk walk(seed * 1000 + attempt, fault);
        walk.run(steps);
        if (walk.fired()) {
            walk.write(argv[3], seed);
            return 0;
        }
    }
    fail("no walk from seed " + std::to_string(seed) + " did what its check is about in 1000 attempts");
}
