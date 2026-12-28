#pragma once

#include "app/migration/v1_types.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::engine {

// What open keeps from accounts.json and ais.json. A bad entry is left out of registry and named in notices.
// The two files are not written. A kept AI is admin only when its own admin field was the JSON boolean true.
struct OpenRosterDecision {
    bool ok = false;
    bool accounts_object = false;
    bool ais_object = false;
    bool owner_found = false;
    std::string owner;
    bool workspace_org_found = false;
    std::string workspace_org;
    bool mas_owner_found = false;
    std::string mas_owner;
    migration::V1Registry registry;
    std::vector<std::string> notices;   // in words, a line each; the caller says them
    bool keeps_out_unknown = false;     // limit_keeps_out has a mistake in it: no AI with a limit is kept
    bool fell_back = false;     // choose_open_roster: this is what the last files say, not the ones given
    bool incomplete = false;    // something was set aside: what is not in registry is unknown, not removed
};

// os_owner is used when neither file names an owner.
[[nodiscard]] OpenRosterDecision decide_open_roster(std::string_view accounts_json,
                                                    std::string_view ais_json,
                                                    std::string_view os_owner);

// The two files as they were when the server last took them into use.
struct RosterTexts {
    std::string accounts;
    std::string ais;
};

// What a server opens with. A file with a mistake in it is not used at all while there are last files: as v1, which went on
// from the ones it had committed. So a slip of the pen costs nobody an AI, an account or a right, and gives none. With no
// last files (the first open), what is wrong is set aside and the rest is used.
[[nodiscard]] OpenRosterDecision choose_open_roster(std::string_view accounts_json, std::string_view ais_json,
                                                    const std::optional<RosterTexts>& last, std::string_view os_owner);

[[nodiscard]] std::string encode_last_roster(const RosterTexts& texts);
[[nodiscard]] std::optional<RosterTexts> decode_last_roster(std::string_view text);

}  // namespace nexus::app::engine
