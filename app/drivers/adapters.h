#pragma once

#include "../store/store.h"
#include "codex_agents.h"
#include "agent_requests.h"
#include "claude_child_runs.h"
#include "agy_reply.h"
#include "file_edit.h"
#include "image_fit.h"
#include "json.h"
#include "meter.h"
#include "tool_link.h"
#include "protocol.h"
#include "codex_images.h"
#include "hook_calls.h"
#include "muse_spawns.h"
#include "status.h"

#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <functional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::drivers {

namespace grok_batch { struct McpCommand; }

// An RFC 3339 time as Unix seconds.
std::optional<std::uint64_t> utc_seconds(std::string_view s);

inline constexpr std::uint64_t kCatalogSweepIntervalMs = 24ULL * 60ULL * 60ULL * 1000ULL;

struct CatalogModelEntry {
    std::string id;
    std::vector<std::string> efforts;
    std::string default_effort;
    bool is_default = false;
    std::string resolved;   // the id the harness says this name stands for ("fable" -> "claude-fable-5-2"); may be empty
    // One model offered with two contexts: its family ("fable") and this row's context ("1m", empty for the standard
    // one), by which a script tells the rows apart (scripts/views/model_names.star). No family: the name is enough.
    std::string family;
    std::string context;
    std::string value;      // Claude: the SDK value its key stands for when that is no clean name; never shown
    bool operator==(const CatalogModelEntry& o) const {
        return id == o.id && efforts == o.efforts && default_effort == o.default_effort && is_default == o.is_default &&
               resolved == o.resolved && family == o.family && context == o.context && value == o.value;
    }
};

struct HarnessCatalog {
    Harness harness = Harness::Mock;
    std::uint64_t refreshed_at_ms = 0;
    std::vector<CatalogModelEntry> models;
    std::string account = {};    // the account it was offered on; empty: the harness's own login
};

// Persists and sweeps 24h vendor CLI model catalogs inside Layer A2 `app/store`.
class ModelCatalogStore {
public:
    static inline constexpr std::string_view kKind = "driver_catalog";

    static bool needs_refresh(const std::optional<HarnessCatalog>& current, std::uint64_t now_ms,
                              std::uint64_t interval_ms = kCatalogSweepIntervalMs);

    static Status save(store::Store& st, const HarnessCatalog& cat);
    // The stored form of a catalog (its size is what v1 bounds).
    static std::string encode(const HarnessCatalog& cat);
    static Status load(const store::Store& st, Harness harness, std::optional<HarnessCatalog>& out,
                       const std::string& account = {});
    // Every catalog kept; one that does not read is left out, as if it were not there.
    static std::vector<HarnessCatalog> load_all(const store::Store& st);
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

private:
    Status read(const JsonValue& goal, bool* changed);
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
    std::string account_home;
    std::string brain_dir;
};

// Unified native harness adapter translating outgoing commands and incoming JSON lines for all 5 CLIs + Mock.
// Why the last vendor line fed could not be read at all (row 2.18). v1's Rpc.read (drivers/rpc/nexus_rpc/driver.py)
// fails the turn on such a line; DriverSessionManager does the same (handle_oversized_lines).
enum class VendorLineFault { None, NotJson, NotObject, TooManyValues };

class HarnessAdapter {
public:
    explicit HarnessAdapter(Harness harness);

    Harness harness() const { return harness_; }
    void set_image_scope(CodexImageScope scope);

    // Encodes control / turn JSON lines sent to the child CLI's stdin.
    std::string encode_initialize(std::uint64_t req_id, std::string_view startup_context = {}) const;
    std::string encode_initialized() const;
    // Muse's command ids carry the time: the manager's clock, before a line is encoded.
    void set_command_clock(std::uint64_t now_ms) {
        if (now_ms != 0) muse_clock_ms_ = now_ms;
    }

    // The admin AI's shell guards (hook_calls.h): with set_guard_hooks, Claude's initialize registers nexus's
    // PreToolUse callback. feed_vendor_line takes each hook_callback naming it, whatever was registered, before any
    // other reading of the line; the session manager takes them to be judged.
    void set_guard_hooks(GuardHooks hooks) { guard_hooks_ = hooks; }
    GuardHooks guard_hooks() const { return guard_hooks_; }
    std::vector<HookCall> take_hook_calls() { return std::exchange(hook_calls_, {}); }
    // Claude's init message's claude_code_version: nothing before the message, "" when it did not say.
    const std::optional<std::string>& claude_init_version() const { return claude_init_version_; }
    std::string encode_session_open(std::uint64_t req_id, std::string_view cwd,
                                    std::string_view resume_id, bool include_mcp,
                                    std::string_view model = {}, std::string_view effort = {},
                                    const grok_batch::McpCommand* project_tools = nullptr) const;
    std::string encode_turn_start(std::uint64_t req_id, std::uint64_t turn, std::string_view vendor_sid,
                                  std::string_view prompt, std::string_view model = {},
                                  std::string_view effort = {}) const;
    // The pictures of a prompt or a steer, read and fitted already: what is encoded from now on and holds `prompt` is
    // given them. With images_first they are read by the manager alone, never while a line is encoded.
    void set_prompt_images(std::string prompt, std::shared_ptr<const PromptImages> images);
    void set_images_first(bool v) { images_first_ = v; }
    const std::string& image_cwd() const { return image_scope_.cwd; }
    // Why each pasted picture of this prompt is not given as one: the person is told too.
    std::vector<std::string> images_refused(std::string_view text) const;
    // An ACP harness says so as it starts; one that was started by the server before this one said it to that one.
    bool takes_images() const { return acp_takes_images_.value_or(true); }
    std::string encode_steer(std::uint64_t req_id, std::uint64_t turn, std::uint64_t steer_id,
                             std::string_view vendor_sid, std::string_view text);
    std::string encode_stop(std::uint64_t req_id, std::uint64_t turn, std::string_view vendor_sid) const;
    // The open turn is being stopped: Claude's next result ends it, whatever was written into it.
    void note_stop(std::uint64_t turn) { claude_stopping_turn_ = turn; }
    // Codex and Muse: asks the models they offer, from `cursor` on (empty: the first page); empty for the others, which
    // name them in another answer.
    std::string encode_model_list(std::uint64_t req_id, const std::string& cursor) const;
    // Codex: asks the goal its thread holds. The id carries the goal's revision, so an answer that a later notification
    // has overtaken is known for old.
    std::string encode_goal_query() const;
    // Codex: "/goal <objective>" or "/goal clear" as its thread's request, whose answer is read as the query's is. Empty
    // for anything else.
    // Each has an id of its own, which the Goal that answers it names.
    std::string encode_goal_command(std::string_view command);
    const std::string& last_goal_request() const { return goal_request_; }
    // Codex's account/read with refreshToken false (v1 backends.py:1736), the step of its boot between initialize and
    // the thread (sessions.cpp advance_codex_boot; its answer is read by codex_account_answer, login_words.h).
    std::string encode_account_read(std::uint64_t req_id) const;
    // The account check this driver has not answered yet (Muse, Grok), by its id; 0 for none.
    std::uint64_t open_account_check() const;
    // The check was never answered (sessions.cpp, its deadline): the turn's failure, as a failed check is.
    proto::Error account_check_unanswered(std::optional<std::uint64_t> turn);
    // Whether a check failed since the last call: its driver is ended (sign_in.cpp end_unchecked_driver).
    bool take_account_check_failed() { return std::exchange(account_check_failed_, false); }
    // Whether a check has failed, unconsumed: a turn-less error with a turn open is that turn's failure.
    bool account_check_failed() const { return account_check_failed_; }
    // Codex says it could not load nexus's own tools (v1 drivers/rpc/nexus_rpc/driver.py Rpc.read): the Error for it, of the
    // turn if one is open. False: the line says nothing of the kind. Another server's failure, and once the AI's thread is
    // known a sub-agent's, are none.
    bool take_codex_tools_failure(const JsonValue& doc, std::uint64_t active_turn, std::vector<proto::DriverMessage>& events_out);
    // Whether they failed: this driver has no nexus tools and is ended.
    bool tools_failed() const { return tools_failed_; }
    bool take_tools_failed() { return std::exchange(tools_failed_, false); }

    inline static constexpr std::uint64_t kAntigravityIdleSettleMs = 250;

    // Row 2.3: whether a notification read while an ACP load is unanswered is the conversation's replay, and so is
    // dropped: every one is, on Grok and Antigravity, but Grok's _x.ai/models/update (v1 backends.py capture_replay,
    // 2197-2202). False for every other harness.
    static bool is_load_replay(Harness h, std::string_view method);

    // Decodes one native line from stdout into zero or more DriverMessages.
    Status feed_vendor_line(std::string_view line, std::uint64_t active_turn,
                            std::vector<proto::DriverMessage>& events_out,
                            std::uint64_t now_ms = 0, bool predates_prompt = false, bool stopped_children = false);
    // Codex thread/start and thread/resume: a non-empty thread.name, once this thread is the session's.
    void take_codex_thread_name(const JsonValue& thread, std::vector<proto::DriverMessage>& events_out);
    // Codex thread/name/updated for vendor_sid_. Empty clears. Another thread says nothing.
    void take_codex_name_line(std::string_view method, const JsonValue* params,
                              std::vector<proto::DriverMessage>& events_out);
    // Muse session/nameChanged for vendor_sid_. Empty clears. Another session says nothing.
    void take_muse_name_line(std::string_view method, const JsonValue* params,
                             std::vector<proto::DriverMessage>& events_out);
    // Grok and Antigravity session/update session_info_update for vendor_sid_, when title is present.
    // Empty clears. Another session says nothing.
    void take_acp_title_line(std::string_view method, const JsonValue* params,
                             std::vector<proto::DriverMessage>& events_out);
    // After feed_vendor_line: None unless that line of a vendor harness (never the mock's nexus protocol) was not
    // JSON, not a JSON object, or past proto::kMaxVendorLineValues. Any other refusal leaves it None.
    VendorLineFault last_line_fault() const { return last_line_fault_; }

    // Requests the harness sends mid-turn and waits on (swap row 2.4, agent_requests.h): feed_vendor_line answers
    // each as it reads it. The answers wait here, in order, for the session manager to write to the harness's stdin;
    // the log lines that go with them, for the server's log. A permission or approval is allowed only for a tool in
    // served_tools (none until set) and a Claude can_use_tool only with claude_permission_bypass.
    void set_served_tools(std::set<std::string> tools) { served_tools_ = std::move(tools); }
    const std::set<std::string>& served_tools() const { return served_tools_; }
    // Where the names come from instead, asked at each request: what the session's own endpoint serves then.
    void set_served_tools_lookup(std::function<std::set<std::string>()> fn) { served_tools_lookup_ = std::move(fn); }
    void set_claude_permission_bypass(bool v) { claude_permission_bypass_ = v; }
    bool has_agent_replies() const { return !agent_replies_.empty() || !agent_request_log_.empty(); }
    std::vector<std::string> take_agent_replies() { return std::exchange(agent_replies_, {}); }
    std::vector<std::string> take_agent_request_log() { return std::exchange(agent_request_log_, {}); }
    // Muse's connection to the nexus tools (tool_link.h).
    ToolLink& tool_link() { return tool_link_; }
    const ToolLink& tool_link() const { return tool_link_; }
    // The clock, each poll: Muse's approval sweep when it is due (agent_requests::MuseApprovals::tick).
    void tick_agent_requests(std::uint64_t now_ms);
    const agent_requests::MuseApprovals& muse_approvals() const { return muse_approvals_; }
    // For the trace walk only: a ledger of another capacity, or with a fault in it.
    void set_muse_approvals(agent_requests::MuseApprovals m) { muse_approvals_ = std::move(m); }

    // R249 / R250: Turn & foreground-generation lifecycle for Antigravity ACP turns and steers.
    // What begin_turn_context changes, so a turn that fails to open can be rolled back (defined below the class).
    struct TurnContextSnapshot;

    TurnContextSnapshot snapshot_turn_context() const;
    void restore_turn_context(const TurnContextSnapshot& snap);
    // Puts back what a turn's end (set_turn_active(false), take_untaken_steers) changed, from a snapshot taken before
    // it, when that end could not be stored (row 3.8, DRV-4). Unlike restore_turn_context it keeps the turn's other
    // records (child agents, MCP calls); the parent tool calls set_turn_active(false) cleared stay cleared.
    void undo_turn_end(const TurnContextSnapshot& snap);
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
    // Codex, Grok and Muse (harness_own_turn.cpp): the turn's end waits, unsaid, for the answers to the steers written
    // into it, as v1's Turn.steered_end does (drivers/rpc/nexus_rpc/driver.py:1098-1141), so that one the harness
    // refuses because the turn is over is given back with that end and touches no later turn. A harness that answers
    // none for kClaudeSteerAckTimeoutMs has taken none (check_claude_steer_timeout).
    bool end_waits() const { return !held_end_.empty(); }
    void check_claude_steer_timeout(std::uint64_t active_turn, std::uint64_t now_ms,
                                    std::vector<proto::DriverMessage>& events_out);
    // A steer written into the turn and not taken in by the harness, given back at the turn's end with whose words it
    // is (the person's, or another AI's message), so the session can give back only what a stop keeps (row 2.10).
    struct UntakenSteer {
        std::string text;
        bool person = true;
        std::uint64_t steer_id = 0;
    };
    std::vector<UntakenSteer> take_untaken_steers();
    // Each poll with a turn open: a refusal kept back for Grok's billing (grok_billing.cpp) is told at the latest now.
    static constexpr std::uint64_t kGrokBillingWaitMs = 5000;  // v1 RESET_QUERY_SECONDS
    bool grok_refusal_waits() const { return grok_refusal_.has_value(); }
    bool grok_billing_asked() const { return !grok_billing_id_.empty(); }
    void check_grok_refusal(std::uint64_t active_turn, std::uint64_t now_ms, bool last,
                            std::vector<proto::DriverMessage>& events_out);
    // The turn just failed while the harness still runs something for it (its prompt's answer never came): this process
    // is done, as v1 ends its host after a failed turn, and what waits goes to a fresh one.
    bool take_host_spent() { return std::exchange(host_spent_, false); }
    // Every steer written into the turn and not yet taken in is untaken from now on (the turn failed or the driver is
    // going): it joins what take_untaken_steers gives back.
    void withdraw_untaken_steers();
    // Claude begins a turn of its own to hand over what its background agents and shells finished (v1
    // drivers/claude/src/driver.ts:1716-1730, take() :2119-2133). That turn is the wake's: the adapter says Wake at its
    // first line and holds its lines; the manager adopts it (opens the wake turn and writes nothing to Claude) and
    // replays them, or drops it and quells the rest of that turn (v1's `quelled`).
    //
    // Codex begins one to go on with its goal, Muse one to give the AI its sub-agents' results (v1 codex_idle and
    // muse_idle, backends.py:2042-2064 and 3029-3058), Grok one for the same (grok_own_turn.cpp): the same rule, through
    // the same fields (claude_own_*). Codex's and Muse's lines are read by take_own_turn_line. A prompt of nexus's that
    // crosses one waits for its end, as v1's muse_prompt; but on Codex it goes at once, for turn/start joins the turn that
    // runs. For these three adopts_own_turn is true only while such a turn waits: any other wake's prompt is written.
    bool adopts_own_turn() const { return harness_ == Harness::Claude || !claude_own_turn_lines_.empty(); }
    // Codex, Muse, Grok: what such a turn has said is kept for the next turn of nexus's when the wake itself is not taken (v1
    // keeps turn.adopt); only a stop drops it. Claude's is dropped (v1's quelled).
    bool keeps_own_turn_untaken() const {
        return harness_ == Harness::Codex || harness_ == Harness::Muse || harness_ == Harness::Grok;
    }
    std::vector<std::string> take_own_turn_lines();
    const std::vector<std::string>& held_own_turn_lines() const { return claude_own_turn_lines_; }
    const std::set<std::string>& stopped_result_ids() const { return stopped_result_ids_; }
    void stop_child_results(std::uint64_t open_turn);
    void quell_own_turn();
    // The lines taken for a turn that then did not open are dropped; running: the last own turn among them goes on.
    void drop_taken_own_turn(bool running);
    // The open turn's prompt must not reach Claude yet: a turn of Claude's own runs, and what is written into it is
    // folded into it (v1 begins a send only at that turn's result, driver.ts:1966, 2462-2475).
    bool prompt_waits() const { return claude_prompt_waits_; }
    // The person stopped the open turn before its prompt was written: Claude's own turn is all that runs, and its
    // result ends the open turn (v1 driver.ts:2462, t.stopping).
    void own_turn_ends_open_turn();
    // Claude is in a turn of its own (held, dropped, or going ahead of nexus's prompt): a stop interrupts it.
    bool own_turn_running() const {
        return claude_own_turn_quelled_ || claude_own_ends_ > 0 ||
               (!claude_own_turn_lines_.empty() && !claude_own_result_held_);
    }
    // Work of the harness's own with no nexus turn open, which an upgrade must not cut: an own turn, or a background
    // result Claude has queued and will begin a turn for (v1 driver.ts syncBusy, :1115-1125). A result it never begins one
    // for stops counting after kHandOverMs. One that has ended and waits for the credits' reset is no work.
    static inline constexpr std::uint64_t kHandOverMs = 60'000;
    bool harness_busy(std::uint64_t now_ms) const {
        return own_turn_running() ||
               (claude_hand_over_ms_ && now_ms < *claude_hand_over_ms_ + kHandOverMs);
    }
    // A settings restart also waits for a completed own turn whose words are still held.
    bool settings_restart_waits(std::uint64_t now_ms) const {
        return harness_busy(now_ms) || !claude_own_turn_lines_.empty();
    }
    // A prompt of nexus's that crossed Claude's own turn: what that turn said so far, for the turn just opened. Claude
    // ends its own turn first, inside the open one, then runs the prompt (v1 driver.ts:1693-1720, 2462-2475).
    std::vector<std::string> take_crossed_lines();
    // The same for a turn that is open already and whose prompt is about to be written (muse_host.cpp).
    std::vector<std::string> cross_own_turns() {
        begin_past_own_turns();
        return take_crossed_lines();
    }
    bool handoff_pending() const;
    bool prompt_generating() const { return prompt_generating_; }
    bool can_dispatch_queued_steer(std::uint64_t now_ms, std::uint64_t open_turn);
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
    // Steers written into the open turn that the harness has not yet taken in (v1 Supervisor::held / driver.py running()).
    std::vector<std::uint64_t> untaken_steers() const;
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

    // The tool calls the AI's own turn is in, not a sub-agent's, by the harness's id: every one of Claude's, and Codex's of MCP
    // tools. Nothing for the other harnesses.
    bool own_call(std::string_view id) const { return own_calls_.find(id) != own_calls_.end(); }
    bool in_own_call() const { return !own_calls_.empty(); }

    void set_agent_parent_context(AgentParentContext ctx);
    void set_parent_model_effort(std::string model, std::string effort);
    // The ACP session's listed model/effort options, for /model (session_settings.cpp): the configId v1's acp_select
    // sends (drivers/rpc/nexus_rpc/backends.py:2342-2365), what it lists, and what the session runs now. None when the
    // harness never listed that option.
    struct AcpOption {
        std::string id;
        std::vector<std::string> offered;
        std::string current;
    };
    std::optional<AcpOption> acp_model_option() const;
    std::optional<AcpOption> acp_effort_option() const;
    // session/set_config_option and v1's no-model-option fallback session/set_model (backends.py:2350).
    std::string encode_acp_set_config(std::uint64_t req_id, std::string_view vendor_sid, std::string_view config_id,
                                       std::string_view value) const;
    std::string encode_acp_set_model(std::uint64_t req_id, std::string_view vendor_sid,
                                      std::string_view model) const;
    // What the live ACP session last listed (retained from its answers, above): what a set_config_option answer
    // reports back (session_settings.cpp).
    void apply_acp_config_options(const JsonValue& configs_arr);
    void apply_catalog_for_agents(const HarnessCatalog& cat);
    void park_antigravity_turn(std::vector<proto::DriverMessage>* events_out = nullptr);

    // Grok: the session a driver loads, whose answer to session/load does not name it (v1 backends.py:2256).
    void bind_loaded_session(const std::string& id);
    void bind_codex_thread(const std::string& id);
    std::string vendor_session_id() const { return vendor_sid_; }
    std::string effective_parent_model() const;
    std::string effective_parent_effort() const;
    std::size_t active_child_count() const { return active_children_.size(); }
    // tool_use_id entries for counted Claude tasks. Uncounted foreground bash is absent.
    std::size_t claude_tool_task_count() const { return claude_tool_to_task_.size(); }
    // The edits of scripts (*.star) that the harness's own tools have done since the last call: Claude's Edit, MultiEdit and
    // Write, each at its result, and none that failed.
    std::vector<FileEdit> take_file_edits() { return std::exchange(file_edits_, {}); }
    std::size_t claude_bg_tool_use_count() const { return claude_bg_tool_uses_.size(); }
    std::vector<std::string> active_child_labels() const;
    std::vector<std::pair<std::string, std::string>> active_child_runs() const;
    // Every child the adapter counts, in order, a stalled one among them (active_child_labels leaves those out).
    std::vector<std::string> active_child_ids() const;

    // Muse's spawn calls (muse_spawns.h, models/MuseSpawns.tla): a child a failed spawn plainly made is stalled, no
    // running child; the stuck line this host owes the AI, which the session manager says into a turn it has open.
    const MuseSpawns& muse_spawns() const { return muse_spawns_; }
    void set_muse_spawn_faults(MuseSpawns::Faults faults) { muse_spawns_ = MuseSpawns(faults); }
    // It may go now: owed, Muse has answered the open turn with its id, and this turn was not asked already (v1 tries
    // once a turn: muse_slots, muse_owed).
    bool muse_stuck_ready() const {
        return muse_spawns_.stuck() == MuseSpawns::Stuck::Owed && !muse_stuck_tried_ && !muse_reply_turn_id_.empty();
    }
    bool muse_stuck_tried() const { return muse_stuck_tried_; }
    // The steer just encoded and written carried the line: Muse's answer to it says whether the turn took it
    // (feed_vendor_line). A refusal is no failure of any turn.
    void muse_stuck_sent();

private:
    // harness_own_turn.cpp
    bool take_call_answer(const JsonValue& doc);
    void take_turn_start_answer(const JsonValue& doc, std::uint64_t active_turn);
    bool take_own_turn_line(std::string_view method, const JsonValue& params, std::string_view line,
                            std::uint64_t active_turn, std::vector<proto::DriverMessage>& events_out);
    bool take_codex_agent_line(std::string_view method, const JsonValue& params, std::uint64_t active_turn,
                               std::vector<proto::DriverMessage>& events_out);
    const std::string& muse_interrupt_turn_id() const;
    void retask_muse_child(const JsonValue& item);
    void note_muse_result(std::uint64_t active_turn, const JsonValue& item);
    void close_harness_turn(const std::string& id);
    std::size_t steers_unanswered() const { return steer_texts_.size() + (codex_joining_ ? 1u : 0u); }
    void settle_turn_end(std::uint64_t active_turn, std::vector<proto::DriverMessage>& events_out, std::uint64_t now_ms);
    void wake_at_rest(std::vector<proto::DriverMessage>& events_out) const;
    std::string with_codex_results(std::string_view prompt) const;
    void begin_past_own_turns();

    VendorLineFault last_line_fault_ = VendorLineFault::None;
    Status read_vendor_line(std::string_view line, std::uint64_t active_turn,
                            std::vector<proto::DriverMessage>& events_out, std::uint64_t now_ms,
                            bool predates_prompt, bool stopped_children);
    // grok_own_turn.cpp. True: the line is the own turn's (or the queue's news) and nothing else reads it.
    bool grok_own_line(std::string_view line, std::string_view method, const JsonValue& params,
                       std::uint64_t active_turn, std::vector<proto::DriverMessage>& events_out);
    void end_grok_own_turn(const JsonValue& update, std::uint64_t active_turn,
                           std::vector<proto::DriverMessage>& events_out);
    void grok_wake_after_turn(std::uint64_t active_turn, std::vector<proto::DriverMessage>& events_out);
    void note_grok_finished(const JsonValue& update, const std::string& child, bool idle);
    proto::Wake take_grok_wake();
    std::shared_ptr<const PromptImages> images_for(std::string_view text) const;
    std::string text_with_images(std::string_view text, std::shared_ptr<const PromptImages>& given) const;
    void set_claude_content(JsonValue::Object& message, std::string_view text) const;
    // codex_results: what Codex's sub-agents answered goes ahead of the text (with_codex_results).
    JsonValue::Array prompt_parts(std::string_view text, bool codex_results = false) const;
    // The token counts of an ACP prompt (v1 acp_usage): the cached input is taken out of the input.
    static bool acp_prompt_usage(const JsonValue& usage, proto::Usage& out);
    struct AgyManageOp {
        std::string action;
        std::vector<std::string> conversation_ids;
    };
    struct AgyInvokeMeta {
        std::string role;
        std::string model;
        std::string type_name;
    };

    // A request the harness waits on, or an answer to nexus's own approval/decide: answered or taken, and true.
    bool answer_agent_request(const JsonValue& doc, std::uint64_t now_ms);
    agent_requests::Context agent_request_context(std::uint64_t now_ms);
    void keep_agent_answer(agent_requests::Answer& ans);
    bool muse_stuck_answer(const JsonValue& doc);
    std::size_t live_children() const;
    proto::ChildAgents make_child_agents_msg(bool wake_required = false) const;
    void record_child_start(const std::string& id, std::string_view label,
                            std::string_view model = {}, std::string_view effort = {});
    bool record_child_end(const std::string& id);
    // Each active Claude child's {model, effort} again from claude_runs_; true when one changed.
    bool refresh_claude_child_runs();
    void clear_antigravity_turn_children(std::vector<proto::DriverMessage>* events_out);
    // grok_billing.cpp. The billing's answer settles the refusal that waited for it: that is the prompt's answer.
    static bool is_grok_billing_id(const JsonValue& doc);
    void ask_grok_billing();
    bool grok_billing_answered(const JsonValue& doc, std::vector<proto::DriverMessage>& events_out);
    // The included credits are used up: when they come back, and whether the account is out with them.
    struct GrokUsedUp {
        std::optional<std::uint64_t> resets_at;
        bool account_out = false;
    };
    static std::optional<GrokUsedUp> read_grok_billing(const JsonValue& billing,
                                                       std::vector<proto::DriverMessage>& events_out);
    // True: the refusal waits for the billing's answer. False: it is told now.
    bool hold_grok_refusal(proto::Error& refusal, const JsonValue* answer, std::uint64_t now_ms);
    void settle_grok_refusal(const std::optional<GrokUsedUp>& up, std::vector<proto::DriverMessage>& events_out);
    // Shows what Antigravity said, or fails the turn on it (agy_reply.h); true when it failed.
    bool take_agy_said(AgyReply::Said said, std::uint64_t active_turn, std::vector<proto::DriverMessage>& events_out);
    // A step or the prompt ends: what is kept back is shown or fails the turn, and the text block ends.
    bool end_agy_step(std::uint64_t active_turn, std::uint64_t now_ms, std::vector<proto::DriverMessage>& events_out);
    void note_claude_compaction(const JsonValue& doc, std::string_view subtype,
                                std::vector<proto::DriverMessage>& events_out);
    void emit_codex_item(const JsonValue& item, std::uint64_t active_turn,
                         std::vector<proto::DriverMessage>& events_out);
    // The last name this adapter said. A repeat of the same collapsed text says nothing.
    void say_harness_name(std::string text, std::vector<proto::DriverMessage>& events_out);
    void emit_codex_image(const JsonValue& item, std::uint64_t active_turn,
                          std::vector<proto::DriverMessage>& events_out);

    std::string default_effort_for_model(std::string_view model) const;
    std::string muse_default_effort(std::string_view model) const;
    std::string agy_tier_model(std::string_view spec) const;
    std::string agy_tier_effort(std::string_view model, std::string_view spec) const;
    std::pair<std::string, std::string> resolve_agy_spawn(std::string_view req_model,
                                                          std::string_view type_name) const;
    bool refresh_agy_transcript_run(const std::string& cid);
    std::pair<std::string, std::string> resolve_muse_run(
        const JsonValue& item, const std::pair<std::string, std::string>& prev) const;

    Harness harness_;
    std::string vendor_sid_;
    std::optional<std::string> harness_name_said_;
    // The requests whose refusal can mean a lost login (login_words.h), by id, until they are answered. Written by
    // encode_session_open, which is const because the encoders are; read and cleared by feed_vendor_line.
    mutable std::map<std::uint64_t, std::string> login_requests_;
    // The account checks, the adapter's own requests (row 2.5 part 3): Muse's account/read
    // after initialize's answer, then usage/refresh (v1 muse_account.py:444-457); Grok's _x.ai/billing after the
    // session's answer (v1 backends.py:2252-2253). By id: the request this adapter waits on and the step it is
    // (initialize, session/new and session/load are written by encode_initialize and encode_session_open, which are
    // const). The adapter's own requests take ids from kAccountCheckFirstId up, a range the session manager's ids
    // (1 up, one per request of one driver) never reach, so neither answer is taken for the other's.
    static constexpr std::uint64_t kAccountCheckFirstId = std::uint64_t{1} << 40;
    mutable std::map<std::uint64_t, std::string> account_checks_;
    std::uint64_t next_account_check_id_ = kAccountCheckFirstId;
    bool account_check_failed_ = false;
    bool tools_failed_ = false;
    std::string goal_request_;
    std::uint64_t goal_requests_ = 0;
    void send_account_check(std::string_view method);
    bool account_check_answered(const JsonValue& doc, std::uint64_t active_turn,
                                std::vector<proto::DriverMessage>& events_out);
    bool compacting_ = false;           // the harness said it began compacting and has not said it ended
    bool compact_boundary_ = false;     // Claude: its compact_boundary came while it ran
    bool codex_thread_bound_ = false;
    // Row 2.3: the request that opened this process's session (ACP session/new or session/load, Muse session/start)
    // until it is answered, and the id it loaded ("" for a new one). encode_session_open records them; its answer
    // binds the session id (an ACP load answers with none: the id loaded is the session's, as v1 backends.py:2256);
    // and while an ACP load is unanswered, what the harness sends is the conversation's replay and is dropped (v1
    // backends.py:2195-2202). Codex's open is answered to the driver manager (advance_codex_boot), so it is not kept.
    mutable std::uint64_t open_req_id_ = 0;
    mutable std::string open_loaded_id_;
    // Set once an open is recorded: from then on only that open's answer binds the session id (v1 binds it from
    // the open's answer alone), never a later reply that happens to carry a sessionId.
    mutable bool open_recorded_ = false;
    std::map<std::string, std::string> active_children_; // call/session id -> sanitized label
    std::map<std::string, std::pair<std::string, std::string>> child_runs_; // id -> {model, effort}
    std::vector<std::string> child_order_;
    std::map<std::string, std::string> grok_child_parents_; // active child -> reporting session
    std::set<std::string> stopped_result_ids_; // Muse item ids or Grok child ids from a committed stop
    std::set<std::string> stopped_muse_parent_ids_;
    std::set<std::string> grok_pending_results_; // completed children whose own prompts have not begun
    std::optional<bool> acp_takes_images_;                   // as initialize's answer said
    std::string image_prompt_;                               // whose pictures images_ are
    std::shared_ptr<const PromptImages> images_;
    bool images_first_ = false;
    std::set<std::string> grok_woken_children_;              // children whose result a wake has told, once a host
    std::vector<std::string> grok_wake_results_;             // "<child>: <result>" for the wake to come, kWakeMaxLines
    std::size_t grok_wake_count_ = 0;                        // and how many there were
    std::set<std::string> grok_own_ids_;                     // Grok's own prompts begun, until each one's end is read
    bool grok_wake_said_ = false;                            // the held own turn's wake went to the manager
    std::string grok_billing_id_;                            // the billing question not answered yet
    std::uint64_t grok_billing_seq_ = 0;
    std::optional<proto::Error> grok_refusal_;               // the refusal that waits for the answer
    std::uint64_t grok_refused_ms_ = 0;
    std::optional<GrokUsedUp> grok_used_up_;                 // the last billing answer, until its reset time passes
    std::optional<proto::Error> grok_completion_refusal_;    // a limit prompt_complete told, for the prompt's answer
    mutable bool grok_stop_said_ = false;                    // the open turn was told to stop (encode_stop)
    bool host_spent_ = false;
    std::string agy_end_;       // Antigravity's prompt has ended, by this stopReason; the turn's steers still run
    AgyReply agy_reply_;
    std::map<std::string, std::string> claude_task_run_id_;  // active Claude task_id -> run_id
    std::map<std::string, std::string> claude_foreground_;   // foreground local_bash task_id -> run_id
    std::set<std::string> claude_background_;                // non-nested background Claude task_ids
    std::set<std::string> claude_commands_;                  // shell/Monitor Claude task_ids
    std::vector<std::string> claude_finished_;               // "<label>: <summary>" of each finished background task
    bool claude_finished_stopped_ = false; // only cancelled children contributed to the pending handoff
    std::uint32_t claude_finished_commands_ = 0;             // how many of those are shells or Monitors
    std::vector<std::string> claude_own_turn_lines_;         // Claude's own turn, held until the manager adopts it
    bool claude_had_turn_ = false;                           // nexus has opened a turn on this Claude
    bool claude_own_turn_quelled_ = false;                   // the own turn the manager dropped, until its result
    bool claude_quelled_ends_turn_ = false;                  // and its result ends the open turn, which was stopped
    bool claude_own_result_held_ = false;                    // the last held own turn has ended (its result is held)
    std::uint32_t claude_own_results_held_ = 0;              // how many results the held lines have
    std::uint32_t claude_own_ends_ = 0;                      // own turns that end inside the open turn, before its own
    bool claude_prompt_waits_ = false;                       // one of them runs: the open turn's prompt is not written
    std::uint64_t claude_fed_ms_ = 0;                        // when Claude last said something
    std::vector<std::string> claude_crossed_lines_;          // what it said before that turn opened
    // A background result Claude has queued and not yet taken in with a request, since when (v1 driver.ts `queued`): at
    // rest, a turn of its own is to come for it. Counted from the end of the turn it ended in.
    std::optional<std::uint64_t> claude_hand_over_ms_;
    bool claude_requested_ = false;                          // Claude has begun a request since its last result
    std::map<std::string, FileEdit> claude_edits_;           // of the game's scripts, by tool_use_id, until its result
    std::vector<FileEdit> file_edits_;                       // done, not taken yet
    std::set<std::string> claude_bg_tool_uses_;              // pending background launch tool_use_ids
    std::map<std::string, std::string> claude_fg_tool_to_task_; // foreground Agent tool_use_id -> task_id
    ClaudeChildRuns claude_runs_;                            // each Claude child's model, effort and label
    // Every task_started tool_use_id, including background. parent_tool_use_id on a
    // sub-agent message is the tool id; the child key is the task id after task_started.
    std::map<std::string, std::string> claude_tool_to_task_;
    // Model learned from a sub-agent message, keyed by tool id, even before a child matches.
    std::map<std::string, std::string> claude_tool_models_;
    std::deque<std::string> claude_tool_model_order_; // oldest insertion first, v1 Map order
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
    std::string claude_model_;    // the model of Claude's own last message, whose window its result tells
    std::map<std::string, std::uint64_t> claude_windows_;  // each model's context size, as the results so far told it
    // `model` answers now: its context's size, when a result has told it before (v1 driver.ts applyPrimaryModel).
    std::optional<std::uint64_t> claude_answers_as(const std::optional<std::string>& model);
    std::string session_effort_;
    // The configIds the live ACP session last listed for model and effort (v1 selects with the listed id).
    std::string acp_model_id_;
    std::string acp_effort_id_;
    std::vector<std::string> offered_models_;
    std::map<std::string, std::vector<std::string>> model_efforts_;
    std::map<std::string, std::string> default_efforts_;
    // The room's staged per-model/per-effort agent types (v1 worker_types, wall_spec.h muse_typed_role_models): a
    // typed child's (model, effort) when Muse reports neither, instead of the parent's.
    std::map<std::string, std::pair<std::string, std::string>> muse_role_models_;
    std::string account_home_;
    std::string brain_dir_;
    std::map<std::string, std::string> active_mcp_calls_;
    std::uint64_t reply_turn_ = 0;
    std::string claude_message_id_;
    std::set<std::string> claude_reported_messages_;
    std::string codex_turn_id_;
    std::string codex_reply_turn_id_;
    std::string codex_last_closed_id_;
    std::string muse_turn_id_;
    std::string muse_closed_turn_id_;
    // The turn id the turn/start answer gave (v1 backends.py muse_prompt: tid = result["turnId"]): only that turn's
    // completed agentMessage is reply text. Empty until the answer, and again from turn/completed.
    std::string muse_reply_turn_id_;
    // Completed agentMessages (turn id, text) read before the turn/start answer named the turn.
    std::vector<std::pair<std::string, std::string>> muse_early_replies_;
    std::uint64_t muse_clock_ms_ = 0;                 // the open turn's start, for a steer's commandId
    std::uint64_t muse_last_steer_req_ = 0;           // the last turn/steer encoded
    std::optional<std::uint64_t> muse_stuck_req_;     // the stuck line's turn/steer, until it is answered
    bool muse_stuck_tried_ = false;                   // the open turn was asked to take the stuck line
    std::optional<std::uint64_t> muse_retry_status_;
    std::set<std::string> muse_open_items_;
    MuseSpawns muse_spawns_;
    std::optional<proto::Error> codex_error_notice_;
    // The latest reset time of the windows used up in Codex's last rate-limit snapshot (v1 drivers/rpc/nexus_rpc/
    // backends.py:698-711 codex_quota): what a usage limit then says of when the credits come back.
    std::optional<std::uint64_t> codex_used_resets_at_;
    // A window Claude rejected in the open turn (v1 drivers/claude/src/driver.ts:2263-2286): a limit only if the turn
    // then fails, which it then names (2508-2529); a turn that ends well after it had none.
    struct ClaudeRejected {
        std::uint64_t turn = 0;
        proto::ErrorCode code = proto::ErrorCode::UsageLimit;
        std::optional<std::uint64_t> resets_at;
    };
    std::optional<ClaudeRejected> claude_rejected_;
    std::optional<ClaudeRejected> claude_limit_said_;   // by the words of its error message
    std::map<std::string, std::string> codex_text_;
    bool in_text_block_ = false;
    bool turn_active_ = false;

    // R249 / R250 Antigravity turn & steer FIFO state:
    std::uint64_t p0_req_id_ = 0;
    std::uint64_t agy_last_prompt_end_ = 0;
    // Row 2.10: the ids of steer calls written and not yet answered (numeric JSON-RPC ids). An answer to one is that
    // steer's, not the turn's; an answer whose id is neither one of these nor the turn's own prompt is a stray (v1
    // drivers/rpc/nexus_rpc/driver.py:472-503 and :539-540).
    std::map<std::uint64_t, std::uint64_t> steer_calls_;  // call id -> steer id
    // Each steer written and not yet settled, whose words it is with it: one the harness refuses is given back, never lost
    // (v1 driver.py:472-503, "it stays, for the next turn").
    std::map<std::uint64_t, UntakenSteer> steer_texts_;
    std::vector<UntakenSteer> refused_untaken_;
    // Stops written and not yet answered: an answer to one says nothing of the turn.
    mutable std::set<std::uint64_t> stop_calls_;
    // The turn's end, kept until the steers written into it are answered (end_waits), and since when.
    std::vector<proto::DriverMessage> held_end_;
    std::string held_end_id_;
    std::uint64_t held_end_since_ms_ = 0;
    bool stray_answer_ = false;  // the line being read answers a call nexus never made: the end it brings waits for nothing
    // Codex's and Muse's own turns: the one that runs or was last seen, and those whose lines wait to be read again.
    std::string own_turn_id_;
    std::set<std::string> own_turn_ids_;
    bool own_turn_taken_ = false;  // its lines were taken to adopt it: the turn that opens writes no prompt
    // Codex: the prompt was written while a turn of Codex's own ran; its answer names the turn that took it.
    bool codex_joining_ = false;
    CodexAgents codex_agents_;
    std::uint64_t codex_stopped_turn_ = 0;
    // Muse: the results of sub-agents that ended with no turn open, by item, for the wake's words.
    std::vector<std::pair<std::string, std::string>> muse_results_;
    std::set<std::string> muse_seen_result_ids_;
    std::map<std::string, std::string> muse_child_items_; // provider subagent ID -> child item ID
    std::map<std::string, std::string> muse_retask_parents_; // child item ID -> new parent turn
    std::set<std::string> muse_retask_calls_;
    void give_back_refused(std::uint64_t steer_id);
    bool ahead_ = false;
    bool turn_is_wake_or_peer_ = false;
    bool tools_used_ = false;
    bool had_person_steer_ = false;
    bool has_pending_steers_ = false;
    bool prompt_generating_ = false;
    bool saw_prompt_reply_ = false;
    std::uint64_t last_reply_ms_ = 0;
    std::set<std::string> parent_tools_;
    void note_own_calls(const JsonValue& doc);
    std::set<std::string, std::less<>> own_calls_;
    struct ClaudeSteer {
        std::uint64_t steer_id = 0;
        std::string uuid;
        std::string text;
        bool taken = false;
    };
    std::vector<ClaudeSteer> claude_steers_;
    bool claude_awaiting_steer_ack_ = false;
    std::uint64_t claude_stopping_turn_ = 0;
    std::uint64_t claude_boundary_result_ms_ = 0;
    std::vector<ClaudeSteer> claude_untaken_steers_;
    std::set<std::uint64_t> in_flight_steers_;
    std::vector<std::uint64_t> delivered_steers_;
    std::set<std::uint64_t> refused_steers_;
    std::set<std::uint64_t> person_steers_;
    bool ignore_manage_subagents_kill_ = false;
    bool unbounded_queue_steers_ = false;
    bool concurrent_steer_sent_ = false;

    bool take_codex_goal_answer(const JsonValue& doc, std::vector<proto::DriverMessage>& events_out);
    void report_codex_goal(std::vector<proto::DriverMessage>& events_out) const;
    CodexGoalTracker goal_;
    CodexImageScope image_scope_;
    CodexTurnImages codex_images_;

    // The admin AI's shell guards (hook_calls.h).
    GuardHooks guard_hooks_ = GuardHooks::None;
    std::optional<std::string> claude_init_version_;
    std::vector<HookCall> hook_calls_;
    // Requests from the harness (swap row 2.4).
    std::set<std::string> served_tools_;
    std::function<std::set<std::string>()> served_tools_lookup_;
    bool claude_permission_bypass_ = false;
    agent_requests::MuseApprovals muse_approvals_;
    ToolLink tool_link_;
    std::vector<std::string> agent_replies_;
    std::vector<std::string> agent_request_log_;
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
    std::vector<ClaudeSteer> claude_untaken_steers;
    std::set<std::uint64_t> in_flight_steers;
    std::vector<std::uint64_t> delivered_steers;
    std::set<std::uint64_t> refused_steers;
    std::set<std::uint64_t> person_steers;
    bool concurrent_steer_sent = false;
    std::vector<std::string> claude_own_turn_lines;
    std::vector<std::string> claude_finished;
    bool claude_finished_stopped = false;
    std::uint32_t claude_finished_commands = 0;
    bool claude_own_turn_quelled = false;
    bool claude_quelled_ends_turn = false;
    bool claude_own_result_held = false;
    std::uint32_t claude_own_results_held = 0;
    std::uint32_t claude_own_ends = 0;
    bool claude_prompt_waits = false;
    std::optional<std::uint64_t> claude_hand_over_ms;
    std::vector<UntakenSteer> refused_untaken;
    std::string own_turn_id;
    std::set<std::string> own_turn_ids;
    std::string codex_turn_id;
    bool codex_joining = false;
    CodexAgents codex_agents;
    std::vector<std::pair<std::string, std::string>> muse_results;
    std::map<std::uint64_t, UntakenSteer> steer_texts;
};

// Per-harness outbound stdin line cap: Mock/nexus-protocol strictly honors docs/driver-protocol.md (1 MiB);
// vendor harnesses allow up to 24 MiB (protocol.h) for base64-encoded pasted images.
inline constexpr std::size_t max_write_line_bytes(Harness h) noexcept {
    return (h == Harness::Mock) ? proto::kMaxLineBytes : proto::kMaxWriteLineBytes;
}

} // namespace nexus::app::drivers
