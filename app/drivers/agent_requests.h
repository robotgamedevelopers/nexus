#pragma once

// Requests a harness sends nexus in the middle of a turn and then waits on (swap row 2.4, audit 02-drivers F-H1).
// Every one is answered at once, so no turn waits on an answer that never comes: a permission or approval by policy
// (v1.0.80 drivers/rpc/nexus_rpc/project_tools.py permission and muse_choice), anything else refused with a
// well-formed error for that harness's protocol (v1.0.80 drivers/rpc/nexus_rpc/driver.py Rpc.read, -32601
// "Client capability unavailable"; Claude's control protocol answers an error response). Pure functions of the
// line and what the adapter knows: no clock, no I/O; the session manager writes the lines.

#include "json.h"
#include "protocol.h"

#include <map>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::drivers {

namespace agent_requests {

// JSON-RPC 2.0's answer to a request nexus has no answer for: v1's, word for word.
inline constexpr std::int64_t kNoCapabilityCode = -32601;
inline constexpr std::string_view kNoCapabilityMessage = "Client capability unavailable";
// A permission request whose params are not an object: v1 raised on it and ended the driver's read; v2 refuses that
// one request and reads on.
inline constexpr std::int64_t kInvalidParamsCode = -32602;
inline constexpr std::string_view kInvalidParamsMessage = "Invalid params";
// The JSON-RPC id prefix of the approval/decide commands nexus sends Muse (v1 driver.py DECIDE): their answers are
// not a turn's and never end one.
inline constexpr std::string_view kDecideIdPrefix = "nexus-decide-";
// The JSON-RPC id prefix of the approval/listPending reads nexus sends Muse (v1 driver.py PENDING).
inline constexpr std::string_view kPendingIdPrefix = "nexus-pending-";

class MuseApprovals;

// What answering a line produced: lines owed to the harness's stdin, in order, and lines for the server's log.
struct Answer {
    std::vector<std::string> replies;
    std::vector<std::string> log;
};

// What the adapter knows that a policy needs.
struct Context {
    Harness harness = Harness::Mock;
    std::string_view session;                     // the vendor session nexus serves tools to ("" before it is known)
    const std::set<std::string>* served = nullptr; // the tools nexus serves that session, by bare name
    bool claude_bypass = false;                   // Claude runs with its permission bypass (behind the wall)
    std::size_t max_reply_bytes = 0;              // the longest line the harness's stdin takes (0: no check)
    std::uint64_t now_ms = 0;                     // the injected clock: Muse's commandId and its approval sweep
    MuseApprovals* muse = nullptr;                // the session's Muse approvals (decided once each), if any
};

// v1.0.80 project_tools.permission: the outcome a session/request_permission gets. allow_once only for a tool
// nexus serves this session (call_mcp_tool on nexus_project or its renamed alias nexus_project_<8 hex>, with
// rawInput equal to args; mcp_nexus_project_<tool> on resume; Grok's use_tool of nexus_project__<tool> or the bare
// served name; Grok's task tool starting a nexus-worker[-<effort>] sub-agent), on that session; else reject_once,
// only that call; with no option of the kind, {"outcome":"cancelled"}.
JsonValue acp_permission_outcome(const JsonValue& params, std::string_view session,
                                 const std::set<std::string>& served);

// v1.0.80 project_tools.muse_choice: the choiceId an approval/request is decided with (allow once a served
// mcp__nexus__<tool> on the session, else the reject, once before any other scope), or nullopt when it offers none.
std::optional<std::string> muse_choice(const JsonValue& params, std::string_view session,
                                       const std::set<std::string>& served);

// v1.0.80 grok_account.worker_effort is not None: nexus-worker or nexus-worker-<1 to 16 lowercase letters>.
bool is_grok_worker_type(std::string_view type_name);

// The answer lines themselves.
std::string jsonrpc_result_line(const JsonValue& id, JsonValue result);
std::string jsonrpc_error_line(const JsonValue& id, std::int64_t code, std::string_view message);
std::string claude_success_line(std::string_view request_id, JsonValue response);
std::string claude_error_line(std::string_view request_id, std::string_view error);
// A UUIDv7 for Muse's commandId: now_ms in the time field, n in the rest, so each decide of one adapter differs.
std::string muse_command_id(std::uint64_t now_ms, std::uint64_t n);

// A JSON-RPC request (an object with both "id" and "method") from Grok, Antigravity, Codex or Muse: answered into
// out, and true. False, out untouched, for any other line (a notification or an answer), which the adapter reads on.
bool answer_jsonrpc_request(const JsonValue& doc, const Context& ctx, Answer& out);

// Muse's approvals, as v1.0.80 driver.py decides them (Rpc.decide, Rpc.sweep, Rpc.read; lines 136-150, 286-445).
// Muse 1.4.25 leaves some approvals unasked: under a burst of concurrent tool calls the last approval/request of the
// burst never reaches the client, though the approval opened, and its tool call waits on a decision for good (Aurora,
// 2026-12-18, #2092). So an approval is decided from whichever of approval/request, the approval/requested view event
// or the approval/listPending sweep tells of it first, each current requirement once (decided); a decide Muse refuses
// is forgotten so the next sweep decides it again; approval/resolved forgets it. The sweep is sent after kQuietMs of
// no line from Muse, and at least every kSweepMs while it is busy, by the injected clock (tick). Both ledgers keep at
// most `capacity` entries, the oldest dropped first (v1 MAX_DECIDED), and each entry is found by its key: a line can list
// as many approvals as it has room for, and it is read on the server's one loop. A sweep's answer is read once, and only
// for a sweep that was sent. models/MuseApprovals.tla is its model, bound to this code by tests/muse_approvals_walk.cpp.
// Faults the trace walk injects into MuseApprovals, each of which the model must reject; never set outside it.
struct MuseApprovalFaults {
    bool no_dedupe = false;   // decide again what is already decided
    bool no_forget = false;   // keep a decide Muse refused, so it is never decided again
    bool evict_late = false;  // drop the oldest only past the capacity, not at it
    bool no_sweep = false;    // never read the pending approvals
};

class MuseApprovals {
public:
    static constexpr std::size_t kMaxDecided = 4096;
    static constexpr std::uint64_t kQuietMs = 20000;
    static constexpr std::uint64_t kSweepMs = 120000;

    using Faults = MuseApprovalFaults;
    struct Decided {
        std::string approval;
        std::string requirement;  // currentRequirementId as canonical JSON
    };
    struct Deciding {
        std::string id;  // the decide's JSON-RPC id
        std::string approval;
        std::string tool;
    };

    explicit MuseApprovals(std::size_t capacity = kMaxDecided, Faults faults = {})
        : capacity_(capacity == 0 ? 1 : capacity), faults_(faults) {}

    // Whether this session reads its pending approvals itself: a Muse session nexus serves tools to.
    static bool sweeping(const Context& ctx);
    // Decides one approval (an approval/request's, approval/requested's or a listPending row's params) into out: the
    // approval/decide line, or nothing when it has no choice or its requirement is already decided.
    void decide(const JsonValue& params, std::string_view source, const Context& ctx, Answer& out);
    // A line from Muse. True for an answer to nexus's own decide or sweep (taken: no event of the turn); false for
    // anything else, approval/requested and approval/resolved included (acted on, then read on as events).
    bool on_line(const JsonValue& doc, const Context& ctx, Answer& out);
    // The clock: the sweep, when it is due.
    void tick(const Context& ctx, Answer& out);

    // Oldest first.
    std::vector<Decided> decided() const;
    std::vector<Deciding> deciding() const;
    // How many ledger entries were looked at since the start, whatever was asked of them (the tests' count of the work).
    std::uint64_t entries_read() const { return entries_read_; }
    std::uint64_t decisions() const { return decisions_; }
    std::uint64_t sweeps() const { return sweeps_; }
    std::optional<std::uint64_t> last_sweep_ms() const { return last_sweep_ms_; }
    std::optional<std::uint64_t> last_line_ms() const { return last_line_ms_; }
    std::size_t capacity() const { return capacity_; }
    // How often Muse refused a decide for admission (muse_admission.h), for the log and the tests.
    std::uint64_t admission_waits() const { return admission_waits_; }
    // A /stop, a clear, or the driver's death ends the waiting: the refused
    // decide is not decided ahead of the next sweep.
    void cancel_admission() { sweep_due_ms_.reset(); }

private:
    void sweep(const Context& ctx, Answer& out);
    void forget(const std::string& approval);

    std::size_t capacity_;
    Faults faults_;
    // By age, and each approval's place by its name.
    std::map<std::uint64_t, Decided> decided_;
    // (Ordered, not hashed: the harness chooses the names, and no choice of them makes a look cost more.)
    std::map<std::string, std::uint64_t> decided_at_;
    std::uint64_t decided_seq_ = 0;
    std::map<std::uint64_t, Deciding> deciding_;  // by the decide's number
    std::set<std::uint64_t> open_sweeps_;         // sent and not answered; at most kMaxDecided
    std::uint64_t entries_read_ = 0;
    std::uint64_t decisions_ = 0;
    std::uint64_t sweeps_ = 0;
    std::optional<std::uint64_t> last_sweep_ms_;
    std::optional<std::uint64_t> last_line_ms_;
    // A decide Muse could not admit is decided again by a sweep this soon
    // (v1 ADMISSION_REDECIDE_SECONDS), not at the next quiet sweep.
    std::optional<std::uint64_t> sweep_due_ms_;
    std::uint64_t admission_waits_ = 0;
};

// A Claude stream-json control_request (the CLI asks and waits for a control_response with its request_id): answered
// into out, and true. can_use_tool is allowed with its input when Claude runs with its permission bypass (v1.0.80
// drivers/claude/src/main.ts: bypassPermissions with canUseTool -> allow), else denied; hook_callback is left for the
// admin guards (false: not taken); every other subtype gets an error response. False for any other line.
bool answer_claude_control_request(const JsonValue& doc, const Context& ctx, Answer& out);

} // namespace agent_requests

// The row-02 v1-parity suite's hook (tests/behaviour/v1-parity/row-02, check D): v1's permission answer.
JsonValue answer_acp_permission(const JsonValue& params, std::string_view session,
                                const std::vector<std::string>& tools);

} // namespace nexus::app::drivers
