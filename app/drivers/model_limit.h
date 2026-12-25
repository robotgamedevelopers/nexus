// What a session does at a limit that another account or model may lift.
//
// A model's own limit (v1.0.80: Claude's Fable week used up, src/server/supervisor.cpp:1357-1398): it holds that model and
// never the account, and the person chooses another account or another model. While the choice waits no turn opens: what
// comes is queued, whoever sent it (v1 Supervisor::advance, :2606). It ends for good with another model or account, the
// person's stop, a fresh conversation, or an answered turn (models/AppModelLimit.tla).
//
// An account's limit, for a session on the automatic choice of account (SessionConfig::auto_account): the server moves it to
// the AI's next account that may take the work (v1 Hub::rotate, src/sync/hub.cpp:5148). `moving` holds every turn until it
// has, or finds none (limit_left): then the account is out as any is.
//
// Whoever chooses, the person or the server (app/engine/session_limits.cpp), the turn the limit cut goes on first: in the
// same conversation by a word to go on, on another harness, which has none of it, by the request itself, whoever's it was
// (SessionSnapshot::request; v1 Supervisor's continuationPrompt, supervisor.cpp:1390-1397, 2358-2366).
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::drivers {

struct SessionSnapshot;

struct ModelLimit {
    bool waiting = false;
    bool moving = false;
    bool cut = false;                         // a turn was cut by it: its request goes on with the choice
    bool switched = false;                    // the server took another model by itself since the AI last answered
    bool said = false;                        // the session says that the choice is the person's
    std::uint64_t request = 0;                // names this limit: the turn that comes next, as v1's (hub.cpp:5562)
    std::string account;                      // whose limit it is
    std::vector<std::string> spent_accounts;  // every account at this limit since the AI last answered
};

// The open turn ended at its model's limit.
void note_model_limit(SessionSnapshot& snap);

// The same at the account's limit, on the automatic choice.
void note_account_limit(SessionSnapshot& snap, bool cut);

// No turn opens: another account or model is waited for, whoever chooses it.
bool limit_holds(const SessionSnapshot& snap);

// The person's choice of another account or model is waited for.
bool awaits_choice(const SessionSnapshot& snap);

// nexus's own words to go on with a request that a turn left unfinished: their turn works on that request, not on them.
bool goes_on(std::string_view prompt);

// Whether Claude's words for a refused turn say that the model in use is out, and not the account (v1
// drivers/claude/src/driver.ts:2730-2739): "You've reached your Fable limit", "You're out of usage credits. Switch to
// another model to continue."
bool names_a_models_limit(std::string_view said);

} // namespace nexus::app::drivers
