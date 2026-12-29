#pragma once

// What a Codex app server says of the agents an AI's thread spawned (v1 drivers/rpc/nexus_rpc/backends.py CodexAgents
// and codex_gather): which threads are the AI's own family, and each agent's result. Codex begins no turn of its own when
// agents end, and gives the AI no result in the subAgentActivity that says so: the result is the agentMessage text of the
// agent's own turn/completed. It is kept here until a turn of the AI's carries it (codex_results), or until the AI's own
// wait_agent call took it.

#include "json.h"

#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::drivers {

class CodexAgents {
public:
    struct Change {
        bool taken = false;  // the notification was about an agent, and is no event of the AI's own thread
        struct Mark {
            std::string agent;
            bool running = false;
            std::string path, model, effort;
        };
        std::vector<Mark> marks;
    };

    // One notification of the app server. root: the AI's own thread. root_item_stale: it is of a turn of the AI's own
    // thread that is over or not open, whose reports of a start count for nothing (a replay).
    Change on_notification(const std::string& root, std::string_view method, const JsonValue& params, bool root_item_stale);

    const std::vector<std::pair<std::string, std::string>>& results() const { return results_; }
    bool result_stopped(const std::string& id) const {
        const auto it = known_.find(id);
        return it != known_.end() && it->second.stopped;
    }
    void stop_results() {
        results_.clear();
        for (auto& entry : known_) entry.second.stopped = true;
    }
    void results_given() { results_.clear(); }
    // The wake's summary, one line an agent, and the results in full as the AI is given them (codex_prompt,
    // backends.py:1823-1829).
    std::string summary() const;
    std::string in_full() const;

private:
    void gather(const std::string& thread, const JsonValue& turn);

    // What the reports of an agent said of it, kept past its end: a new turn on its thread says none of it.
    struct Known {
        std::string path, model, effort;
        bool stopped = false;
    };
    std::set<std::string> family_;
    std::map<std::string, Known> known_;
    std::vector<std::pair<std::string, std::string>> results_;
};

}  // namespace nexus::app::drivers
