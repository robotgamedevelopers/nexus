// Each v2 AI's outside bus address, and whether a sender is an AI, from the registry, as v1 (roadmap row 6.1,
// t-sp-bridge, part 3c; v1.0.80 src/server/bus_grants.{h,cpp}, models/BusGrants.tla beside this file).
//
// v1 asks the registry, off the serving loop, for the bus roster: every enabled AI with its harness, its own bus
// listener's address (127.0.0.1:<port>, or none) and whether it runs walled ("nexus-bus-roster-v1", one line per AI).
// From the last roster it read whole, each AI this server runs is given its inbox's address (its listener's, or the
// sprint's Redis when the server runs with prefixed names and the AI has no listener of its own and runs walled), and
// each message the outside bus delivers is sorted: its sender is an AI (a turn) or not (filtered). A delivery waits
// for a roster read by a query STARTED after the delivery was first seen (BusGrants::sender): an AI added or disabled
// since the last read, even while a read is in flight, is never decided from a stale roster.
//
// BusGrants is that state machine and nothing else: time is an argument, the query is started through an injected
// submit function, and its end is handed back to complete() on the loop. It runs no program, waits on nothing and
// sleeps never. The engine runs the query through the walled runner (app/engine/bus_roster_query.h).
//
// v2 has no driver profiles: v1 asked one query per profile launcher; v2 has one registry, so one query, and the AIs
// this server runs come from the engine's roster (refresh's local). Problems are kinds with a detail, never words:
// the words the person and the AIs see are the scripts' (rule 9).
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::bus {

// v1 BusGrants::read: the roster's header line, and its size bound (1 MiB, v1's).
inline constexpr std::string_view kBusRosterHeader = "nexus-bus-roster-v1\n";
inline constexpr std::size_t kBusRosterMaxBytes = 1024 * 1024;
// v1 BusGrants::refresh: the next query 30 s after a roster was read, 5 s after a query failed.
inline constexpr std::uint64_t kBusRosterRefreshMs = 30000;
inline constexpr std::uint64_t kBusRosterRetryMs = 5000;
// v1 runs the query with a 6 s limit (run(lookup, 6)).
inline constexpr std::uint64_t kBusRosterDeadlineMs = 6000;

// One enabled AI the registry lists.
struct BusRosterAI {
    std::string harness;
    std::string address;      // its own bus listener, 127.0.0.1:<port>, or "" for none
    bool no_sandbox = false;  // the registry runs it unwalled (the admin)
    bool operator==(const BusRosterAI& o) const {
        return harness == o.harness && address == o.address && no_sandbox == o.no_sandbox;
    }
    bool operator!=(const BusRosterAI& o) const { return !(*this == o); }
};
using BusRoster = std::map<std::string, BusRosterAI>;  // enabled name -> its row

// v1's endpoint(): 127.0.0.1:<port>, the port 1 through 65535 with no leading zero. Nothing off this machine.
bool loopback_bus_endpoint(std::string_view text);

// v1 BusGrants::read, the same refusals: more than 1 MiB, no header, a line without its tabs or newline, a mode other
// than sandbox or no-sandbox, a name that is not a bus name, a harness that is not an identifier (at most 128 of
// [A-Za-z0-9._:/-]), an address that is not loopback, a name twice. Any refusal refuses the whole roster (the
// old grant-only output cannot say a sender is absent). out is untouched on refusal.
bool parse_bus_roster(std::string_view text, BusRoster& out);

// v1 BusPeer: a delivery's sender is an AI (the message is a turn), not one (filtered), or not known yet.
enum class BusPeer : std::uint8_t { Pending = 0, AI = 1, Other = 2 };

enum class BusGrantsProblemKind : std::uint8_t {
    RosterUnreadable = 0,      // the query ended, but not with a roster read whole; detail says how
    ReaderNotStarted = 1,      // the query could not be started; detail is the runner's refusal
    RosterNotLoaded = 2,       // (lookup_problems only) no roster has been read yet
    SprintBusNotLoopback = 3,  // (problem only) the sprint's Redis is not 127.0.0.1:<port>; detail is it
};
struct BusGrantsProblem {
    BusGrantsProblemKind kind = BusGrantsProblemKind::RosterUnreadable;
    std::string detail;
    bool operator==(const BusGrantsProblem& o) const { return kind == o.kind && detail == o.detail; }
    bool operator!=(const BusGrantsProblem& o) const { return !(*this == o); }
};

// How one query ended, as the runner reports it. Only a launched run that exited 0, not cut by its deadline or a
// signal, whose output is a roster parse_bus_roster takes, is a roster.
struct BusRosterQueryEnd {
    bool launched = false;
    bool timed_out = false;
    bool signaled = false;
    int exit_code = -1;
    std::string out;  // the roster text (nexus-bus-roster-v1)
};

// Test-only faults: each is a reversed witness of BusGrants.tla, refused by the trace walk.
enum class BusGrantsFault : std::uint8_t {
    None = 0,
    StaleQuery = 1,   // a delivery may be decided by the query already in flight when it was first seen
    KnownSender = 2,  // a pending delivery whose sender the last roster named is taken as an AI
};

class BusGrants {
public:
    // Starts the query numbered ticket, off the loop, and returns true; complete(ticket, ...) is called on the loop
    // when it ends (never from inside submit). false, with why, when it could not be started at all.
    using Submit = std::function<bool(std::uint64_t ticket, std::string& why)>;

    explicit BusGrants(Submit submit) : submit_(std::move(submit)) {}

    // On every tick. local: each AI this server runs, name -> its harness. sprint_bus: the sprint's Redis with
    // prefixed names, "" with bare (v1 BusGrants::refresh). Starts a query when none runs, there is an AI to serve,
    // and either one is due (30 s after a roster, 5 s after a failure) or a delivery waits for one and the last
    // query did not fail.
    void refresh(const std::map<std::string, std::string>& local, std::uint64_t now_ms,
                 const std::string& sprint_bus = {});
    // The query numbered ticket ended. false (and nothing changes) for a ticket that is not the one in flight.
    bool complete(std::uint64_t ticket, const BusRosterQueryEnd& end, std::uint64_t now_ms);

    // Each AI of local with an inbox: its listener's address, or the sprint's Redis.
    const std::map<std::string, std::string>& addresses() const { return addresses_; }
    // Each AI of local whose address the last lookup could not give, and why (v1's relay says "temporary message bus
    // lookup failure" for one).
    const std::map<std::string, BusGrantsProblem>& lookup_problems() const { return lookup_problems_; }
    // What is wrong now, for the person: empty when nothing is.
    const std::vector<BusGrantsProblem>& problem() const { return problem_; }
    // The names in the last roster read whole (kept through a failed query; v1 knownSenders, for history only).
    const std::set<std::string>& known_senders() const { return known_senders_; }

    // The delivery id from name on recipient's inbox. Each new (id, name) on an inbox waits for the next query that
    // starts after it, to end with a roster read whole.
    BusPeer sender(const std::string& recipient, const std::string& id, const std::string& name);

    // For the walk and the tests: the code's own state.
    struct Inspect {
        std::uint64_t started = 0;    // queries started
        std::uint64_t completed = 0;  // the ticket of the last query that read a roster
        std::uint64_t in_flight = 0;  // the ticket running, 0 for none
        bool has_roster = false;
        bool failed = false;          // the last query (or start) failed
        std::string delivery_id;      // the delivery waiting on the inbox asked about, "" for none
        std::uint64_t delivery_required = 0;
    };
    Inspect inspect(const std::string& recipient) const;

    void set_fault_for_test(BusGrantsFault fault) { fault_ = fault; }

private:
    struct Delivery {
        std::string id, sender;
        std::uint64_t required = 0;
    };
    void recompute();

    Submit submit_;
    std::map<std::string, std::string> owners_;  // local, as last refreshed
    std::string sprint_bus_;
    std::optional<BusRoster> roster_;
    std::optional<BusGrantsProblem> failure_;  // the last query's (or start's) failure; cleared by a roster
    std::map<std::string, Delivery> deliveries_;
    std::uint64_t started_ = 0, completed_ = 0, in_flight_ = 0, next_ms_ = 0;
    std::map<std::string, std::string> addresses_;
    std::map<std::string, BusGrantsProblem> lookup_problems_;
    std::vector<BusGrantsProblem> problem_;
    std::set<std::string> known_senders_;
    BusGrantsFault fault_ = BusGrantsFault::None;
};

}  // namespace nexus::app::bus
