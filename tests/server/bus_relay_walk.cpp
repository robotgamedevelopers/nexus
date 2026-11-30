// The walk whose traces BusRelayTrace.tla checks against models/BusRelay.tla: server/bus_relay.h driven for real, as
// the server's passes drive it (Drivers::serve), with a fake nova-bus for its runner that counts, from inside, what it
// appends for each nonce; a spawn that holds each send until the walk ends it; and the store's notes in a set that
// outlives a swap, which is a new BusRelay over the same notes, as an exec'd image is.
//
//   bus_relay_walk SEED STEPS OUT.tla [--faulty-rerun | --faulty-early | --faulty-swap-running]
//
// A step is one of: a pass that reads a driver's send of nonce 1 or 2 (ask), then tells the answers (answers); a pass
// with no read; a send ending as nova-bus took it, refused it, or ran past its deadline having appended or not; a
// swap, taken only at the relay's swap point (idle, as Drivers::swappable takes it); the driver ending. The inbox
// route and the store's note come and go, so that refusals happen too. After STEPS, every send still held ends and a
// last pass tells every answer. The faulty walks are the faults the spec must reject: a nonce read again sent again
// (rerun), a receipt told as a send starts (early), a swap while a send runs (swap-running).
#include "server/bus_relay.h"

#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using nexus::Command;
using nexus::CommandResult;
using nexus::server::BusRelay;

namespace {

constexpr int kNonces = 2;
constexpr nexus::sync::SessionId kSession = 1;
constexpr pid_t kDriver = 100;

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

std::string nonceOf(int n) { return std::string(31, '0') + std::to_string(n); }

int indexOf(const std::string& nonce) {
    for (int n = 1; n <= kNonces; ++n)
        if (nonceOf(n) == nonce) return n;
    throw std::runtime_error("an answer names no nonce of the walk: " + nonce);
}

nexus::sync::BusRelayAsk mailOf(int n) { return {"ada", "outside", "subject " + std::to_string(n), "message " + std::to_string(n), {}}; }

std::string tlaString(const std::string& s) { return "\"" + s + "\""; }

// The model's state, from what the code did, written after each event.
struct State {
    std::set<int> asked, noted, known, told;
    int runs[kNonces + 1]{}, pend[kNonces + 1]{}, appended[kNonces + 1]{};
    std::string result[kNonces + 1]{"none", "none", "none"}, answer[kNonces + 1]{"none", "none", "none"};
    bool live = true;

    std::string tla() const {
        std::ostringstream out;
        const auto set = [&](const std::set<int>& s) {
            out << "{";
            bool comma = false;
            for (int n : s) {
                out << (comma ? ", " : "") << n;
                comma = true;
            }
            out << "}";
        };
        const auto numbers = [&](const int* v) {
            out << "<<";
            for (int n = 1; n <= kNonces; ++n) out << (n > 1 ? ", " : "") << v[n];
            out << ">>";
        };
        const auto words = [&](const std::string* v) {
            out << "<<";
            for (int n = 1; n <= kNonces; ++n) out << (n > 1 ? ", " : "") << tlaString(v[n]);
            out << ">>";
        };
        out << "[asked |-> ";
        set(asked);
        out << ", noted |-> ";
        set(noted);
        out << ", known |-> ";
        set(known);
        out << ", runs |-> ";
        numbers(runs);
        out << ", pend |-> ";
        numbers(pend);
        out << ", appended |-> ";
        numbers(appended);
        out << ", result |-> ";
        words(result);
        out << ", answer |-> ";
        words(answer);
        out << ", told |-> ";
        set(told);
        out << ", driver |-> " << tlaString(live ? "live" : "ended") << "]";
        return out.str();
    }
};

struct Walk {
    std::mt19937 rng;
    std::string faulty;
    State s;
    std::ostringstream trace;
    std::set<std::string> store;   // the store's notes: they outlive a swap
    bool noteFails = false, routed = true;
    // The fake nova-bus: what the next send does, and what it appended for each nonce, counted from inside it.
    enum class Outcome { Sent, Failed, LostLate, AppendedLate } next = Outcome::Sent;
    struct Held {
        int nonce;
        std::packaged_task<CommandResult()> task;
    };
    std::deque<Held> held;   // the sends started and not yet ended
    int starting = 0;        // the nonce of the ask the walk is making, for the send it may start
    std::unique_ptr<BusRelay> relay;

    explicit Walk(unsigned seed, std::string fault) : rng(seed), faulty(std::move(fault)) { image(); }

    CommandResult bus(const Command& c, std::string_view input) {
        // `send --as ada --to outside -- <subject> -` with the body on its input: one message, for the nonce in it.
        require(c.program == "/usr/bin/env" && !c.arguments.empty(), "the send is not run through env -i");
        const std::string body(input);
        require(body.starts_with("message ") && body.ends_with("\n"), "the send's input is not its body");
        const int n = std::stoi(body.substr(8));
        CommandResult r;
        switch (next) {
        case Outcome::Sent:
            ++s.appended[n];
            r.end = CommandResult::End::Exited;
            r.out = "outside 1730800000000-" + std::to_string(n) + "\n";
            break;
        case Outcome::Failed:
            r.end = CommandResult::End::Exited;
            r.code = 1;
            r.err = "SEND FAILED to=outside: the bus is unavailable\n";
            break;
        case Outcome::AppendedLate:
            ++s.appended[n];
            r.end = CommandResult::End::TimedOut;
            break;
        case Outcome::LostLate:
            r.end = CommandResult::End::TimedOut;
            break;
        }
        return r;
    }

    // A server image: a new BusRelay, which knows nothing of the one before but the store's notes.
    void image() {
        relay = std::make_unique<BusRelay>(
            "/home/walk",
            [this](const Command& c, int, std::string_view input) { return bus(c, input); },
            [this](std::function<CommandResult()> job) {
                std::packaged_task<CommandResult()> task(std::move(job));
                auto result = task.get_future();
                held.push_back({starting, std::move(task)});
                return result;
            });
        if (faulty == "rerun") relay->injectRerunFault();
        if (faulty == "early") relay->injectEarlyFault();
        route();
    }

    void route() {
        std::map<std::string, std::string> inboxes;
        if (routed) inboxes["ada"] = "127.0.0.1:6379";
        relay->setRoutes({}, false, inboxes);
    }

    void observe() {
        s.noted.clear();
        s.known.clear();
        for (int n = 1; n <= kNonces; ++n) {
            if (store.contains(nonceOf(n))) s.noted.insert(n);
            if (relay->knows(kSession, nonceOf(n))) s.known.insert(n);
        }
    }

    void record() {
        observe();
        trace << ",\n  " << s.tla();
    }

    // The pass's answers, each told to the driver, or dropped once it has ended (Drivers::serve): a send that ended is
    // answered (Answer) and then told (Tell); a refusal or a repeat was answered at its read, and is told.
    void tell() {
        for (const BusRelay::Answer& a : relay->answers()) {
            const int n = indexOf(a.nonce);
            require(a.session == kSession, "an answer for another session");
            const std::string kind = a.receipt.empty() ? "refused" : "receipt";
            if (s.answer[n] == "none") {
                s.answer[n] = kind;
                record();
            }
            s.answer[n] = kind;
            s.told.insert(n);
            record();
        }
    }

    void read(int n) {
        const bool wasKnown = relay->knows(kSession, nonceOf(n));
        const std::size_t before = held.size();
        BusRelay::Notes notes{[this, n] { return store.contains(nonceOf(n)); },
                              [this, n] {
                                  if (noteFails) return false;
                                  store.insert(nonceOf(n));
                                  return true;
                              }};
        starting = n;
        relay->ask(kSession, kDriver, nonceOf(n), mailOf(n), notes);
        s.asked.insert(n);
        if (held.size() > before) {
            // Start: noted, and one send started; its answer is still to come.
            ++s.runs[n];
            ++s.pend[n];
            s.answer[n] = "none";
            s.told.erase(n);
        } else if (!wasKnown) {
            // Refused at its read: no inbox, no note, or sent once by an image before.
            s.answer[n] = "refused";
            s.told.erase(n);
        } else if (s.answer[n] != "none") {
            s.told.erase(n);   // answered the same again
        }                      // else: waits on its send
        record();
        tell();
    }

    void end(std::size_t which) {
        Held h = std::move(held[which]);
        held.erase(held.begin() + static_cast<std::ptrdiff_t>(which));
        const int pick = std::uniform_int_distribution<int>(0, 5)(rng);
        next = pick < 3 ? Outcome::Sent : pick < 4 ? Outcome::Failed : pick < 5 ? Outcome::AppendedLate : Outcome::LostLate;
        h.task();
        --s.pend[h.nonce];
        s.result[h.nonce] = next == Outcome::Sent ? "sent" : next == Outcome::Failed ? "failed" : "unknown";
        record();
    }

    void swap(bool atSwapPoint) {
        if (atSwapPoint && !relay->idle()) return;   // Drivers::swappable refuses: not a swap point
        image();
        record();
    }

    void driverEnds() {
        if (!s.live) return;
        s.live = false;
        record();
    }

    void step() {
        const int pick = std::uniform_int_distribution<int>(0, 99)(rng);
        if (pick < 34) {
            if (s.live) read(std::uniform_int_distribution<int>(1, kNonces)(rng));
        } else if (pick < 54) {
            tell();
        } else if (pick < 80) {
            if (!held.empty()) end(std::uniform_int_distribution<std::size_t>(0, held.size() - 1)(rng));
        } else if (pick < 90) {
            swap(true);
        } else if (pick < 95) {
            routed = !routed;
            route();
        } else if (pick < 99) {
            noteFails = !noteFails;
        } else {
            driverEnds();
        }
    }

    void run(int steps) {
        observe();
        trace << "  " << s.tla();
        // Each faulty walk makes its fault first, so that every seed shows it.
        if (faulty == "rerun") {
            read(1);
            read(1);
        } else if (faulty == "early") {
            read(1);
        } else if (faulty == "swap-running") {
            read(1);
            swap(false);
        }
        for (int i = 0; i < steps; ++i) step();
        // The end: every send still held ends, and a last pass tells every answer.
        while (!held.empty()) end(0);
        tell();
        if (faulty.empty()) {
            for (int n = 1; n <= kNonces; ++n) require(s.appended[n] <= 1, "a nonce's message was appended twice");
            require(relay->idle(), "the relay is not idle at the walk's end");
        }
    }
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 4 || argc > 5) {
        std::fprintf(stderr, "usage: bus_relay_walk SEED STEPS OUT.tla [--faulty-rerun|--faulty-early|--faulty-swap-running]\n");
        return 2;
    }
    std::string faulty;
    if (argc == 5) {
        const std::string flag = argv[4];
        if (flag == "--faulty-rerun") faulty = "rerun";
        else if (flag == "--faulty-early") faulty = "early";
        else if (flag == "--faulty-swap-running") faulty = "swap-running";
        else {
            std::fprintf(stderr, "bus_relay_walk: unknown flag %s\n", flag.c_str());
            return 2;
        }
    }
    try {
        Walk walk(static_cast<unsigned>(std::atoi(argv[1])), faulty);
        walk.run(std::atoi(argv[2]));
        std::ofstream out(argv[3]);
        out << "---- MODULE BusRelayTraceData ----\nEXTENDS Naturals\n";
        out << "\\* Written by tests/server/bus_relay_walk (seed " << argv[1] << ", steps " << argv[2]
            << (faulty.empty() ? "" : ", faulty " + faulty) << ").\n";
        out << "TraceNonces == 1.." << kNonces << "\n";
        out << "Trace == <<\n" << walk.trace.str() << "\n>>\n====\n";
        out.close();
        require(out.good(), "could not write the trace");
        return 0;
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "bus_relay_walk: %s\n", ex.what());
        return 1;
    }
}
