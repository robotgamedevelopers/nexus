// nexus application, layer A7: nexus_version and nexus_health status formatters (pure C++17), ported from v1 so both
// answer in v1's words: nexus_health as drivers/claude/src/health.ts healthText (tests/driver/health_cases.json), its
// sub-agent line as running_readout (tests/driver/slots_cases.json), nexus_version as src/server/server.cpp
// formatVersionReply.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "app/broker/ssh_github.h"
#include "app/broker/traits.h"

namespace nexus::app::broker {

std::string format_tokens(std::uint64_t n);
std::string format_cost(double usd);
std::string format_meter_line(const SessionMeterSnapshot& meter);
std::string format_bus_line(const HealthSnapshot& snap);
// The sub-agent readout of a harness that reports no slot count to nexus; limit < 0: the harness has no setting for it.
std::string running_readout(const std::string& harness, const std::vector<std::string>& labels, std::size_t programs,
                            std::int64_t limit);
std::string format_health_report(const HealthSnapshot& snap);
std::string format_version_report(const VersionSnapshot& v);

BrokerInfraResult handle_version(const CallerContext& caller, const JsonValue& args);
BrokerInfraResult handle_health(const CallerContext& caller);

// Facts the running server knows. The engine fills these before handle_json. Handlers do not invent them.
struct RunningStatus {
    std::string app_version, build, commit;
    std::string harness = "unknown";
    std::vector<std::string> subagent_labels;
    std::size_t background_programs = 0;
    std::int64_t subagent_limit = -1;
    std::string capacity;
    SessionMeterSnapshot meter;
    HealthSnapshot::BusKind bus_kind = HealthSnapshot::BusKind::none;
    bool bus_error = false;
    std::string bus_text;
    std::vector<VersionClient> clients;
    std::string installed_client_version;
};

std::string format_waiting_mail(int waiting, int in_driver, int oldest_minutes);
void apply_running_status(CallerContext& caller, const RunningStatus& status);

// One live driver session, already chosen by the engine. present is false when this AI has none.
struct SessionReadout {
    bool present = false;
    std::string harness;
    std::vector<std::string> subagent_labels;
    std::uint32_t child_count = 0;
    std::int64_t subagent_limit = -1;
    bool native_bus_sender = false;
    bool has_meter = false;
    SessionMeterSnapshot meter;
};

struct WaitingMail {
    int waiting = 0;
    int in_driver = 0;
    int oldest_minutes = 0;
};

// Pure. No clock, socket, or process. The engine passes what it already counted.
RunningStatus assemble_running_status(std::string app_version, std::string build, std::string commit,
                                      const SessionReadout& session, bool bus_present, const WaitingMail& mail,
                                      const std::vector<std::string>& client_ids, bool bus_failed = false,
                                      std::string bus_failure = {});

}  // namespace nexus::app::broker
