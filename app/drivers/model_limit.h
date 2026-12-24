// A model's own limit (v1.0.80: Claude's Fable week used up, src/server/supervisor.cpp:1357-1398): it holds that model and
// never the account, and the person chooses another account or another model. While the choice waits no turn opens: what
// comes is queued, whoever sent it (v1 Supervisor::advance, :2606). It ends for good with another model or account, the
// person's stop, a fresh conversation, or an answered turn (models/AppModelLimit.tla).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace nexus::app::drivers {

struct SessionSnapshot;

struct ModelLimit {
    bool waiting = false;
    std::uint64_t request = 0;                // names this limit: the turn that comes next, as v1's (hub.cpp:5562)
    std::string account;                      // whose limit it is
    std::vector<std::string> spent_accounts;  // every account at this limit since the AI last answered
};

// The open turn ended at its model's limit.
void note_model_limit(SessionSnapshot& snap);

// The person's choice of another account or model is waited for.
bool awaits_choice(const SessionSnapshot& snap);

} // namespace nexus::app::drivers
