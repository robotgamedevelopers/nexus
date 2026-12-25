#include "app/engine/roster_aside.h"

#include "app/migration/v1_json.h"

namespace nexus::app::engine {

// Fail closed: the strict migration parsers refuse the whole registry on the first bad entry, and a
// kept entry is never set aside. The set-aside tests must fail on this form.
OpenRosterDecision decide_open_roster(std::string_view accounts_json,
                                      std::string_view ais_json,
                                      std::string_view os_owner) {
    (void)os_owner;
    OpenRosterDecision d;
    migration::V1Registry reg;
    if (!migration::parse_v1_accounts_json(accounts_json, reg).ok()) return d;
    if (!migration::parse_v1_ais_json(ais_json, reg).ok()) return d;
    if (!migration::validate_v1_registry(reg, "").ok()) return d;
    bool any_admin = false;
    for (const auto& ai : reg.ais) {
        if (ai.admin) any_admin = true;
    }
    if (reg.ais.empty() || !any_admin) return d;
    d.ok = true;
    d.accounts_object = true;
    d.ais_object = true;
    d.registry = std::move(reg);
    return d;
}

}  // namespace nexus::app::engine
