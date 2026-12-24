// A model's own limit (v1.0.80: Claude's Fable week used up, src/server/supervisor.cpp:147, :1357-1398): it holds that
// model and never the account, and the person chooses another account or another model. What is kept is the limit as it
// happened. Whether a choice still waits is read off the session as it is now (awaits_choice), so there is nothing to
// take back: another turn, another model or account, the person's stop or a fresh conversation each end it.
#pragma once

#include "meter.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::drivers {

struct SessionSnapshot;

struct ModelLimit {
    std::uint64_t request = 0;                // 0: none. The turn that comes next, as v1's request (hub.cpp:5562)
    std::string account;                      // whose limit it is, and the model, as the session had them then
    std::string model;
    std::vector<std::string> spent_accounts;  // every account at this limit since the AI last answered
};

// Whether a usage limit is Fable's alone, by the windows the harness read out: Fable's week used up, the account's week
// read and not, and its five hours not used up. A session told another model by name hit no Fable limit.
bool fable_only_limit(const std::vector<MeterQuota>& quota, std::string_view model);

// The open turn ended at its model's limit.
void note_model_limit(SessionSnapshot& snap);

// The person's choice of another account or model is waited for.
bool awaits_choice(const SessionSnapshot& snap);

} // namespace nexus::app::drivers
