// In-memory window link for driving the production frame host with synthetic server snapshots.
#pragma once

#include "frame_host.h"

namespace nexus::test {

struct FakeLink : LinkPort {
    LinkState state;
    bool changed = false;
    std::vector<sync::Action> sent;

    bool poll(LinkState* out) override {
        if (!changed) {
            return false;
        }
        *out = state;
        changed = false;
        return true;
    }
    std::uint64_t send(sync::Action action) override { sent.push_back(std::move(action)); return sent.size(); }
    std::vector<sync::SessionId> history;   // the sessions whose earlier entries were asked for (requestHistory)
    void requestHistory(sync::SessionId id, std::uint64_t, std::uint64_t) override { history.push_back(id); }

    void ais(const std::vector<std::string>& names) {
        LinkState s;
        s.phase = sync::LinkPhase::Connected;
        std::vector<sync::ServerAI> list;
        for (const std::string& n : names) {
            list.push_back(sync::ServerAI{n});
        }
        s.sessions.setAIs(std::move(list));
        state = std::move(s);
        changed = true;
    }

    // The server's dashboards, the AIs as they are.
    void dashboards(std::vector<sync::Dashboard> list) {
        state.phase = sync::LinkPhase::Connected;
        state.sessions.setDashboards(std::move(list));
        changed = true;
    }
};

} // namespace nexus::test
