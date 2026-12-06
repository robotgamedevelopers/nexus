#pragma once

#include "../store/store.h"
#include "adapters.h"
#include "credits.h"
#include "harness_update.h"
#include "memory_loader.h"
#include "meter.h"
#include "process.h"
#include "protocol.h"
#include "status.h"
#include "wall_spec.h"

#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace nexus::app::drivers {

struct DriverFaultToggles {
    bool allow_overlapping_turns = false;
    bool wake_while_throttled = false;
    bool allow_admin_start_zero_quota = false;
    bool drop_turn_return_on_crash = false;
    bool allow_dirty_instructions = false;
};

struct SessionConfig {
    std::string session_id; // local numeric/id part -> global `<server_guid>.<session_id>`
    std::string ai_name;
    Harness harness = Harness::Claude;
    std::string account;
    bool account_has_fallback = false;
    std::string binary;
    std::string account_home;
    std::string project_dir;
    std::string memory_dir;
    std::string model;
    std::string effort;
    bool admin = false;
    bool limited = true;
    bool include_project_tools = true;
    bool native_bus_sender = true;
    std::vector<std::string> read_dirs;
    std::vector<std::string> keep_out;
    std::vector<std::string> deny_write;
};

struct SessionSnapshot {
    std::string global_id; // `<server_guid>.<session_id>`
    SessionConfig config;
    std::uint64_t next_turn = 1;
    std::uint64_t open_turn = 0; // 0: no turn open (separate from child_count!)
    std::string vendor_session_id;
    bool driver_alive = false;
    bool durable_live = false; // A2 persisted EndedWork mark
    bool driver_down = false;
    bool sign_in_held = false;
    bool wake_pending = false;
    std::uint32_t child_count = 0; // active background subagents (does NOT make turn_open == true)
    std::vector<std::string> child_labels;
    std::deque<std::string> queue;
    std::uint32_t return_owed = 0; // unconfirmed cut-turn RETURNED / ended-work notices
    bool return_carried = false;   // RETURNED notice sent in current unconfirmed turn
    std::uint32_t return_sent_count = 0;
    std::string last_return_notice;
    std::string instructions_commit_sha;
    std::string instructions_sha256;
    bool loaded_from_dirty_tree = false;
    std::optional<SessionMeter> meter;
    SessionCredits credits;
    std::vector<std::string> features; // negotiated Hello features (steer, follow-up, settled, limit, check)
};

// Engine Layer A8: Durable Multi-Harness Session Coordinator backed by Engine Layer A2 `app/store`.
class DriverSessionManager {
public:
    static inline constexpr std::string_view kSessionKind = "driver_session";

    static Status open(store::Store& store, ProcessHost& host, std::string server_guid, std::string server_home,
                       std::unique_ptr<DriverSessionManager>& out,
                       DriverFaultToggles faults = {});

    Status create_or_update_session(const SessionConfig& cfg);
    const SessionSnapshot* session(const std::string& session_id) const;
    std::vector<std::string> session_ids() const;

    // Loads standing instructions strictly from HEAD^{commit} + safe MEMORY.md; configures Antigravity room if needed.
    Status load_instructions_and_room(const std::string& session_id, const CommittedInstructionsRequest& req,
                                      const GitRunner& git = nullptr, const RealpathFn& realpath_fn = nullptr);

    // Fault-mode dirty instructions loader (rejected in normal production mode).
    Status test_load_dirty_instructions(const std::string& session_id, std::string_view dirty_text);

    // Spawns driver process (setting durable_live BEFORE spawn so unseen crash preserves RETURNED).
    Status start_driver(const std::string& session_id, std::vector<int> preserve_fds = {});

    // Submits a human prompt: opens a turn immediately if idle, else appends to queue (`OneTurn`).
    Status submit_prompt(const std::string& session_id, std::string prompt, std::uint64_t* turn_out = nullptr);

    // Sends mid-turn steer (`steer` feature) or queues follow-up (`follow-up`).
    Status steer_open_turn(const std::string& session_id, std::string text);

    // Stops the open turn safely.
    Status stop_open_turn(const std::string& session_id);

    // Requests an automated wake (`resetAt` recovery or background subagent wake); blocked while held!
    Status send_automated_wake(const std::string& session_id, std::string prompt, std::uint64_t now_ms,
                               std::uint64_t* turn_out = nullptr);

    // Processes stdout lines and exit status for `session_id` in one non-blocking poll step.
    Status poll_session(const std::string& session_id, int timeout_ms, std::uint64_t now_ms);

    // Simulates or handles an observed abrupt crash / kill of a running driver (preserving RETURNED!).
    Status handle_driver_crash(const std::string& session_id, std::string reason = "driver killed");

    // Admin restart gate: checks 0% quota refusal unless fallback credits (`useG1Credits`), then lifts down state.
    Status admin_start(const std::string& session_id, bool requester_is_admin, std::uint64_t now_ms);

    // Scans all sessions for expired `resetAt` holds and dispatches automatic wake turns.
    std::vector<std::string> check_reset_auto_wakes(std::uint64_t now_ms);

    // Formats 4-line nexus_health readout for a session.
    std::string health_report(const std::string& session_id,
                              const std::vector<std::pair<std::string, std::string>>& drops,
                              const HealthBusStatus& bus, std::string_view capacity) const;

    // Quiet check across all sessions sharing `harness` (for safe-moment CLI updates).
    bool all_turns_quiet(Harness harness) const;

    HarnessUpdaterEngine& updater() { return updater_; }
    const HarnessUpdaterEngine& updater() const { return updater_; }

private:
    struct Runtime {
        SessionSnapshot snap;
        std::unique_ptr<ProcessHandle> proc;
        std::unique_ptr<HarnessAdapter> adapter;
        std::string startup_context;
        std::uint64_t next_req_id = 1;
        std::uint64_t next_steer_id = 1;
    };

    DriverSessionManager(store::Store& store, ProcessHost& host, std::string server_guid, std::string server_home,
                         DriverFaultToggles faults);

    Status persist_session(const SessionSnapshot& snap);
    Status recover_from_store();
    Status open_turn_internal(Runtime& rt, std::string prompt, bool is_wake, std::uint64_t now_ms,
                              std::uint64_t* turn_out);
    Status apply_driver_message(Runtime& rt, const proto::DriverMessage& msg, std::uint64_t now_ms);
    void update_meter_from_usage(Runtime& rt, const proto::Usage& u, std::optional<double> cost);

    store::Store& store_;
    ProcessHost& host_;
    std::string server_guid_;
    std::string server_home_;
    DriverFaultToggles faults_;
    std::map<std::string, Runtime> sessions_;
    HarnessUpdaterEngine updater_;
};

} // namespace nexus::app::drivers
