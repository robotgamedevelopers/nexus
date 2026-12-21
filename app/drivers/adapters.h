#pragma once

#include "../store/store.h"
#include "json.h"
#include "meter.h"
#include "protocol.h"
#include "codex_images.h"
#include "status.h"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::drivers {

namespace grok_batch { struct McpCommand; }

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
    std::string account{};
    std::uint64_t generation = 0;
    static constexpr std::uint64_t kFormat = 1;
    std::uint64_t format = kFormat;
};

// Persists and sweeps 24h vendor CLI model catalogs inside Layer A2 `app/store`.
class ModelCatalogStore {
public:
    static inline constexpr std::string_view kKind = "driver_catalog";

    static bool needs_refresh(const std::optional<HarnessCatalog>& current, std::uint64_t now_ms,
                              std::uint64_t interval_ms = kCatalogSweepIntervalMs);

    // Capture the marker before starting a driver. Updates fence both discovery and publication.
    static std::uint64_t generation(const store::Store& st, Harness harness);
    static Status mark_due(store::Store& st, Harness harness);
    static Status mark_all_due(store::Store& st);
    static Status refresh(store::Store& st, Harness harness, std::string_view account,
                          std::uint64_t captured, std::uint64_t now_ms,
                          const std::function<Status(HarnessCatalog&)>& discover,
                          std::optional<HarnessCatalog>& out);
    static Status save(store::Store& st, const HarnessCatalog& cat);
    static Status load(const store::Store& st, Harness harness, std::string_view account,
                       std::optional<HarnessCatalog>& out);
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

// Parent model/effort, catalog defaults, and Antigravity transcript brain root for sub-agent run resolution.
struct AgentParentContext {
    std::string model;
    std::string effort;
    std::vector<std::string> offered_models;
    std::map<std::string, std::vector<std::string>> model_efforts;
    std::map<std::string, std::string> default_efforts;
    std::string brain_dir;
};

// Unified native harness adapter translating outgoing commands and incoming JSON lines for all 5 CLIs + Mock.
class HarnessAdapter {
public:
    explicit HarnessAdapter(Harness harness);

    Harness harness() const { return harness_; }
    void set_image_scope(CodexImageScope scope);

    // Encodes control / turn JSON lines sent to the child CLI's stdin.
    std::string encode_initialize(std::uint64_t req_id, std::string_view startup_context = {}) const;
    std::string encode_initialized() const;
    std::string encode_session_open(std::uint64_t req_id, std::string_view cwd,
                                    std::string_view resume_id, bool include_mcp,
                                    std::string_view model = {}, std::string_view effort = {},
                                    const grok_batch::McpCommand* project_tools = nullptr) const;
    std::string encode_turn_start(std::uint64_t req_id, std::uint64_t turn, std::string_view vendor_sid,
                                  std::string_view prompt, std::string_view model = {},
                                  std::string_view effort = {}, std::string_view history = {}) const;
    std::string encode_steer(std::uint64_t req_id, std::uint64_t turn, std::uint64_t steer_id,
                             std::string_view vendor_sid, std::string_view text);
    std::string encode_stop(std::uint64_t req_id, std::uint64_t turn, std::string_view vendor_sid) const;
    std::string encode_catalog_query(std::uint64_t req_id) const;
    std::string encode_grok_billing();
    // Once per run of refused prompts, the manager can request one fresh
    // billing reading before delivering an otherwise untyped prompt error.
    bool grok_defer_refusal(const proto::Error& error, std::uint64_t now_ms, std::string& query);
    std::optional<proto::Error> grok_finish_refusal(std::uint64_t now_ms, bool failed = false);

    inline static constexpr std::uint64_t kAntigravityIdleSettleMs = 250;

    // Muse admits host commands independently of provider rate limits. Only track
    // actual writes, never the speculative encodings used for size checks.
    enum class MuseCall { Initialize, Session, Start, Steer, Interrupt };
    void muse_written(MuseCall call, std::uint64_t id, const std::string& line,
                      std::uint64_t steer_id = 0, std::string_view text = {}, bool person = true);
    std::optional<std::pair<std::string, bool>> muse_unadmitted_steer() const;
    bool muse_opening() const;
    bool muse_needs_session() const { return muse_init_ok_; }
    bool muse_boot_failed() const { return muse_boot_failed_; }
    bool muse_cancel_unadmitted();
    Status muse_retry(std::uint64_t now_ms, std::uint64_t& next_id, std::string& line);

    // Decodes one native line from stdout into zero or more DriverMessages.
    Status feed_vendor_line(std::string_view line, std::uint64_t active_turn,
                            std::vector<proto::DriverMessage>& events_out,
                            std::uint64_t now_ms = 0);

    // R249 / R250: Turn & foreground-generation lifecycle for Antigravity ACP turns and steers.
    // What begin_turn_context changes, so a turn that fails to open can be rolled back (defined below the class).
    struct TurnContextSnapshot;

    TurnContextSnapshot snapshot_turn_context() const;
    void restore_turn_context(const TurnContextSnapshot& snap);
    bool turn_active() const { return turn_active_; }
    std::uint64_t p0_req_id() const { return p0_req_id_; }

    void begin_turn_context(std::uint64_t p0_req_id, std::string_view prompt,
                            bool is_wake, bool is_peer, std::uint64_t now_ms);
    void set_turn_active(bool v);
    void set_tools_used(bool v = true) { tools_used_ = v; }
    bool tools_used() const { return tools_used_; }

    bool queues_steers() const { return harness_ == Harness::Antigravity; }
    void set_has_pending_steers(bool v) { has_pending_steers_ = v; }
    void set_ignore_manage_subagents_kill(bool v) { ignore_manage_subagents_kill_ = v; }
    void set_unbounded_queue_steers(bool v) { unbounded_queue_steers_ = v; }

    static constexpr std::uint64_t kClaudeSteerAckTimeoutMs = 15000;
    void advance_clock(std::uint64_t now_ms);
    void check_claude_steer_timeout(std::uint64_t active_turn, std::uint64_t now_ms,
                                    std::vector<proto::DriverMessage>& events_out);
    std::vector<std::string> take_untaken_steers();
    bool handoff_pending() const;
    bool prompt_generating() const { return prompt_generating_; }
    bool can_dispatch_queued_steer(std::uint64_t now_ms);
    void note_mcp_preempted();
    void on_steer_dispatched(std::uint64_t steer_id, bool person);
    // A steer encode_steer recorded but whose line never reached the driver (refused or failed write):
    // forget it, so no ack is awaited for it.
    void forget_unsent_steer(std::uint64_t steer_id);
    // A steer whose line was never written (over the cap at dispatch): recorded as refused, never in flight.
    void mark_steer_refused(std::uint64_t steer_id) {
        in_flight_steers_.erase(steer_id);
        refused_steers_.insert(steer_id);
    }

    const std::set<std::uint64_t>& in_flight_steers() const { return in_flight_steers_; }
    const std::vector<std::uint64_t>& delivered_steers() const { return delivered_steers_; }
    const std::set<std::uint64_t>& refused_steers() const { return refused_steers_; }
    const std::set<std::uint64_t>& person_steers() const { return person_steers_; }
    bool concurrent_steer_sent() const { return concurrent_steer_sent_; }

    // R243: Seals any active streamed text block before appending a mid-turn user notice.
    bool seal_text_block(std::uint64_t active_turn, std::vector<proto::DriverMessage>& events_out);
    bool in_text_block() const { return in_text_block_; }

    bool has_active_mcp_call() const { return !active_mcp_calls_.empty(); }
    std::string active_mcp_title() const;
    void clear_mcp_calls() { active_mcp_calls_.clear(); }

    void set_agent_parent_context(AgentParentContext ctx);
    void set_parent_model_effort(std::string model, std::string effort);
    void apply_catalog_for_agents(const HarnessCatalog& cat);
    void park_antigravity_turn(std::vector<proto::DriverMessage>* events_out = nullptr);

    void bind_codex_thread(const std::string& id);
    std::vector<std::string> codex_child_refresh(std::uint64_t now_ms);
    std::string vendor_session_id() const { return vendor_sid_; }
    std::string effective_parent_model() const;
    std::string effective_parent_effort() const;
    const std::vector<std::string>& offered_models() const { return offered_models_; }
    const std::map<std::string, std::string>& default_efforts() const { return default_efforts_; }
    std::size_t active_child_count() const { return active_children_.size(); }
    std::size_t claude_bg_tool_use_count() const { return claude_bg_tool_uses_.size(); }
    std::uint32_t background_program_count() const {
        return static_cast<std::uint32_t>(claude_commands_.size());
    }
    std::vector<std::string> active_child_labels(bool agents_only = false) const;
    std::vector<std::pair<std::string, std::string>> active_child_runs() const;

private:
    struct AgyManageOp {
        std::string action;
        std::vector<std::string> conversation_ids;
    };
    struct AgyInvokeMeta {
        std::string role;
        std::string model;
        std::string type_name;
    };

    proto::ChildAgents make_child_agents_msg(bool wake_required = false) const;
    void record_child_start(const std::string& id, std::string_view label,
                            std::string_view model = {}, std::string_view effort = {});
    bool record_child_end(const std::string& id);
    void clear_antigravity_turn_children(std::vector<proto::DriverMessage>* events_out);
    void emit_codex_item(const JsonValue& item, std::uint64_t active_turn,
                         std::vector<proto::DriverMessage>& events_out);
    void emit_codex_image(const JsonValue& item, std::uint64_t active_turn,
                          std::vector<proto::DriverMessage>& events_out);

    std::string default_effort_for_model(std::string_view model) const;
    std::string muse_default_effort(std::string_view model) const;
    std::string agy_tier_model(std::string_view spec) const;
    std::string agy_tier_effort(std::string_view model, std::string_view spec) const;
    std::pair<std::string, std::string> resolve_agy_spawn(std::string_view req_model,
                                                          std::string_view type_name) const;
    bool refresh_agy_transcript_run(const std::string& cid);
    void apply_acp_config_options(const JsonValue& configs_arr);
    std::pair<std::string, std::string> resolve_muse_run(
        const JsonValue& item, const std::pair<std::string, std::string>& prev) const;

    Harness harness_;
    std::string vendor_sid_;
    bool codex_thread_bound_ = false;
    struct CodexChildRead {
        std::uint64_t due_ms;
        std::string request;
    };
    std::map<std::string, CodexChildRead> codex_child_reads_;
    std::string codex_read_cursor_;
    std::uint64_t codex_read_sequence_ = 0;
    std::uint64_t codex_next_batch_ms_ = 0;
    std::map<std::string, std::string> active_children_; // call/session id -> sanitized label
    std::map<std::string, std::pair<std::string, std::string>> child_runs_; // id -> {model, effort}
    std::vector<std::string> child_order_;
    std::map<std::string, std::string> grok_child_parents_; // active child -> reporting session
    std::map<std::string, std::string> claude_task_run_id_;  // active Claude task_id -> run_id
    std::map<std::string, std::string> claude_foreground_;   // foreground local_bash task_id -> run_id
    std::set<std::string> claude_background_;                // non-nested background Claude task_ids
    std::set<std::string> claude_commands_;                  // shell/Monitor Claude task_ids
    std::set<std::string> claude_bg_tool_uses_;              // pending background launch tool_use_ids
    std::map<std::string, std::string> claude_fg_tool_to_task_; // foreground Agent tool_use_id -> task_id
    std::map<std::string, AgyInvokeMeta> agy_invoked_;   // invoke_subagent toolCallId -> {Role, Model, TypeName}
    std::map<std::string, std::string> agy_roles_;       // subagent cid -> Role (running or idle)
    std::map<std::string, std::pair<std::string, std::string>> agy_models_; // subagent cid -> {model, effort}
    std::set<std::string> agy_verified_;                 // subagent cids confirmed from transcript or list
    std::set<std::string> agy_spawned_ids_;              // running subagent cids (or toolCallId fallback)
    std::map<std::string, AgyManageOp> agy_managing_;    // manage_subagents toolCallId -> op
    std::map<std::string, std::string> agy_messaged_;    // send_message toolCallId -> Recipient cid
    std::map<std::string, std::string> conv_to_invoke_;  // subagent ConversationId -> invoke toolCallId
    std::map<std::string, std::string> invoke_to_conv_;  // invoke toolCallId -> subagent ConversationId
    std::set<std::string> killed_conv_ids_;              // deduplicated killed ConversationIds
    std::string parent_model_;
    std::string parent_effort_;
    std::string session_model_;
    std::string session_effort_;
    std::vector<std::string> offered_models_;
    std::map<std::string, std::vector<std::string>> model_efforts_;
    std::map<std::string, std::string> default_efforts_;
    std::string brain_dir_;
    std::map<std::string, std::string> active_mcp_calls_;
    std::uint64_t reply_turn_ = 0;
    std::uint64_t grok_billing_seq_ = 0;
    std::string grok_billing_pending_;
    bool grok_reading_current_ = false;
    bool grok_credits_out_ = false;
    std::optional<std::uint64_t> grok_reset_;
    std::optional<std::uint64_t> grok_failed_prompt_;
    bool grok_may_recheck_ = false;
    bool grok_rechecked_ = false;
    std::optional<proto::Error> grok_refusal_;
    std::uint64_t grok_refused_ms_ = 0;
    std::string agy_reply_prefix_;
    std::string claude_message_id_;
    std::set<std::string> claude_reported_messages_;
    std::string codex_turn_id_;
    std::string codex_last_closed_id_;
    struct MuseRequest {
        std::uint64_t id;
        std::string line;
        std::uint64_t steer_id;
        std::optional<std::uint64_t> refused_ms;
        std::uint64_t delay_ms = 0;
        std::string steer_text;
        bool person = true;
    };
    // At most one request per operation, tied to this process and never persisted.
    std::map<MuseCall, MuseRequest> muse_requests_;
    bool muse_tracking_ = false;
    bool muse_stopping_ = false;
    bool muse_init_ok_ = false;
    bool muse_boot_failed_ = false;
    std::string muse_turn_id_;
    std::string muse_closed_turn_id_;
    std::optional<std::uint64_t> muse_retry_status_;
    std::set<std::string> muse_open_items_;
    std::optional<proto::Error> codex_error_notice_;
    std::map<std::string, std::string> codex_text_;
    bool in_text_block_ = false;
    bool turn_active_ = false;

    // R249 / R250 Antigravity turn & steer FIFO state:
    std::uint64_t p0_req_id_ = 0;
    bool ahead_ = false;
    bool turn_is_wake_or_peer_ = false;
    bool tools_used_ = false;
    bool had_person_steer_ = false;
    bool has_pending_steers_ = false;
    bool prompt_generating_ = false;
    bool saw_prompt_reply_ = false;
    std::uint64_t last_reply_ms_ = 0;
    std::set<std::string> parent_tools_;
    struct ClaudeSteer {
        std::uint64_t steer_id = 0;
        std::string uuid;
        std::string text;
        bool taken = false;
    };
    std::vector<ClaudeSteer> claude_steers_;
    bool claude_awaiting_steer_ack_ = false;
    std::uint64_t claude_boundary_result_ms_ = 0;
    std::vector<std::string> claude_untaken_steers_;
    std::set<std::uint64_t> in_flight_steers_;
    std::vector<std::uint64_t> delivered_steers_;
    std::set<std::uint64_t> refused_steers_;
    std::set<std::uint64_t> person_steers_;
    bool ignore_manage_subagents_kill_ = false;
    bool unbounded_queue_steers_ = false;
    bool concurrent_steer_sent_ = false;

    CodexGoalTracker goal_;
    CodexImageScope image_scope_;
    CodexTurnImages codex_images_;
};

struct HarnessAdapter::TurnContextSnapshot {
    bool turn_active = false;
    std::uint64_t p0_req_id = 0;
    bool ahead = false;
    bool turn_is_wake_or_peer = false;
    bool tools_used = false;
    bool had_person_steer = false;
    bool has_pending_steers = false;
    bool prompt_generating = false;
    bool saw_prompt_reply = false;
    std::uint64_t last_reply_ms = 0;
    std::vector<ClaudeSteer> claude_steers;
    bool claude_awaiting_steer_ack = false;
    std::uint64_t claude_boundary_result_ms = 0;
    std::vector<std::string> claude_untaken_steers;
    std::set<std::uint64_t> in_flight_steers;
    std::vector<std::uint64_t> delivered_steers;
    std::set<std::uint64_t> refused_steers;
    std::set<std::uint64_t> person_steers;
    bool concurrent_steer_sent = false;
};

// Per-harness outbound stdin line cap: Mock/nexus-protocol strictly honors docs/driver-protocol.md (1 MiB);
// vendor harnesses allow up to 16 MiB for base64-encoded pasted images.
inline constexpr std::size_t max_write_line_bytes(Harness h) noexcept {
    return (h == Harness::Mock) ? proto::kMaxLineBytes : proto::kMaxWriteLineBytes;
}

} // namespace nexus::app::drivers
