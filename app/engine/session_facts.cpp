#include "app/engine/session_facts.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <utility>

namespace nexus::app::engine {

std::optional<sync::SessionMeter> session_meter_facts(const drivers::SessionSnapshot& snap, std::uint64_t sid) {
    if (!snap.meter.has_value()) return std::nullopt;
    const drivers::SessionMeter& in = *snap.meter;
    sync::SessionMeter out;
    out.session_id = sid;
    out.harness = std::string(drivers::harness_name(snap.config.harness));
    out.account = snap.config.account;
    out.model = snap.config.model;
    out.context_used = in.context_used.value_or(0);
    out.context_size = in.context_window.value_or(0);
    if (in.tokens.has_value()) {
        out.input_tokens = in.tokens->input;
        out.output_tokens = in.tokens->output;
        out.cached_read_tokens = in.tokens->cached_read.value_or(0);
        out.cached_write_tokens = in.tokens->cached_write.value_or(0);
    }
    // v1 rounds the dollars to ten-thousandths (Hub's SessionUsageInfo, std::llround(costUsd * 10000)).
    if (in.cost_usd.has_value() && std::isfinite(*in.cost_usd) && *in.cost_usd >= 0.0) {
        const double scaled = std::round(*in.cost_usd * 10000.0);
        if (scaled < static_cast<double>(std::numeric_limits<std::int64_t>::max())) {
            out.has_cost = true;
            out.cost_ten_thousandths = static_cast<std::uint64_t>(scaled);
        }
    }
    // v1's SessionUsage::empty(): nothing known is nothing shown.
    if (!out.has_context() && !out.has_tokens() && !out.has_cost) return std::nullopt;
    return out;
}

sync::SessionAgentsRecord session_agents_facts(const drivers::SessionSnapshot& snap, std::uint64_t sid) {
    sync::SessionAgentsRecord rec;
    rec.session_id = sid;
    rec.harness = std::string(drivers::harness_name(snap.config.harness));
    rec.parent_model = snap.config.model;
    rec.parent_effort = snap.config.effort;
    // The record's bounds are SessionCursorEngine::set_session_agents' (v1.0.44 78d29433: the count stays true
    // past the labels kept); kept here too, so a tick compares what the cursor would hold.
    rec.child_count = std::min(snap.child_count, sync::kMaxChildAgents);
    // The parent is one agent while its turn is open (v1 Supervisor::activeAgents: children + the open turn).
    rec.total_agents = std::min(rec.child_count + (snap.open_turn != 0 ? 1u : 0u), sync::kMaxActiveAgents);
    const std::size_t labels = std::min(snap.child_labels.size(), sync::kMaxChildLabels);
    rec.children.reserve(labels);
    for (std::size_t i = 0; i < labels; ++i) {
        sync::ChildAgentRun run;
        run.label = snap.child_labels[i];
        if (i < snap.child_models.size()) run.model = snap.child_models[i];
        if (i < snap.child_efforts.size()) run.effort = snap.child_efforts[i];
        rec.children.push_back(std::move(run));
    }
    return rec;
}

sync::SessionInfoRecord session_info_facts(const drivers::SessionSnapshot& snap, std::uint64_t sid) {
    sync::SessionInfoRecord rec;
    rec.session_id = sid;
    rec.ai = snap.config.ai_name;
    rec.harness = std::string(drivers::harness_name(snap.shown_harness()));
    rec.account = snap.shown_account();
    rec.model = snap.shown_model();
    rec.effort = snap.shown_effort();
    rec.pinned = snap.account_pinned;
    return rec;
}

sync::SessionCreditsRecord session_credits_facts(const drivers::SessionSnapshot& snap, std::uint64_t sid,
                                                 const AccountTexts& accounts) {
    sync::SessionCreditsRecord rec;
    rec.session_id = sid;
    rec.out = snap.credits.out();
    // v1 shows none of it once credits are back: when, and which account, are facts of being out.
    if (rec.out) {
        rec.reset_at = snap.credits.reset_at();
        rec.account = snap.credits.out_account();
        if (const auto known = accounts.find(rec.account); known != accounts.end()) {
            rec.account_email = known->second.email;
            rec.account_label = known->second.label;
        }
    }
    return rec;
}

sync::SessionGoalRecord session_goal_facts(const drivers::SessionSnapshot& snap, std::uint64_t sid) {
    sync::SessionGoalRecord rec;
    rec.session_id = sid;
    rec.goal = snap.goal;
    return rec;
}

store::Status publish_session_facts(store::Store& store, sync::SessionCursorEngine& cursor,
                                    const drivers::SessionSnapshot& snap, std::uint64_t sid,
                                    const AccountTexts& accounts) {
    // A session the cursor has closed keeps no info (close_session erases it): write only for an open one.
    if (cursor.is_open(sid)) {
        const auto key = std::to_string(sid);
        const std::pair<const char*, store::Bytes> records[] = {
            {sync::kKindSessionInfo, sync::encode_session_info_record(session_info_facts(snap, sid))},
            {sync::kKindSessionCredits, sync::encode_session_credits_record(session_credits_facts(snap, sid, accounts))},
        };
        for (const auto& record : records) {
            const char* const kind = record.first;
            const store::Bytes& value = record.second;
            const auto held = store.get(kind, key);
            if (held && held->value == value) continue;
            const auto put = store.transact([&](store::Transaction& tx) { return tx.put(kind, key, value); });
            if (!put.is_ok()) return put;
        }
        const auto goal = session_goal_facts(snap, sid);
        const auto held = store.get(sync::kKindSessionGoal, key);
        const store::Bytes value = goal.goal.empty() ? store::Bytes{} : sync::encode_session_goal_record(goal);
        if (goal.goal.empty() ? held.has_value() : !held || held->value != value) {
            const auto put = store.transact([&](store::Transaction& tx) {
                return value.empty() ? tx.erase(sync::kKindSessionGoal, key) : tx.put(sync::kKindSessionGoal, key, value);
            });
            if (!put.is_ok()) return put;
        }
        if (snap.compacting != store.get(sync::kKindSessionCompacting, key).has_value()) {
            const auto put = store.transact([&](store::Transaction& tx) {
                return snap.compacting ? tx.put(sync::kKindSessionCompacting, key, sync::encode_session_compacting_record(sid))
                                       : tx.erase(sync::kKindSessionCompacting, key);
            });
            if (!put.is_ok()) return put;
        }
    }
    const auto meter = session_meter_facts(snap, sid);
    const auto held_meter = cursor.meter_for(sid);
    if (!meter) {
        // An empty usage is erased, never shown (v1 Hub::setSessionUsage, src/sync/hub.cpp:3312).
        if (held_meter) {
            if (const auto st = cursor.clear_session_meter(sid); !st.is_ok()) {
                return store::Status::failed("session meter was not cleared: " + st.message);
            }
        }
    } else if (!held_meter ||
               sync::encode_session_meter_record(*held_meter) != sync::encode_session_meter_record(*meter)) {
        if (const auto st = cursor.set_session_meter(*meter); !st.is_ok()) {
            return store::Status::failed("session meter was not written: " + st.message);
        }
    }
    const auto agents = session_agents_facts(snap, sid);
    const auto held = cursor.agents_for(sid);
    if (agents.total_agents == 0 && agents.child_count == 0) {
        // Nothing at work: no record, as v1 keeps no children for a count of 0 (Hub::setChildren).
        if (!held) return store::Status::ok();
        if (const auto st = cursor.clear_session_agents(sid); !st.is_ok()) {
            return store::Status::failed("session agents were not cleared: " + st.message);
        }
        return store::Status::ok();
    }
    if (!held || !(*held == agents)) {
        if (const auto st = cursor.set_session_agents(agents); !st.is_ok()) {
            return store::Status::failed("session agents were not written: " + st.message);
        }
    }
    return store::Status::ok();
}

}  // namespace nexus::app::engine
