// Whether a tab's driver may start with what ais.json, accounts.json and the drivers file say now, and v1's reason when
// it may not (v1.0.80 src/server/drivers.cpp:687-760, resolveUnpinned): its AI's instance is on another machine, it is on
// no account, its account is no longer its AI's or is of another provider, or no program is named for its harness.
//
// Codex, Grok, Antigravity and Muse read their login from their home, so each account of an AI's has a home of its own
// (home_of_account). Claude is given its account's own token at each start, and has one home for all of them.
//
// Pure: nothing here reads a file, the store or a clock.
#pragma once

#include "app/drivers/sessions.h"
#include "app/engine/roster_settings.h"

#include <map>
#include <set>
#include <string>
#include <vector>

namespace nexus::app::engine {

struct LaunchRoster {
    struct Ai {
        RosterAiSettings settings;
        std::vector<std::string> accounts;  // those ais.json links to it
        std::string account;                // the one it runs on by default
    };
    std::map<std::string, Ai> ais;
    std::map<std::string, std::string> provider_of;   // each account accounts.json names
    std::vector<std::string> subscriptions;           // those that are not API-billed (roster_limited)
    std::map<std::string, std::string> programs;      // the drivers file: a harness's program; none at all: no such file
    std::map<std::string, std::string> home_account;  // home_key(): the account whose home is <state>/harness/<harness>/<AI>
    std::set<std::string> unconfirmed_homes;           // existing homes without a binding in an incomplete roster
    std::string state_dir;      // the server's own, whole; empty: homes are not judged
    std::string machine;
    std::string host_name;
    bool incomplete = false;    // an AI or an instance that is not here is unknown, and nothing is started on what it was
};

[[nodiscard]] std::string home_key(drivers::Harness harness, const std::string& ai);

// Whether `harness` reads its login from the AI's home, so that the home is one account's.
[[nodiscard]] bool login_in_home(drivers::Harness harness);

// The home of `ai`'s harness on `account` (drivers/rooms.h harness_home): the AI's first home for the account that is its
// own (home_account), another beside it for each further one. The one place that says which.
[[nodiscard]] std::string home_of_account(const std::string& state_dir, const LaunchRoster& roster, drivers::Harness harness,
                                          const std::string& ai, const std::string& account);

// Empty when the tab may start. An AI the roster does not hold, and the Mock test harness, are not judged here.
[[nodiscard]] std::string tab_start_refusal(const LaunchRoster& roster, const drivers::SessionConfig& tab);

}  // namespace nexus::app::engine
