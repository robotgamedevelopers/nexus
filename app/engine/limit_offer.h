// What the window's limit choice offers (v1.0.80 src/sync/hub.cpp:5560 offerLimitChoice): when Claude's model is at its
// limit, another of the AI's accounts, and another model on the same one. Which of each is the game's
// (scripts/policy/after_limit.star); an answer that is no account that may be offered, or no fit model, is none.
#pragma once

#include "app/drivers/sessions.h"
#include "app/sync/session_info.h"

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace nexus::app::engine {

struct LimitOfferInputs {
    std::vector<std::string> linked;     // the AI's accounts, in link order
    std::vector<std::string> usable;     // of those, its subscriptions that are signed in and not known to be out
    bool current_usable = false;         // the session's own account is linked and signed in
};

class LimitOffers {
public:
    // A function of after_limit.star with one JSON object: its answer as a string, empty for None; nullopt: it failed.
    using Ask = std::function<std::optional<std::string>(const char* fn, const std::string& args_json)>;

    // The session's record while a choice waits, nullopt otherwise. The game is asked again only when what it is told
    // or its scripts (`scripts`, a number that moves with them) changed, or its last answer failed, kTries times in all.
    std::optional<sync::SessionLimitRecord> offer(const drivers::SessionSnapshot& snap, std::uint64_t sid,
                                                  const LimitOfferInputs& in, std::uint64_t scripts, const Ask& ask);

private:
    struct Asked {
        std::string key;
        sync::SessionLimitRecord record;
        int failures = 0;
    };
    static constexpr int kTries = 5;
    std::map<std::uint64_t, Asked> asked_;
};

}  // namespace nexus::app::engine
