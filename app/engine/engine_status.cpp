// What the running server tells nexus_health and nexus_version of itself (row 1.7): the facts of the caller's own
// session, the bus's own answer and the versions this program was built as. The words are app/broker/status_tools.cpp's
// (v1.0.80: drivers/claude/src/health.ts healthText, src/server/server.cpp formatVersionReply). A fact this server
// does not have is left out or said to be unknown; none is made up.
#include "app/broker/bus_duty_host.h"
#include "app/engine/engine.h"

#include <string>

#ifndef NEXUS_ENGINE_VERSION_STR
#define NEXUS_ENGINE_VERSION_STR ""
#endif
#ifndef NEXUS_ENGINE_COMMIT_STR
#define NEXUS_ENGINE_COMMIT_STR ""
#endif

namespace nexus::app::engine {
namespace {

broker::SessionMeterSnapshot meter_of(const drivers::SessionMeter& in) {
    broker::SessionMeterSnapshot out;
    if (in.context_used) out.context_used = static_cast<std::int64_t>(*in.context_used);
    if (in.context_window) out.context_window = static_cast<std::int64_t>(*in.context_window);
    if (in.tokens) {
        out.has_tokens = true;
        out.tokens_in = in.tokens->input;
        out.tokens_out = in.tokens->output;
        out.cached_read = in.tokens->cached_read.value_or(0);
        out.cached_write = in.tokens->cached_write.value_or(0);
    }
    if (in.cost_usd) out.cost_usd = *in.cost_usd;
    for (const drivers::MeterQuota& q : in.quota) {
        broker::SessionMeterSnapshot::QuotaRow row;
        row.minutes = static_cast<int>(q.minutes);
        row.model = q.model;
        row.used_percent = q.used_percent;
        out.quota.push_back(std::move(row));
    }
    return out;
}

}  // namespace

void UnifiedServerEngine::fill_caller_from_server(broker::CallerContext& caller) const {
    broker::HealthSnapshot& health = caller.health;
    // The session the call came from, as its connection names it, and only when it is this AI's.
    const drivers::SessionSnapshot* snap = drivers_ ? drivers_->session(caller.session_id) : nullptr;
    if (snap != nullptr && snap->config.ai_name != caller.ai_name) snap = nullptr;
    if (snap == nullptr) {
        health.capacity = "Sub-agents: not known (this call names no session of yours).";
    } else {
        health.harness = std::string(drivers::harness_name(snap->config.harness));
        health.subagent_labels = snap->child_labels;
        if (snap->child_count > snap->child_labels.size()) {
            health.background_programs = snap->child_count - snap->child_labels.size();
        }
        health.subagent_limit = snap->config.harness == drivers::Harness::Antigravity
                                    ? static_cast<std::int64_t>(-1)
                                    : static_cast<std::int64_t>(snap->config.max_subagents);
        if (snap->meter.has_value()) health.meter = meter_of(*snap->meter);
    }
    // The bus's line is its own answer to `pending`, as in v1 (health.ts: the pending query). A child has no mail.
    if (bus_ && bus_clock_ && !caller.is_child) {
        broker::PeerBusQuery query;
        query.action = "pending";
        const broker::DutyAnswer said = broker::BusDutyHost(*bus_, *bus_clock_).peer_query(caller, query);
        health.bus_kind = broker::HealthSnapshot::BusKind::query;
        health.bus_error = !said.ok;
        health.bus_text = said.text;
    }

    broker::VersionSnapshot& versions = caller.versions;
    versions.app_version = NEXUS_ENGINE_VERSION_STR;
    versions.commit = NEXUS_ENGINE_COMMIT_STR;
    // The sync protocol's hello carries no client version yet, so none is claimed.
    if (server_sync_) {
        for (const std::string& id : server_sync_->connected_client_ids()) {
            versions.clients.push_back(broker::VersionClient{id, "version not reported"});
        }
    }
}

}  // namespace nexus::app::engine
