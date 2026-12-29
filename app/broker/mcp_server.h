// nexus application, layer A7: native C++17 MCP JSON-RPC 2.0 server, registry, caller binding, redaction, and audit.
#pragma once

#include <atomic>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "app/broker/ask_secret_tool.h"
#include "app/broker/duty_tool.h"
#include "app/broker/bus_mcp.h"
#include "app/broker/board_tools.h"
#include "app/broker/house_tools.h"
#include "app/broker/json.h"
#include "app/broker/policy.h"
#include "app/broker/social_services.h"
#include "app/broker/ssh_fleet.h"
#include "app/broker/ssh_github.h"
#include "app/broker/status_tools.h"
#include "app/broker/timer_tools.h"
#include "app/broker/traits.h"
#include "app/broker/ui_tool.h"
#include "core/platform/platform.h"

namespace nexus::app::broker {

class ProjectShellHost;

struct ToolSpec {
    std::string name;
    std::string description;
    JsonValue input_schema;
};

struct BrokerConfig {
    BrokerDirectory directory;
    const PolicyEvaluator* policy_override = nullptr;
    const PolicyEvaluator* starlark_hook = nullptr;
    SecretRedactor* redactor_override = nullptr;
    DefaultSecretRedactor::ScrubFn scrub_callback;
    AuditSink* audit_sink = nullptr;
    PqTlsTransport* tls_transport = nullptr;
    ProcessRunner* process_runner = nullptr;
    // One of the server's own credentials (a helper's database or bus password), read when a call needs it; "" when
    // the server has none. What it returns is wiped as soon as the call is prepared.
    std::function<std::string(std::string_view name)> service_secret;
    VaultPromptHost* vault_prompt_host = nullptr;
    VaultSecretStore* vault_store = nullptr;
    // Timed messages (nexus_bus_send at/in/every/key; nexus_bus_status scheduled/cancel), answered by the server's
    // bus. Null: those tools are not advertised, and a timed call is refused in words.
    TimerPort* timer_port = nullptr;
    // nexus_ui: the person's customization layer of the window on this machine; null when this program has no window.
    UiLayerHost* ui_layer_host = nullptr;
    // UTC wall time for nexus_ui's log (2026-12-05T12:00:00Z); utc_now_iso8601 when unset.
    std::function<std::string()> utc_now;
    // The optional presence backend equips this broker to serve nexus_duty.
    DutyHost* duty_host = nullptr;
    // Native immediate peer mail. When set, a non-timed nexus_bus_send and the native
    // nexus_bus_status actions are answered here even if the host nova bridge is also on.
    PeerBusHost* peer_bus_host = nullptr;
    // project_shell, for a session whose harness has no shell of its own (project_shell.h); null: not offered.
    ProjectShellHost* project_shell = nullptr;
    // name, show sessions, start and restart. Null names the missing session manager.
    SessionToolsHost* session_tools = nullptr;
    // What nexus_own declares, kept over a restart; null: in this broker's memory only.
    OwnedWorkHost* owned_work = nullptr;
    // What became of the caller's previous drivers' background work, not yet confirmed received, a line each, for
    // nexus_own list (the engine's DriverSessionManager::ended_work_list).
    std::function<std::vector<std::string>(const CallerContext&)> ended_work_list;
    // nexus_own release ended-work-<number>: takes a notice of ended work off the caller's own ledger (the engine's
    // DriverSessionManager::release_ended_work). True with the answer, which carries every line it took off; false with
    // why. Unset: this server keeps no such notices.
    std::function<bool(const CallerContext&, const std::string& number, std::string& answer, std::string& why)>
        release_ended_work;
    // The board (nexus_bus_status board verbs); null: the server keeps no board and says so.
    BoardHost* board_host = nullptr;
    // The host must bind the caller to its own live Grok parent session. An absent result means the binding is unavailable.
    std::function<bool(const CallerContext&)> child_batch_visible;
    std::function<std::optional<BrokerInfraResult>(const CallerContext&, const JsonValue&)> child_batch_tool;
    using BatchAnswer = std::function<void(const BrokerInfraResult&)>;
    // True accepts a wait. Answer once on the broker's owner thread before destroying the broker.
    std::function<bool(const CallerContext&, const JsonValue&, BatchAnswer)> child_batch_wait;
    using AsyncToolAnswer = std::function<void(const BrokerInfraResult&)>;
    // Optional off-loop tool dispatcher. Returns true when accepted for deferred completion on the broker's owner
    // thread before destroying the broker; returns false for synchronous tools.
    std::function<bool(const CallerContext&, const std::string&, const JsonValue&, AsyncToolAnswer)> async_tool_call;
    // Runs `work` off the owner's loop and answers as async_tool_call does. Unset or false: the call runs at once.
    // The host runs a few of these at once and the AIs take turns (AsyncJobSpec::few_at_once).
    // After limit_ms (0: none) `stop` is set and the answer is an error whose text is timed_out.
    struct ToolWork {
        std::function<BrokerInfraResult(const std::atomic<bool>& stop)> run;
        std::uint64_t limit_ms = 0;
        std::string timed_out;
    };
    std::function<bool(const CallerContext&, const std::string&, ToolWork, AsyncToolAnswer)> run_off_loop;
    // Off-loop helper-bridge dispatcher (`WalledProcessRunner` `PinnedHelper`), invoked after native board/timer/bus
    // branches and synchronous validation/grant checks (`prepare_nova_bridge_call`).
    std::function<bool(const CallerContext&, const std::string&, NovaBridgePreparedCall, AsyncToolAnswer)> async_nova_bridge;
    // nexus_ask_secret: asks the person for it, for the caller's own session. `done` is called once, at once or later, on
    // the broker's owner thread and before the broker is destroyed, with the tool's words. Unset: the tool is not served.
    using AskSecretDone = std::function<void(const std::string& said)>;
    std::function<void(const CallerContext&, const AskSecretRequest&, AskSecretDone)> ask_secret;
    // nexus_secrets set: the same for a named entry of the caller's own vault. The host keeps the value and never hands it
    // here. Unset: vault_prompt_host answers.
    std::function<void(const CallerContext&, const std::string& name, AskSecretDone)> ask_vault_secret;
    // Runs a planned nexus_ssh or nexus_github call off the loop (the engine's walled runner, row 1.12). True: `done`
    // is called once, on the broker's owner thread, before the broker is destroyed. False: nothing ran, and `why`
    // says what refused it. Unset: those tools take the synchronous process_runner path.
    std::function<bool(const CallerContext&, const BrokerRunPlan&, BrokerRunDone, std::string& why)> broker_run;
    // Reads nexus_ssh's fleet off the loop before the call plans (row 1.12 part 4; ssh_fleet.h read_fleet_for): the
    // registry, whether `host` is this machine, the fleet's known_hosts and the host's ssh key types. True: `done` is
    // called once with the snapshot, on the broker's owner thread, before the broker is destroyed. False: nothing ran,
    // and `why` says what refused it. Unset: nexus_ssh plans with directory.ssh_hosts as configured.
    using FleetReadDone = std::function<void(FleetSnapshot)>;
    std::function<bool(const CallerContext&, const std::string& host, FleetReadDone, std::string& why)> ssh_fleet_read;
    ClockMsFn clock_ms;
    // nexus_asked and nexus_rough_edge keep their files here (v1's <server dir>/house). Empty: no house, and they say so.
    std::string house_dir;
    house::Source house_running;         // what the running build's source says: the edges it fixes, its roadmap rows
    std::uint64_t asked_every_days = 0;  // days between rounds of the three questions; 0: never (v1's default)
    // nexus_source reads this folder; empty: the running build holds no source, and the tool is not offered.
    std::string source_dir, source_build, source_version;
    std::vector<std::string> inherited_env;
    std::string broker_hmac_key;
    std::string presented_auth_token;
    bool enforce_peer_uid = true;
};

class McpServer {
public:
    explicit McpServer(BrokerConfig config);

    const std::vector<ToolSpec>& tools() const { return tools_; }
    // The names tools/list gives this caller.
    [[nodiscard]] std::set<std::string> served_names(const CallerContext& caller) const;
    OwnedWorkLedger& ledger() { return ledger_; }
    HouseTools& house() { return house_; }
    const MemoryAuditSink& default_audit() const { return default_audit_; }
    const SecretRedactor& redactor() const;
    // The directory this server was built with (read-only): what its tools check callers against.
    const BrokerDirectory& directory() const { return config_.directory; }

    // Handles one raw JSON-RPC 2.0 request bound strictly to server-verified `caller`.
    // Returns serialized JSON-RPC 2.0, or an empty string for a notification or accepted deferred reply.
    // A transport providing `reply` keeps this server alive through the response and owns its connection state.
    using Reply = std::function<void(std::string)>;
    std::string handle_json(const CallerContext& caller, std::string_view json_text, Reply reply = {});

    // Looks at one of `caller`'s nexus_ssh jobs as its own `wait` of no seconds does, for the sweep (ssh_job_sweep.h): no
    // reply, no ledger change. True: `done` is called once, on the owner thread; null when the machine was not asked.
    bool look_at_ssh_job(const CallerContext& caller, const std::string& host, const std::string& job,
                         std::function<void(const CommandOutput*)> done);
    // The connection (CallerContext::connection) closed: the request ids seen on it are forgotten.
    void forget_connection(const std::string& connection);

    // Serves newline-delimited JSON-RPC frames over a Core Layer 1 local stream handle.
    core::platform::Status serve_stream(const core::platform::Handle& stream, const CallerContext& caller);

    // Receives one dialled stream descriptor over `--dial-fd` socket and serves it bound to `caller`.
    core::platform::Status accept_and_serve_dial(const core::platform::Handle& dial_fd, const CallerContext& caller);

private:
    struct SessionIdWindow {
        std::deque<std::string> order;
        std::set<std::string> seen;
    };

    bool claim_request_id(const CallerContext& caller, const std::string& id_key);
    bool can_use_child_batch(const CallerContext& caller) const;
    std::string make_error_response(const JsonValue* id, int code, const std::string& message) const;
    std::string make_tool_response(const JsonValue* id, const std::string& tool_name, const BrokerInfraResult& res,
                                   const CallerContext& caller, std::uint64_t start_ms);
    void emit_audit(const CallerContext& caller, const std::string& tool, const BrokerInfraResult& res,
                    const std::string& outcome, std::uint64_t duration_ms);
    // Takes a fleet read into the directory a nexus_ssh call plans with. False: the call is refused with `why`.
    bool take_fleet(FleetSnapshot snap, std::string& why);
    // Row 1.12: plans a nexus_ssh or nexus_github call and hands it to broker_run; the reply goes out when it ends.
    // Empty: deferred. Otherwise the reply now (a refusal).
    std::string plan_and_run_broker_call(const CallerContext& caller, const std::string& tool_name,
                                         const JsonValue& tool_args, const JsonValue& request_id, std::uint64_t start_ms,
                                         std::shared_ptr<Reply> reply);

    BrokerConfig config_;
    DefaultPolicyEvaluator default_policy_;
    DefaultSecretRedactor default_redactor_;
    MemoryAuditSink default_audit_{4096u, 512u};
    OwnedWorkLedger ledger_;
    HouseTools house_;
    std::vector<ToolSpec> tools_;
    std::mutex id_mu_;
    std::map<std::string, SessionIdWindow> seen_ids_by_session_;
};

std::vector<ToolSpec> build_broker_tool_registry(bool include_nova_bridge = true, bool include_timers = false,
                                                 bool include_board = false, bool include_peer_bus = false);

}  // namespace nexus::app::broker
