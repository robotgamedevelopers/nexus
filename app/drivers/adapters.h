#pragma once

#include "../store/store.h"
#include "json.h"
#include "meter.h"
#include "protocol.h"
#include "codex_images.h"
#include "status.h"

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::drivers {

inline constexpr std::uint64_t kCatalogSweepIntervalMs = 24ULL * 60ULL * 60ULL * 1000ULL;

struct CatalogModelEntry {
    std::string id;
    std::vector<std::string> efforts;
    std::string default_effort;
    bool is_default = false;
};

struct HarnessCatalog {
    Harness harness = Harness::Mock;
    std::uint64_t refreshed_at_ms = 0;
    std::vector<CatalogModelEntry> models;
};

// Persists and sweeps 24h vendor CLI model catalogs inside Layer A2 `app/store`.
class ModelCatalogStore {
public:
    static inline constexpr std::string_view kKind = "driver_catalog";

    static bool needs_refresh(const std::optional<HarnessCatalog>& current, std::uint64_t now_ms,
                              std::uint64_t interval_ms = kCatalogSweepIntervalMs);

    static Status save(store::Store& st, const HarnessCatalog& cat);
    static Status load(const store::Store& st, Harness harness, std::optional<HarnessCatalog>& out);
};

// Parses catalog lists from native harness initialization / model/list JSON responses.
Status parse_claude_catalog(const JsonValue& init_response, std::uint64_t now_ms, HarnessCatalog& out);
Status parse_codex_catalog(const JsonValue& model_list_result, std::uint64_t now_ms, HarnessCatalog& out);
Status parse_muse_catalog(const JsonValue& model_list_result, std::uint64_t now_ms, HarnessCatalog& out);
Status parse_acp_catalog(Harness h, const JsonValue& session_new_result, std::uint64_t now_ms, HarnessCatalog& out);

// R244: Parses Antigravity Cloud Code / G1 quota buckets (`retrieveUserQuota`, `_meta.antigravity.quota`, etc.).
Status parse_antigravity_quota(const JsonValue& doc, std::uint64_t now_ms, std::vector<proto::Quota>& out);
Status parse_antigravity_quota_json(std::string_view json_text, std::uint64_t now_ms, std::vector<proto::Quota>& out);

// Codex goal state tracker (`CodexGoal.tla` revision fence).
struct CodexGoalTracker {
    std::string thread_id;
    std::string status; // "active", "paused", "blocked", "usageLimited", "budgetLimited", "complete", "cleared"
    std::string objective;
    std::uint64_t revision = 0;

    bool active() const { return status == "active"; }
    std::optional<std::pair<std::string, JsonValue>> make_request(std::string_view prompt) const;
    Status on_notification(std::string_view method, const JsonValue& params, bool* changed = nullptr);
    Status on_answer(std::string_view method, const JsonValue& result, std::uint64_t at_revision,
                     bool* changed = nullptr);
};

// Formats a permission refusal log line when Grok/MCP rejects an unserved tool (never leaking args).
std::optional<std::string> format_grok_permission_refusal(const JsonValue& params, const JsonValue& outcome);

// Unified native harness adapter translating outgoing commands and incoming JSON lines for all 5 CLIs + Mock.
class HarnessAdapter {
public:
    explicit HarnessAdapter(Harness harness);

    Harness harness() const { return harness_; }
    void set_image_scope(CodexImageScope scope);

    // Encodes control / turn JSON lines sent to the child CLI's stdin.
    std::string encode_initialize(std::uint64_t req_id, std::string_view startup_context = {}) const;
    std::string encode_session_open(std::uint64_t req_id, std::string_view cwd,
                                    std::string_view resume_id, bool include_mcp,
                                    std::string_view model = {}, std::string_view effort = {}) const;
    std::string encode_turn_start(std::uint64_t req_id, std::uint64_t turn, std::string_view vendor_sid,
                                  std::string_view prompt, std::string_view model = {},
                                  std::string_view effort = {}) const;
    std::string encode_steer(std::uint64_t req_id, std::uint64_t turn, std::uint64_t steer_id,
                             std::string_view vendor_sid, std::string_view text) const;
    std::string encode_stop(std::uint64_t req_id, std::uint64_t turn, std::string_view vendor_sid) const;
    std::string encode_catalog_query(std::uint64_t req_id) const;

    // Decodes one native line from stdout into zero or more DriverMessages.
    Status feed_vendor_line(std::string_view line, std::uint64_t active_turn,
                            std::vector<proto::DriverMessage>& events_out);

    // R243: Seals any active streamed text block before appending a mid-turn user notice.
    void set_turn_active(bool v) { turn_active_ = v; }
    bool seal_text_block(std::uint64_t active_turn, std::vector<proto::DriverMessage>& events_out);
    bool in_text_block() const { return in_text_block_; }

    bool has_active_mcp_call() const { return !active_mcp_calls_.empty(); }
    std::string active_mcp_title() const;
    void clear_mcp_calls() { active_mcp_calls_.clear(); }

    std::string vendor_session_id() const { return vendor_sid_; }
    std::size_t active_child_count() const { return active_children_.size(); }
    std::vector<std::string> active_child_labels() const;

private:
    proto::ChildAgents make_child_agents_msg() const;
    void record_child_start(const std::string& id, std::string_view label);
    bool record_child_end(const std::string& id);
    void emit_codex_image(const JsonValue& item, std::uint64_t active_turn,
                          std::vector<proto::DriverMessage>& events_out);

    Harness harness_;
    std::string vendor_sid_;
    std::map<std::string, std::string> active_children_; // call/session id -> sanitized label
    std::vector<std::string> child_order_;
    std::map<std::string, std::string> active_mcp_calls_;
    bool in_text_block_ = false;
    bool turn_active_ = false;
    CodexGoalTracker goal_;
    CodexImageScope image_scope_;
    CodexTurnImages codex_images_;
};

} // namespace nexus::app::drivers
