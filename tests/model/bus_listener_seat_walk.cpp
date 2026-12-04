// A seeded random walk of one AI's sessions and their drivers, and its message bus listener (src/server/
// bus_listener_seat.h: takesListener, listenerRetires), written as a trace for TLC to check against
// models/BusListenerSeat.tla (BusListenerSeatTraceData.tla, BusListenerSeatTrace.tla):
//
//   bus_listener_seat_walk <seed> <steps> <out.tla> [--faulty-per-session | --faulty-lost]
//
// The walk plays the server and the drivers as Drivers does (src/server/drivers.cpp): it makes sessions with the next
// id, closes an idle one (its driver ended with it), starts a session's driver holding the listener exactly when
// takesListener says so, opens and ends turns, has a driver exit on its own, and after every step ends each driver
// listenerRetires names (Drivers::followListener). The continuing session is the AI's first open one, as
// Hub::noteSession has it on its default instance. Each record names the step and the state after it; after the
// retires a "settled" record says no retire is left, and the spec must have none either.
//
//   --faulty-per-session  every start holds a listener, as the server before 2026-12-04 gave each session's driver
//                         one: no step of the spec reaches that state (a deadlock).
//   --faulty-lost         the drivers listenerRetires names are kept: the continuing session's driver, started
//                         without the listener while another session held it, never gets it when that one closes;
//                         "settled" is not the spec's there (a deadlock).

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "server/bus_listener_seat.h"

namespace {

using nexus::server::SeatDriver;
using nexus::sync::SessionId;

// Enough ids that the continuing session closes, with another session's driver running, many times in a walk.
constexpr SessionId kMaxId = 40;
enum Driver { None = 0, Plain = 1, Holding = 2 };

class Walk {
public:
    Walk(std::uint64_t seed, std::string fault) : rng_(seed), fault_(std::move(fault)) {
        open_.insert(1);
        record("init", 0);
    }

    bool faultFired() const { return fired_; }
    bool moved() const { return moved_; }

    void step() {
        switch (below(8)) {
        case 0:
            if (next_ > kMaxId) return;
            open_.insert(next_++);
            record("make", 0);
            break;
        case 1:
        case 2: {
            const SessionId s = pick([&](SessionId id) { return open_.contains(id) && drv_[id] == None; });
            if (s == 0) return;
            const bool takes = nexus::server::takesListener(s, continuing(), seat());
            const bool holds = fault_ == "per-session" ? true : takes;
            fired_ |= holds != takes;
            drv_[s] = holds ? Holding : Plain;
            record("start", s);
            break;
        }
        case 3: {
            const SessionId s = pick([&](SessionId id) { return drv_[id] != None && !busy_[id]; });
            if (s == 0) return;
            busy_[s] = true;
            record("begin", s);
            break;
        }
        case 4: {
            const SessionId s = pick([&](SessionId id) { return busy_[id]; });
            if (s == 0) return;
            busy_[s] = false;
            record("finish", s);
            break;
        }
        case 5: {
            if (below(3) != 0) return;   // a driver's own end is rarer than the rest
            const SessionId s = pick([&](SessionId id) { return drv_[id] != None; });
            if (s == 0) return;
            drv_[s] = None;
            busy_[s] = false;
            record("exit", s);
            break;
        }
        default: {
            // Half the closes are of the continuing session, when it is idle: the close the listener follows.
            const SessionId first = continuing();
            const SessionId s = first != 0 && !busy_[first] && below(2) == 0 ? first :
                pick([&](SessionId id) { return open_.contains(id) && !busy_[id]; });
            if (s == 0) return;
            open_.erase(s);
            drv_[s] = None;
            record("close", s);
            break;
        }
        }
        follow();
    }

    void write(const char* path, std::uint64_t seed) const {
        std::FILE* out = std::fopen(path, "w");
        if (!out) fail("cannot write the trace");
        std::fprintf(out, "---- MODULE BusListenerSeatTraceData ----\n\\* Written by tests/model/bus_listener_seat_walk.cpp, "
                          "seed %llu%s.\nEXTENDS Integers, Sequences\nTraceMaxId == %llu\nTrace == <<\n",
                     static_cast<unsigned long long>(seed), fault_.empty() ? "" : (", --faulty-" + fault_).c_str(),
                     static_cast<unsigned long long>(kMaxId));
        for (std::size_t i = 0; i < trace_.size(); ++i)
            std::fprintf(out, "%s%s\n", trace_[i].c_str(), i + 1 < trace_.size() ? "," : "");
        std::fprintf(out, ">>\n====\n");
        std::fclose(out);
    }

private:
    std::size_t below(std::size_t n) { return std::uniform_int_distribution<std::size_t>(0, n - 1)(rng_); }

    template <typename Ok> SessionId pick(Ok ok) {
        std::vector<SessionId> ids;
        for (SessionId id = 1; id <= kMaxId; ++id)
            if (ok(id)) ids.push_back(id);
        return ids.empty() ? 0 : ids[below(ids.size())];
    }

    SessionId continuing() const { return open_.empty() ? 0 : *open_.begin(); }

    std::vector<SeatDriver> seat() {
        std::vector<SeatDriver> out;
        for (SessionId id = 1; id <= kMaxId; ++id)
            if (drv_[id] != None) out.push_back(SeatDriver{id, drv_[id] == Holding, !busy_[id]});
        return out;
    }

    // Drivers::followListener, after every step.
    void follow() {
        const std::vector<SessionId> retires = nexus::server::listenerRetires(continuing(), seat(), true);
        if (fault_ == "lost") {
            fired_ |= !retires.empty();
        } else {
            for (const SessionId id : retires) {
                if (drv_[id] == None || busy_[id]) fail("a retire of a driver that is not running and idle");
                moved_ |= drv_[id] == Plain;
                drv_[id] = None;
                record("retire", id);
            }
        }
        record("settled", 0);
    }

    void record(const char* op, SessionId arg) {
        static const char* names[] = {"\"none\"", "\"plain\"", "\"holding\""};
        std::ostringstream r;
        r << "[op |-> \"" << op << "\", arg |-> " << arg << ", open |-> {";
        bool first = true;
        for (const SessionId id : open_) {
            r << (first ? "" : ", ") << id;
            first = false;
        }
        r << "}, nextId |-> " << next_ << ", drv |-> <<";
        for (SessionId id = 1; id <= kMaxId; ++id) r << (id > 1 ? ", " : "") << names[drv_[id]];
        r << ">>, busy |-> <<";
        for (SessionId id = 1; id <= kMaxId; ++id) r << (id > 1 ? ", " : "") << (busy_[id] ? "TRUE" : "FALSE");
        r << ">>]";
        trace_.push_back(r.str());
    }

    [[noreturn]] static void fail(const std::string& why) {
        std::fprintf(stderr, "bus_listener_seat_walk: %s\n", why.c_str());
        std::exit(1);
    }

    std::mt19937_64 rng_;
    std::string fault_;
    bool fired_ = false;
    bool moved_ = false;
    std::set<SessionId> open_;
    SessionId next_ = 2;
    std::map<SessionId, Driver> drv_;   // every id's, None until a start (operator[] makes it)
    std::map<SessionId, bool> busy_;
    std::vector<std::string> trace_;
};

} // namespace

int main(int argc, char** argv) {
    std::string fault;
    if (argc == 5 && std::strcmp(argv[4], "--faulty-per-session") == 0) fault = "per-session";
    else if (argc == 5 && std::strcmp(argv[4], "--faulty-lost") == 0) fault = "lost";
    if (argc != 4 && fault.empty()) {
        std::fprintf(stderr, "usage: bus_listener_seat_walk <seed> <steps> <out.tla> [--faulty-per-session | "
                             "--faulty-lost]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    Walk walk(seed, fault);
    for (std::size_t i = 0; i < steps; ++i) walk.step();
    if (!fault.empty() && !walk.faultFired()) {
        std::fprintf(stderr, "bus_listener_seat_walk: the fault never fired in %zu steps\n", steps);
        return 1;
    }
    // A walk in which the listener never moved to a new continuing session would not check the move.
    if (fault.empty() && !walk.moved()) {
        std::fprintf(stderr, "bus_listener_seat_walk: the listener never moved in %zu steps\n", steps);
        return 1;
    }
    walk.write(argv[3], seed);
    return 0;
}
