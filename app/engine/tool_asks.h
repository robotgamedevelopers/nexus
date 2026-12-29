// The asks an AI's tool waits for (nexus_ask_secret): one open at a time for a session, only while its turn is open, each
// heard once, by its own answer or by its turn's end. v1.0.80's Asker (drivers/rpc/nexus_rpc/secret_tool.py).
//
// models/ToolAsk.tla is its model (v1's RpcAskSecret), bound by app/engine/tool_asks_walk.cpp.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::engine {

class ToolAsks {
public:
    using Done = std::function<void(const std::string& said)>;

    // Whether `session` waits for one already.
    bool open(const std::string& session) const {
        for (const auto& held : asks_) if (held.second.session == session) return true;
        return false;
    }
    // Ask `n`, a number never used before, asked in `turn`. False, with `done` not called, when no turn is open or the
    // session waits for another.
    bool add(std::uint64_t n, const std::string& session, std::uint64_t turn, Done done) {
        if (turn == 0 || open(session)) return false;
        return asks_.emplace(n, Ask{session, turn, std::move(done)}).second;
    }
    // Its answer, at any time; one whose turn ended has been heard already, and this resolves nothing.
    void answered(std::uint64_t n, const std::string& said) {
        const auto it = asks_.find(n);
        if (it == asks_.end()) return;
        const Done done = std::move(it->second.done);
        asks_.erase(it);
        done(said);
    }
    // `turn_of` gives a session's open turn, 0 for none. An ask whose turn is over hears `said`.
    template <typename TurnOf>
    void settle(const TurnOf& turn_of, const std::string& said) {
        std::vector<Done> over;
        for (auto it = asks_.begin(); it != asks_.end();) {
            if (turn_of(it->second.session) == it->second.turn) {
                ++it;
                continue;
            }
            over.push_back(std::move(it->second.done));
            it = asks_.erase(it);
        }
        for (const auto& done : over) done(said);
    }
    // The engine is closing: the calls end with their connections.
    void clear() { asks_.clear(); }

private:
    struct Ask {
        std::string session;
        std::uint64_t turn = 0;
        Done done;
    };
    std::map<std::uint64_t, Ask> asks_;
};

}  // namespace nexus::app::engine
