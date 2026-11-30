// A driver for the agents soak (tests/link/agents_soak.cpp): it speaks the protocol (src/driver/protocol.h) and acts
// out what each prompt asks for on its own clock, between turns as well as in them, so that sub-agents outlive their
// turn and wake the AI, as the Claude and rpc drivers' harnesses do. It writes what it is doing, the truth the soak
// checks the state cursor against, to `soak-truth.log` in its working directory (--cwd), one line a change.
//
//   nexus-soak-driver --kind claude|rpc [--cwd <dir>] [--plant hide-agents] [any other argument the server adds,
//   skipped]
//
// --plant hide-agents is the soak's reversed witness (agents_soak's `planted`): the sub-agents run, and the truth says
// so, but the driver never reports them (no child-agents, no busy), so the server shows the AI stopped while it works,
// and the soak must say grey while working.
//
// --kind claude names steer and settled in its hello, as the Claude driver does; rpc names neither, as the rpc
// driver's. A prompt is acted on by its first line, `soak <id> <what> [<arguments>]`:
//
//   quick                   a short reply
//   slow <ms>               a reply streamed a word every 100 ms for <ms>, a tool-call boundary at each word (steers
//                           go in there); a stop ends it
//   agents <n> <ms>         <n> sub-agents started, a short reply, and the turn ends with them running; <ms> after
//                           the turn's end they finish and wake the AI (`wake`), or, with a turn open then, their
//                           results go into that turn. `agents <n> <ms> crash`: at that time the driver exits 1
//                           instead, the sub-agents with it, between turns
//   crash <ms>              <ms> into the turn the driver exits 1, mid-turn
//   credits                 the account's usage limit: an error of code usage-limit, then done outcome error
//
// Any other prompt (the server's own, a wake's, a taken queue's) gets a short reply. A stop of the open turn ends it,
// and the sub-agents with it (Claude Code ends its background agents on an interrupt); a stop of the last turn with no
// turn open while sub-agents run ends them. The truth lines:
//
//   <unix ms> <pid> <event> open=<turn or 0> agents=<n> busy=<0|1> wake=<0|1> [<detail>]
//
// events: start, send, done, stop, kill-agents (sub-agents ended by a stop: the detail says which), agents-end, wake,
// exit (the detail says why: eof or crash).

#include <poll.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "driver/protocol.h"
#include "driver/steering.h"

namespace {

using namespace nexus::driver;

bool gHideAgents = false;     // --plant hide-agents
using Clock = std::chrono::steady_clock;

std::int64_t unixMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

void writeOut(std::string_view bytes) {
    while (!bytes.empty()) {
        const ssize_t n = ::write(STDOUT_FILENO, bytes.data(), bytes.size());
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            std::exit(1);
        bytes.remove_prefix(std::size_t(n));
    }
}

void emit(const DriverMessage& message) {
    const Encoded e = encode(message);
    if (!e.error.empty()) {
        std::fprintf(stderr, "nexus-soak-driver: %s\n", e.error.c_str());
        std::exit(2);
    }
    writeOut(e.line);
}

class Driver {
public:
    Driver(bool claude, std::string truth) : claude_(claude), truth_(std::move(truth)) {}

    int run() {
        std::vector<std::string> features = {"limit"};
        if (claude_) {
            features.push_back(std::string(kFeatureSteer));
            features.push_back(std::string(kFeatureSettled));
        }
        steering_.name(features);
        emit(Hello{kProtocolVersion, claude_ ? "soak-claude" : "soak-rpc", features});
        emit(Credential{Billing::Subscription, "max"});
        note("start");
        for (;;) {
            const int wait = untilNext();
            pollfd p{STDIN_FILENO, POLLIN, 0};
            const int ready = ::poll(&p, 1, wait);
            if (ready < 0 && errno != EINTR)
                std::exit(1);
            if (ready > 0 && !readInput())
                break;
            timers();
        }
        note("exit", "eof");
        return 0;
    }

private:
    struct Turn {
        std::uint64_t turn = 0;
        std::string what;
        std::vector<std::string> args;
        Clock::time_point next;         // the next step of the turn
        Clock::time_point end;          // slow: when its text ends; crash: when the driver exits
        bool textOpen = false;
        int words = 0;
    };

    bool claude_;
    std::string truth_;
    Steering steering_;
    ServerReader reader_;
    std::optional<Turn> open_;
    std::uint32_t agents_ = 0;
    std::optional<Clock::time_point> agentsEnd_;
    bool crashAtAgentsEnd_ = false;    // agents ... crash: the driver exits when the sub-agents would finish
    bool busy_ = false;
    bool wakeOwed_ = false;             // a wake written, its send not yet come

    void note(const char* event, const std::string& detail = "") {
        FILE* f = std::fopen(truth_.c_str(), "a");
        if (f == nullptr)
            return;
        std::fprintf(f, "%lld %d %s open=%llu agents=%u busy=%d wake=%d%s%s\n", static_cast<long long>(unixMs()),
            static_cast<int>(::getpid()), event, static_cast<unsigned long long>(open_ ? open_->turn : 0), agents_,
            busy_ ? 1 : 0, wakeOwed_ ? 1 : 0, detail.empty() ? "" : " ", detail.c_str());
        std::fclose(f);
    }

    int untilNext() const {
        std::optional<Clock::time_point> soonest;
        if (open_)
            soonest = open_->next;
        if (agentsEnd_ && (!soonest || *agentsEnd_ < *soonest))
            soonest = agentsEnd_;
        if (!soonest)
            return 1000;
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(*soonest - Clock::now()).count();
        return int(std::max<long long>(0, std::min<long long>(left, 1000)));
    }

    // False once standard input has ended.
    bool readInput() {
        char buffer[65536];
        const ssize_t n = ::read(STDIN_FILENO, buffer, sizeof buffer);
        if (n < 0 && errno == EINTR)
            return true;
        std::vector<Decoded<ServerMessage>> items;
        if (n <= 0)
            reader_.finish(items);
        else
            reader_.feed(std::string_view(buffer, std::size_t(n)), items);
        for (Decoded<ServerMessage>& item : items) {
            if (!item.message) {
                refuse("the server sent a line the driver refused: " + item.error);
            }
            handle(*item.message);
        }
        return n > 0;
    }

    void refuse(const std::string& why) {
        emit(Error{why, "the server must keep the protocol (docs/driver-protocol.md)", std::nullopt,
            ErrorCode::Protocol});
        note("exit", "refused " + why);
        std::exit(3);
    }

    void handle(const ServerMessage& message) {
        if (const Send* send = std::get_if<Send>(&message)) {
            const Steering::Took took = steering_.send(*send);
            if (took.what == Steering::Took::What::Refused)
                refuse(took.why);
            start(*send);
        } else if (const Stop* stop = std::get_if<Stop>(&message)) {
            if (open_ && stop->turn == open_->turn) {
                const Steering::Took took = steering_.stop(*stop);
                if (took.settled)
                    emit(*took.settled);
                if (open_->textOpen)
                    emit(TextEnd{open_->turn});
                const std::uint64_t turn = open_->turn;
                // Claude Code ends its background agents on an interrupt; the rpc driver's host ends with the turn's
                // stop.
                killAgents("open-turn");
                emit(Done{turn, Outcome::Stopped, std::nullopt, std::nullopt});
                steering_.done();
                open_.reset();
                note("done", "stopped");
            } else if (!open_ && stop->turn == steering_.lastTurn() && (agents_ > 0 || busy_ || wakeOwed_)) {
                killAgents("idle");
                note("stop", "idle");
            } else {
                note("stop", "ignored");
            }
        } else if (const Steer* steer = std::get_if<Steer>(&message)) {
            steerLine(steering_.take(*steer), steer->turn);
        } else if (const FollowUp* follow = std::get_if<FollowUp>(&message)) {
            steerLine(steering_.take(*follow), follow->turn);
        }
        // settings, server, secrets, bus results and unknown kinds: nothing
    }

    void steerLine(const Steering::Took& took, std::uint64_t turn) {
        if (took.what == Steering::Took::What::Refused)
            refuse(took.why);
        if (took.report)
            emit(*took.report);
        note("steer",
            "turn " + std::to_string(turn) + (took.what == Steering::Took::What::Taken ? " taken" : " ignored"));
    }

    void killAgents(const char* how) {
        const bool had = agents_ > 0 || busy_ || wakeOwed_;
        agentsEnd_.reset();
        wakeOwed_ = false;
        if (agents_ > 0) {
            agents_ = 0;
            emit(ChildAgents{0});
        }
        if (busy_) {
            busy_ = false;
            emit(Busy{false});
        }
        if (had)
            note("kill-agents", how);
    }

    void start(const Send& send) {
        Turn t;
        t.turn = send.turn;
        const std::string first = send.prompt.substr(0, send.prompt.find('\n'));
        std::istringstream words(first);
        std::string soak;
        std::string id;
        words >> soak >> id >> t.what;
        if (soak != "soak")
            t.what = "quick";
        for (std::string w; words >> w;)
            t.args.push_back(w);
        const auto now = Clock::now();
        t.next = now + std::chrono::milliseconds(50);
        if (t.what == "slow")
            t.end = now + std::chrono::milliseconds(arg(t, 0, 2000));
        else if (t.what == "crash")
            t.end = now + std::chrono::milliseconds(arg(t, 0, 200));
        open_ = t;
        // A send takes what a wake held: the results go into this turn.
        const bool tookWake = wakeOwed_;
        wakeOwed_ = false;
        if (busy_ && agents_ == 0) {
            busy_ = false;
            emit(Busy{false});
        }
        note("send", (send.wake ? "wake " : "") + (tookWake ? std::string("took-wake ") : std::string()) + t.what +
            " " + id);
        // The server's own prompt to go on (server/supervisor.h kInterruptedPrompt): a system prompt, which the
        // transcript never shows, so the soak counts it here, where it reaches the driver.
        if (send.prompt == "The session was interrupted. Please continue")
            note("resume");
    }

    static long arg(const Turn& t, std::size_t i, long fallback) {
        if (i >= t.args.size())
            return fallback;
        const long v = std::atol(t.args[i].c_str());
        return v > 0 ? v : fallback;
    }

    void finish(Outcome outcome) {
        Turn& t = *open_;
        if (t.textOpen) {
            emit(TextEnd{t.turn});
            t.textOpen = false;
        }
        // The turn's model runs end: what is pending goes in, then settled.
        for (Steering::Given g = steering_.runEnd(); !g.items.empty(); g = steering_.runEnd()) {
            if (g.report)
                emit(*g.report);
        }
        if (const std::optional<Settled> settled = steering_.settle())
            emit(*settled);
        emit(Done{t.turn, outcome, std::nullopt, std::nullopt});
        steering_.done();
        open_.reset();
        note("done", outcome == Outcome::Ok ? "ok" : "error");
    }

    void timers() {
        const auto now = Clock::now();
        if (agentsEnd_ && now >= *agentsEnd_)
            agentsFinish();
        if (open_ && now >= open_->next)
            stepTurn(now);
    }

    void agentsFinish() {
        agentsEnd_.reset();
        if (crashAtAgentsEnd_) {
            note("exit", "crash");
            std::exit(1);
        }
        if (open_) {
            // A turn is open: the results go into it, and nothing wakes.
            agents_ = 0;
            emit(ChildAgents{0});
            if (busy_) {
                busy_ = false;
                emit(Busy{false});
            }
            note("agents-end", "into-turn");
            return;
        }
        // Busy before the count of zero, so the server never sees the AI waiting between them (docs/driver-protocol.md,
        // "Busy"), then the wake.
        if (!busy_) {
            busy_ = true;
            emit(Busy{true});
        }
        agents_ = 0;
        emit(ChildAgents{0});
        emit(Wake{"soak: the sub-agents finished"});
        wakeOwed_ = true;
        note("wake");
    }

    void stepTurn(Clock::time_point now) {
        Turn& t = *open_;
        if (t.what == "crash") {
            if (!t.textOpen) {
                emit(Text{t.turn, "working "});
                t.textOpen = true;
            }
            if (now >= t.end) {
                note("exit", "crash");
                std::exit(1);
            }
            t.next = t.end;
            return;
        }
        if (t.what == "credits") {
            emit(Error{"usage limit reached", "wait for the reset", t.turn, ErrorCode::UsageLimit,
                std::uint64_t(unixMs() / 1000 + 3600)});
            finish(Outcome::Error);
            return;
        }
        if (t.what == "slow") {
            if (now >= t.end) {
                finish(Outcome::Ok);
                return;
            }
            emit(Text{t.turn, "word" + std::to_string(t.words++) + " "});
            t.textOpen = true;
            const Steering::Given g = steering_.boundary();
            if (g.report)
                emit(*g.report);
            t.next = now + std::chrono::milliseconds(100);
            return;
        }
        if (t.what == "agents") {
            const std::uint32_t n = std::uint32_t(std::max<long>(1, std::min<long>(arg(t, 0, 2), 8)));
            agents_ = n;
            if (!gHideAgents)
                emit(ChildAgents{n});
            emit(Tool{t.turn, "Agent", "soak sub-agents"});
            if (!claude_ && !gHideAgents) {
                // The rpc driver keeps its host for agents that outlive the turn, and says so before the done.
                busy_ = true;
                emit(Busy{true});
            }
            agentsEnd_ = now + std::chrono::milliseconds(arg(t, 1, 3000));
            crashAtAgentsEnd_ = t.args.size() > 2 && t.args[2] == "crash";
            emit(Text{t.turn, "started sub-agents"});
            emit(TextEnd{t.turn});
            finish(Outcome::Ok);
            return;
        }
        emit(Text{t.turn, "ok"});
        emit(TextEnd{t.turn});
        finish(Outcome::Ok);
    }
};

} // namespace

int main(int argc, char** argv) {
    std::string kind;
    std::string cwd = ".";
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--kind" && i + 1 < argc)
            kind = argv[++i];
        else if (a == "--cwd" && i + 1 < argc)
            cwd = argv[++i];
        else if (a == "--plant" && i + 1 < argc)
            gHideAgents = std::string(argv[++i]) == "hide-agents";
    }
    if (kind != "claude" && kind != "rpc") {
        std::fprintf(stderr, "usage: nexus-soak-driver --kind claude|rpc [--cwd <dir>] ...\n");
        return 2;
    }
    Driver driver(kind == "claude", cwd + "/soak-truth.log");
    return driver.run();
}
