#pragma once

#include "app/migration/v1_types.h"

#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::engine {

// What open keeps from accounts.json and ais.json. A bad entry is left out of registry and named in notices.
// The two files are not written. A kept AI is admin only when its own admin field was the JSON boolean true.
struct OpenRosterDecision {
    bool ok = false;
    // A top-level field that is present and not a string. Not an entry that can be set aside.
    bool refused = false;
    std::string refused_why;
    bool accounts_object = false;
    bool ais_object = false;
    bool owner_found = false;
    std::string owner;
    bool workspace_org_found = false;
    std::string workspace_org;
    bool mas_owner_found = false;
    std::string mas_owner;
    migration::V1Registry registry;
    std::vector<std::string> notices;
    bool incomplete = false;    // something was set aside: what is not in registry is unknown, not removed
};

// os_owner is used when neither file names an owner. Each notice is written to stderr and returned.
[[nodiscard]] OpenRosterDecision decide_open_roster(std::string_view accounts_json,
                                                    std::string_view ais_json,
                                                    std::string_view os_owner);

}  // namespace nexus::app::engine
