// Every kind the importer carries, in the order a run writes them. A new kind is one line here and a file of its own.
#include "importer.h"

namespace nexus::app::migration {

std::vector<std::unique_ptr<ImportKind>> default_import_kinds() {
    std::vector<std::unique_ptr<ImportKind>> kinds;
    kinds.push_back(make_v1_build_kind());
    kinds.push_back(make_roster_kind());
    kinds.push_back(make_house_kind());
    kinds.push_back(make_sessions_kind());
    kinds.push_back(make_bus_messages_kind());
    kinds.push_back(make_board_kind());
    kinds.push_back(make_timers_kind());
    kinds.push_back(make_dashboards_kind());
    kinds.push_back(make_duty_kind());
    kinds.push_back(make_ended_work_kind());
    kinds.push_back(make_own_work_kind());
    kinds.push_back(make_credits_kind());
    kinds.push_back(make_session_facts_kind());
    kinds.push_back(make_ui_layer_kind());
    kinds.push_back(make_window_kind());
    kinds.push_back(make_cairns_kind());
    kinds.push_back(make_credential_names_kind());
    kinds.push_back(make_driver_launch_kind());
    kinds.push_back(make_reserve_kind());
    kinds.push_back(make_tool_grants_kind());
    kinds.push_back(make_fleet_config_kind());
    kinds.push_back(make_services_kind());
    kinds.push_back(make_vendor_homes_kind());
    kinds.push_back(make_memory_kind());
    kinds.push_back(make_registry_kind());
    kinds.push_back(make_left_behind_kind());
    kinds.push_back(make_identities_kind());
    kinds.push_back(make_secrets_kind());
    return kinds;
}

}  // namespace nexus::app::migration
