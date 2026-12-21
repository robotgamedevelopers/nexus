#pragma once

#include "app/bus/bus.h"
#include "app/drivers/sessions.h"
#include "app/merge/coordinator.h"
#include "app/sync/session_cursor.h"
#include "app/sync/prompt_outbox.h"

#include <algorithm>
#include <cstdio>
#include <functional>

namespace nexus::app::engine {

// This host lives on the server tick thread. Bus callbacks only query the coordinator,
// never re-enter the bus. Driver transcripts have no per-entry timestamps in A8.
class SessionMerge final : public merge::Host {
    using Id = merge::SessionId;
    using Result = merge::Result;
    using Config = drivers::SessionConfig;
    using Item = drivers::SessionSnapshot::TranscriptItem;
    store::Store& store_;
    drivers::DriverSessionManager& drivers_;
    bus::BusEngine& bus_;
    bus::Clock& clock_;
    sync::SessionCursorEngine& cursor_;
    std::function<const Config*(const std::string&, const std::string&)> source_;
    bool dirty_ = false;

public:
    merge::Coordinator coordinator;
    SessionMerge(store::Store& db, drivers::DriverSessionManager& drivers, bus::BusEngine& bus,
                 bus::Clock& clock, sync::SessionCursorEngine& cursor, decltype(source_) source)
        : store_(db), drivers_(drivers), bus_(bus), clock_(clock), cursor_(cursor), source_(std::move(source)),
          coordinator(db, *this, {
              {"claude", {{"*haiku*", "*sonnet*", "*opus*", "*fable*"}, {"low","medium","high","xhigh","max"}, {"[1m]"}}},
              {"codex", {{"gpt-5*-mini*", "gpt-5*"}, {"minimal","low","medium","high","xhigh"}}},
              {"grok", {{"grok-4*-fast*", "grok-4*"}, {"low","medium","high","xhigh"}}}
          }) {}

    bool dirty() const { return dirty_; }
    void published() { dirty_ = false; }
    bool reserved(Id id) const { return coordinator.holds(id) || coordinator.is_pass(id); }

    void polled(Id id, const drivers::SessionSnapshot& snap) {
        if (!coordinator.is_pass(id) || (snap.open_turn && !snap.driver_down)) return;
        std::string text;
        for (const auto& item : snap.transcript) {
            if (item.kind != Item::Kind::AiText) continue;
            if (!text.empty()) text += '\n';
            text += item.text;
        }
        coordinator.pass_ended(id, !snap.last_turn_errored && !snap.driver_down, text, snap.last_error_message);
    }

    bool is_primary(Id id) override {
        for (const auto& [uid, primary] : bus_.snapshot().continuing_sessions)
            if (primary == id) return true;
        return false;
    }

    std::vector<Id> live_sessions(const std::string& ai) override {
        const auto state = bus_.snapshot();
        std::vector<Id> ids;
        for (const auto& endpoint : state.sessions) {
            if (endpoint.archived || endpoint.instance != "local" || endpoint.ai_name != ai) continue;
            const auto primary = state.continuing_sessions.find(endpoint.ai_uid);
            if (primary == state.continuing_sessions.end() || primary->second == endpoint.id) continue;
            ids.push_back(endpoint.id);
        }
        std::sort(ids.begin(), ids.end());
        return ids;
    }

    bool read(Id id, merge::SourceView& out) override {
        const auto* snap = drivers_.session(std::to_string(id));
        if (!snap || !source_(snap->config.ai_name, std::to_string(id))) return false;
        const auto routes = bus_.snapshot();
        if (std::none_of(routes.sessions.begin(), routes.sessions.end(), [&](const auto& endpoint) {
                return endpoint.id == id && endpoint.instance == "local" && endpoint.ai_name == snap->config.ai_name;
            })) return false;
        out.harness = drivers::harness_name(snap->config.harness);
        out.model = snap->config.model;
        out.effort = snap->config.effort;
        for (const auto& item : snap->transcript) {
            using K = merge::EntryKind;
            K kind = K::Notice;
            switch (item.kind) {
                case Item::Kind::UserPrompt: kind = item.peer ? K::Bus : K::Person; break;
                case Item::Kind::AiText: kind = K::AI; break;
                case Item::Kind::Tool: kind = K::Tool; break;
                case Item::Kind::Notice: break;
            }
            out.stream.entries.push_back({kind, item.text, true});
        }
        return true;
    }

    const Config* primary_config(const std::string& ai) const {
        const auto state = bus_.snapshot();
        for (const auto& endpoint : state.sessions) {
            if (endpoint.archived || endpoint.instance != "local" || endpoint.ai_name != ai) continue;
            const auto primary = state.continuing_sessions.find(endpoint.ai_uid);
            if (primary != state.continuing_sessions.end() && primary->second == endpoint.id)
                return source_(ai, std::to_string(endpoint.id));
        }
        return nullptr;
    }
    std::string harness_of(const std::string& ai) override {
        const auto* cfg = primary_config(ai);
        return cfg ? std::string(drivers::harness_name(cfg->harness)) : std::string{};
    }
    merge::Catalog catalog(const std::string& ai, const std::string& harness) override {
        const auto* cfg = primary_config(ai);
        if (!cfg || drivers::harness_name(cfg->harness) != harness) return {};
        std::optional<drivers::HarnessCatalog> stored;
        if (!drivers::ModelCatalogStore::load(store_, cfg->harness, cfg->account, stored).is_ok() || !stored)
            return {};
        merge::Catalog result;
        for (const auto& entry : stored->models) {
            if (entry.is_default) result.defaultModel = entry.id;
            result.order.push_back(entry.id);
            result.efforts[entry.id] = entry.efforts;
            result.defaultEfforts[entry.id] = entry.default_effort;
        }
        return result;
    }

    Result stop(Id id, std::vector<std::string>& dropped, bool& worked) override {
        const auto sid = std::to_string(id);
        const auto* snap = drivers_.session(sid);
        if (!snap) return Result::No("missing session");
        for (const auto& q : snap->queue)
            if (!q.is_peer && !q.is_wake) dropped.push_back(q.text);
        for (const auto& pending : snap->pending_steers)
            if (pending.person && !pending.queued_count) dropped.push_back(pending.text);
        worked = snap->open_turn || snap->child_count || !snap->queue.empty() || !snap->pending_steers.empty();
        const auto status = drivers_.blank_slate(sid);
        return status.is_ok() ? Result::Ok() : Result::No(status.message());
    }

    Result archive(Id id) override {
        const auto* snap = drivers_.session(std::to_string(id));
        if (snap && !snap->stopped_by_person) {
            const auto stopped = drivers_.blank_slate(std::to_string(id));
            if (!stopped.is_ok()) return Result::No(stopped.message());
        }
        const auto archived = bus_.archive_session(id);
        if (!archived.ok) return Result::No(archived.message);
        dirty_ = true;
        if (cursor_.is_open(id)) {
            const auto closed = cursor_.close_session(id);
            if (!closed.is_ok()) return Result::No(closed.message);
        }
        return Result::Ok();
    }

    Result open_session(const std::string& ai, const std::string& model, const std::string& effort,
                        const std::string& bubble, Id& out) override {
        const auto* source = primary_config(ai);
        if (!source) return Result::No("no configured driver");
        Config cfg = *source;
        const auto opened = bus_.open_session(ai, out, {}, "local", true);
        if (!opened.ok) return Result::No(opened.message);
        dirty_ = true;
        cfg.session_id = std::to_string(out);
        cfg.model = model;
        cfg.effort = effort;
        if (store_.get(drivers::DriverSessionManager::kSessionKind, cfg.session_id)) {
            (void)bus_.archive_session(out);
            return Result::No("session ID already in use");
        }
        auto status = drivers_.create_or_update_session(cfg);
        if (status.is_ok() && !bubble.empty()) status = drivers_.append_mid_turn_notice(cfg.session_id, bubble);
        if (!status.is_ok()) {
            (void)bus_.archive_session(out);
            return Result::No(status.message());
        }
        return Result::Ok();
    }
    Result name_session(Id id, const std::string& name) override {
        const auto named = store_.transact([&](store::Transaction& tx) {
            return tx.put(sync::kKindSessionName, std::to_string(id), store::Bytes(name.begin(), name.end()));
        });
        if (!named.is_ok()) return Result::No(named.message());
        const auto result = bus_.set_session_slug(id, name);
        return result.ok ? Result::Ok() : Result::No(result.message);
    }
    Result start_pass(const std::string& ai, const std::string& model, const std::string& effort,
                      const std::string& prompt, Id& out) override {
        const auto opened = open_session(ai, model, effort, {}, out);
        if (!opened.ok) return opened;
        (void)name_session(out, merge::kSummaryName);
        const auto sent = drivers_.submit_prompt(std::to_string(out), prompt, nullptr, false, clock_.now_ms());
        if (sent.is_ok()) return Result::Ok();
        (void)archive(out);
        return Result::No(sent.message());
    }
    Result give(Id id, const std::string& text, const std::string& key, bool opening) override {
        const auto sid = std::to_string(id);
        if (store_.get("merge_delivery", key)) return Result::Ok();
        const auto sent = opening ? drivers_.send_automated_wake(sid, text, clock_.now_ms())
                                  : drivers_.submit_prompt(sid, text, nullptr, false, clock_.now_ms());
        if (!sent.is_ok()) return Result::No(sent.message());
        const auto saved = store_.transact([&](store::Transaction& tx) { return tx.put("merge_delivery", key, {1}); });
        return saved.is_ok() ? Result::Ok() : Result::No(saved.message());
    }
    void say(Id id, const std::string& text) override {
        (void)drivers_.append_mid_turn_notice(std::to_string(id), text);
    }
    void log(const std::string& ai, const std::string& text) override {
        std::fprintf(stderr, "nexus merge %s: %s\n", ai.c_str(), text.c_str());
    }
};

} // namespace nexus::app::engine
