// What the drivers say of each AI, as its friends read it (v1.0.80 src/sync/hub.cpp Hub::friends, and what fed it:
// setActivity, setChildren, setDriverEnd, noteRestart, setStalled, reportQuota). The engine's poll gives each session
// here as it leaves it; read() makes the readings BusEngine::update_friends and who_for take. The bus adds what is its
// own (the stop, presence, waiting mail, what an AI says of itself).
//
// In memory only, as v1's: a server that starts reads its sessions afresh. The stall and the restart count are
// app/engine/models/EngineFriendFacts.tla, bound by tests/engine_friend_facts_walk.cpp.
#pragma once

#include "app/bus/types.h"
#include "app/drivers/sessions.h"
#include "app/engine/turn_stall.h"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::engine {

// One AI of the roster, as friends read it before it has a session.
struct FriendSeat {
    std::string ai;
    std::string account;   // the one a new session of it starts on
    std::string harness;   // that account's
    bool admin = false;
    bool limited = false;
    unsigned max_subagents = drivers::kDefaultMaxSubagents;
};

struct FriendFactsConfig {
    std::vector<FriendSeat> seats;                      // in the roster's order
    std::map<std::string, std::string> account_text;    // an account as the window shows it: its email, label or name
    std::function<bool(const std::string& ai)> is_admin;            // for an AI the roster does not name
    std::function<bool(const std::string& account)> signed_out;     // its provider refused its login in this run
    std::function<std::string(const std::string& ai)> not_ready;    // why the last health check found it cannot run
    std::function<std::optional<drivers::AccountUsage>(const std::string& account)> usage;  // what was last read of it
};

class FriendFacts {
public:
    explicit FriendFacts(FriendFactsConfig config) : config_(std::move(config)) {}

    // A session as the poll left it. live: an open tab; one that is not is forgotten. shown: its activity as the window
    // shows it. now_ms: the wall clock, which the notes and who say. waits: at rest, it shows at work for what it waits on.
    void session_seen(const drivers::SessionSnapshot& snap, std::uint64_t sid, bool live,
                      drivers::SessionActivity shown, std::uint64_t now_ms, bool waits = false);
    // Whether anything friends read changed since this was last asked.
    [[nodiscard]] bool take_changed() { return std::exchange(dirty_, false); }
    // Why the session shows broken; empty when it does not.
    [[nodiscard]] std::string down(std::uint64_t sid) const;
    // Whether it shows at work only for what it waits on.
    [[nodiscard]] bool waits(std::uint64_t sid) const;
    // Every AI with a seat or a session, the seats first.
    [[nodiscard]] std::vector<bus::FriendStatus> read(std::uint64_t now_ms);

private:
    enum class Rank : std::uint8_t { Idle = 1, Down = 2, Working = 3 };

    struct Seen {
        std::string ai, account, harness, model, effort, goal, down_why, tool, last_end;
        std::vector<std::string> children;
        Rank rank = Rank::Idle;
        bool waits = false;                  // Working for nothing but what it waits on
        std::uint32_t pips = 0;
        bool credits_out = false;
        bool signed_out = false;             // its account's provider refused the login
        bool fallback = false;
        std::uint64_t reset_at = 0;
        std::uint64_t tool_at_ms = 0;
        std::uint64_t since_ms = 0;          // of rank
        // How its drivers end and start.
        bool alive = false;
        std::int64_t pid = 0;
        std::uint32_t ends = 0;
        bool working = false;                // a turn or a child of it was open at the last look
        bool recovery_owed = false;          // its driver ended with work open: the next one started recovers it
        std::uint64_t restart_day = 0;
        unsigned restarts = 0;               // on that day
        std::size_t transcript = 0;
        std::uint64_t heard = 0;
        std::vector<drivers::UsageWindow> usage;    // its account's
        std::size_t into_turn = 0;           // messages that came into the open turn, at the last look
        TurnStall stall;
        std::map<std::uint64_t, std::uint64_t> untaken;  // steer id -> when it was first seen written and not taken in
        std::string shown_as() const;        // what of it friends read, to know a change
    };

    void look(Seen& s, const drivers::SessionSnapshot& snap, bool made, std::uint64_t now_ms);
    [[nodiscard]] std::string account_text(const std::string& account) const;
    void read_session(bus::FriendStatus& f, const Seen& s, std::uint64_t now_ms) const;

    FriendFactsConfig config_;
    std::map<std::uint64_t, Seen> sessions_;
    std::map<std::string, unsigned> context_resets_;                // by AI
    std::map<std::string, std::uint64_t> last_online_ms_;           // by AI
    std::set<std::string> online_;                                  // the AIs the last reading found online
    bool dirty_ = true;
};

}  // namespace nexus::app::engine
