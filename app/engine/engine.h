// Nexus v2 Unified Engine Runtime (Layers A1-A13 + Game S1-S9 over Kernel L1-L9).
// Hosts A1 Runtime, A2 Transactional Store, A3 PQ Vault, A4 AI Users, A5 Sandbox Wall
// (macOS Seatbelt / Linux Landlock), A6 Jobs & Owned Ledger, A7 PQ MCP Broker,
// A8 Native Drivers, A9 Durable Bus, A10 Server/Window Sync, A11 Window Shell & 240Hz
// Renderer, A12 PQ Work Edges, and A13 Starlark + ui_kit + Game S1-S9.
#pragma once

#include "app/broker/board_bus_host.h"
#include "app/broker/long_answer.h"
#include "app/broker/mcp_server.h"
#include "app/bus/bus.h"
#include "app/drivers/sessions.h"
#include "app/engine/merge_record.h"
#include "app/engine/merge_transcript.h"
#include "app/drivers/upgrade_drain.h"
#include "app/edges/edges.h"
#include "app/engine/tab_layout.h"
#include "app/engine/prompt_file.h"
#include "app/engine/ai_facts.h"
#include "app/engine/session_facts.h"
#include "app/engine/friend_facts.h"
#include "app/engine/friend_turns.h"
#include "app/engine/animation_clock.h"
#include "app/engine/async_jobs.h"
#include "app/engine/committed_definition.h"
#include "app/engine/script_commit.h"
#include "app/engine/seat_endpoints.h"
#include "app/engine/attention_facts.h"
#include "app/engine/picker_facts.h"
#include "app/engine/client_channel.h"
#include "app/engine/walled_runner.h"
#include "app/engine/driver_polling.h"
#include "app/engine/job_sweeps.h"
#include "app/engine/jobs_store.h"
#include "app/engine/git_grant.h"
#include "app/engine/project_shell.h"
#include "app/engine/roster_settings.h"
#include "app/engine/window_comfort.h"
#include "app/engine/hide_mode_file.h"
#include "app/engine/window_host.h"
#include "app/engine/window_key_rules.h"
#include "app/engine/window_layer.h"
#include "app/engine/window_door.h"
#include "app/engine/window_terminals.h"
#include "app/engine/roster_aside.h"
#include "app/engine/tab_start.h"
#include "app/engine/window_overlay.h"
#include "app/engine/window_notices.h"
#include "app/engine/window_painter.h"
#include "app/window_audio/ui_audio_output.h"
#include "app/jobs/jobs.h"
#include "app/migration/handover.h"
#include "app/runtime/abi.h"
#include "app/runtime/runtime.h"
#include "app/starlark/starlark.h"
#include "app/store/fs.h"
#include "app/store/store.h"
#include "app/sync/link_heard.h"
#include "app/sync/session_cursor.h"
#include "app/sync/sync.h"
#include "app/sync/window_claims.h"
#include "app/sync/transcript_log.h"
#include "app/terminals/terminal_link.h"
#include "app/terminals/terminal_screen.h"
#include "app/ui_kit/ui_reconciler.h"
#include "app/users/users.h"
#include "app/vault/include/nexus/vault/vault.h"
#include "app/wall/wall.h"
#include "app/window/composer.h"
#include "app/window/window_shell.h"
#include "core/held/held.h"
#include "core/interface/interface.h"
#include "core/link/link.h"
#include "core/platform/platform.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::core::window { struct TextCaret; }

namespace nexus::app::store { class Reader; }
namespace nexus::app::signin { struct LoginEnd; struct LoginJob; }

namespace nexus::app::engine {

class PlatformWallEnforcer;
class SecretService;
class SignInRunner;
class WindowSecrets;

// The server GUID every install shipped with before per-install server ids existed (row 3.2).
// EngineConfig keeps it as its default value for source compatibility, but the engine treats it
// as "no id configured": a first start mints a fresh random id and persists it, later starts
// read the stored id back, and a state store already holding this value is refused at open.
inline constexpr std::string_view kBuiltinDefaultServerGuid = "0193a2b4-7c8d-7000-8000-000000000001";

struct AsyncMcpToolPlan {
    std::uint64_t timeout_ms = 0;
    std::function<broker::BrokerInfraResult(const std::atomic<bool>& cancel_requested)> work;
    AsyncJobSpec::CancelFn on_cancel;
    std::function<void(std::uint64_t job_id)> on_submitted;
    bool holds_descriptor = false;  // AsyncJobSpec::holds_descriptor: the work has a socket open while it runs
    bool few_at_once = false;       // AsyncJobSpec::few_at_once: the work keeps a processor busy
    std::string timed_out{};  // the answer at timeout_ms; empty: the engine's own words
};
using AsyncMcpToolPlanner = std::function<std::optional<AsyncMcpToolPlan>(
    const broker::CallerContext& caller, const std::string& tool_name, const broker::JsonValue& arguments)>;

// The version of this build, the server's and its window's; empty where the build named none.
std::string_view engine_version();

struct EngineConfig {
    std::string state_dir;
    std::string repo_root;
    // Optional config-driven script tree root (contains scripts/<area>/*.star); populated from NEXUS_SCRIPTS_DIR (legacy NEXUS_GAME_DIR) in
    // run_unified_l6_side when empty, and falls back to repo_root if neither is set.
    std::string game_dir;
    [[nodiscard]] const std::string& game_root() const noexcept {
        return game_dir.empty() ? repo_root : game_dir;
    }
    // Explicit server id for a fresh store. The built-in default (kBuiltinDefaultServerGuid)
    // means "no id configured": the engine mints a random one at first start instead.
    std::string server_guid = std::string(kBuiltinDefaultServerGuid);
    std::string build_tag = "v2.0.0";
    // The placed build this engine runs from: its folder, whose drivers/source holds its source when it was staged
    // (nexus_source), and its id (nexus_version). Empty: run from a build tree, and those tools say so.
    std::string app_dir;
    std::string build_id;
    // Day-1 Cutover Bridge: keep nova-tools & nova-sprint bridged to host CLIs/services
    // without forcing a live Postgres/Redis store migration, keeping 1.0.x rollback instant & lossless.
    bool day1_bridge_nova_clis = true;
    bool fold_peer_talk = false;
    std::string nova_bin_dir;
    std::string wall_exec_bin;
    // Where the vault's seat keys are wrapped (app/vault/include/nexus/vault/wrap.h). The server's entry points set
    // it from its state dir (make_server_wrap_key_store); nullptr leaves seat keys as they are on disk (tests).
    std::shared_ptr<vault::WrapKeyStore> vault_wrap_store;
    // Row 1.16: the person's login home, v1's server HOME: where each AI's memory lives unless ais.json names one
    // (~/.nexus/server/ais/<AI>/memory) and where its home root is unless ais.json's "home_root" says (~/nexus).
    // Empty: no AI gets nexus's own place for its memory. The production entries set it from HOME; tests name one.
    std::string login_home;
    // Row 1.16: this server's machine name (v1's server config `machine`), matched without case, as is the whole host
    // name, against the machine of each AI's default instance; an AI whose instance is here works in its "dir". Empty:
    // the `machine` line of <state_dir>/config, else the host name up to its first dot (v1's serverMachine).
    std::string machine_name;
    // Optional ProcessHost override for deterministic tests; nullptr uses real drivers::make_os_process_host().
    drivers::ProcessHost* driver_process_host_override = nullptr;
    // TEST-ONLY seam (row 3.8, ENG-8): the filesystem the engine's store opens on, so a test can inject a store
    // fault (a failing directory sync). Not owned; it must outlive the engine. nullptr (every non-test caller)
    // uses store::make_os_fs().
    store::Fs* store_fs_override = nullptr;
    // What the AI health check sees of the files (app/engine/ai_checks.h). Unset: the real files, or, with a process
    // host override (whose programs are not on the disk), one where everything is there.
    std::shared_ptr<AiFileLook> ai_file_look_override;
    // Optional stand-in for the engine's own environment as drivers see it (row 1.14), for deterministic tests:
    // driver_base_env reads PATH, USER, LOGNAME, SHELL and TERM from it, and nothing else. nullptr reads the process's.
    const std::map<std::string, std::string>* driver_env_override = nullptr;
    // Optional CapabilityChecker for JobManager (jobs.unwalled / jobs.network); nullptr denies privileged jobs.
    jobs::CapabilityChecker* jobs_caps = nullptr;
    jobs::CapabilityChecker* bridge_caps = nullptr;
    jobs::WallEnforcer* jobs_wall = nullptr;
    std::int64_t bridge_deadline_ms = 5000;
    std::uint32_t viewport_w = 1280;
    std::uint32_t viewport_h = 720;
    // Optional deterministic clock for tests; nullptr uses real wall-clock bus::SystemClock.
    bus::Clock* clock_override = nullptr;
    // Claude's token endpoint for tests; null: Anthropic's, over post-quantum TLS (claude_renewer.h).
    std::shared_ptr<class TokenEndpoint> claude_token_endpoint_override;
    // Its usage endpoint for tests; null: Anthropic's (claude_usage.h).
    std::shared_ptr<class UsageEndpoint> claude_usage_endpoint_override;
    // Google's Cloud Code for tests; null: Google's (vendor_usage.h).
    std::shared_ptr<class CloudCodeEndpoint> cloud_code_endpoint_override;
    // Whether a provider's sign-in host answers, for tests: empty, or the network's cause (app/outbound/reach.h).
    std::function<std::string(const std::string& host)> login_reach_override;
    // Deterministic frame time for pixel comparisons across independent renderers.
    AnimationClock::Clock::time_point (*frame_time_override)(std::uint64_t) = nullptr;
    // The date the window's clock shows; with the frames' time held and no date given, the window has no clock.
    std::time_t (*window_date_override)() = nullptr;
    // Reduce Motion and the machine's power, asked about once a second; null: neither is ever said (a test, the server).
    WindowComfort (*window_comfort)() = nullptr;
    // (actor, grant) pairs written into A2 kind "engine_grant" after the store opens.
    // Empty: no grants. Nothing is implied for any seat name.
    std::vector<std::pair<std::string, std::string>> initial_grants;
    float scale = 1.0f;
    // This window's sync client_id: unique per window, so two windows on one server never share
    // a command-dedup lineage. Empty: WindowSync makes one unique to this window instance.
    // Two cases still share one: a constant id set here puts every window that uses it back on
    // one lineage (a new epoch supersedes the last one's drained record, and a second live window
    // on the id is refused by connection binding); and a window handover restored twice carries
    // the same client_id and epoch into both windows, so the second one's seqs would be answered
    // with the first one's outcomes. Restore a handover once.
    std::string sync_client_id;
    // The window's server on another machine, as ssh takes its host, and what ssh runs there (remote_link.h
    // use_configured_server). Empty: core's own server child. A window handover is good for the same host alone.
    std::string server_host, server_command;
    // Scoped to one local L6 installation and configured by the window runner.
    std::string composer_checkpoint_path;
    // Installed by the host for a trusted window. Never infer authority from a client id.
    // Called inside the command transaction, so this policy must not access the store.
    std::function<bool(const std::string&, const std::string&)> allow_window_prompt;
    // The local L6 host enables roster-backed prompt routing for its paired window.
    bool local_roster_window = false;
    // A Claude driver is started with the login the vault holds for its account (app/engine/claude_token.h). A test sets
    // it false to see what is asked where it is not: app/engine/secret_service.h.
    bool login_reaches_drivers = true;
    std::string roster_selection_path;
    // Opens a web address in the system's browser, off this thread: a page's link and a sign-in's page
    // (app/engine/window_secrets.h); false when it could not. Empty: none is opened, and the log or the card says so.
    OpenUrl open_url;
    // True once after an address open_url took could not be opened after all (no browser): the overlay, which hid to give
    // the browser the screen, shows again.
    std::function<bool()> url_not_opened;
    // The window's painter (app/engine/window_painter.h): the Prax window, given by the application module's window
    // side when the build has it (engine/engine_entry.cpp). Null: the hand-drawn window alone.
    std::shared_ptr<WindowPainter> window_painter;
    // A test's sign-in run in place of a provider's own program (app/engine/sign_in_runner.h).
    std::function<signin::LoginEnd(const signin::LoginJob& job)> sign_in_run_override;
    // What opens the audio output of the window's sounds (app/engine/window_sounds.h): the system's, given by the window
    // role alone (engine/engine_entry.cpp). Empty, as in the server and in every test that gives
    // none: the window plays nothing. window_sound_thread false: a test takes the voice's turns itself.
    window_audio::UiAudioOpen window_sound_output;
    bool window_sound_thread = true;
    // The server's terminals' emulator (app/terminals/terminal_screen.h), given by the application module's server side
    // when the build has it (engine/engine_entry.cpp). Null: a terminal says this build has none.
    terminals::ScreenFactory terminal_screens;
    // A test's shells in place of real ones.
    std::function<std::unique_ptr<terminals::TerminalHost>()> terminal_host_override;
#if defined(NEXUS_APP_ENGINE_TESTS)
    // Starlark functions callable over RPC besides the engine's own exported list, as (module, fn) pairs:
    // compiled only into test builds (NEXUS_APP_TESTS=ON); non-test builds have no extra-export surface.
    // test_*, _private and walk_* names are never callable even in test builds.
    std::vector<std::pair<std::string, std::string>> starlark_rpc_exports_extra;
    // Of those extra exports, the ones treated as sprint verbs for test fixtures exercising sprint_store_cas_tx.
    std::vector<std::pair<std::string, std::string>> starlark_sprint_verbs_extra;
    // The wall-clock deadline of one script call, for a test whose answer must not depend on how busy the machine is.
    // 0: the product's own (starlark::EvalLimits).
    std::uint64_t starlark_deadline_ms = 0;
    // The clocks of a script call, for a test that stops one at a point of its choice. Null: the machine's.
    NexusA13EvalClock starlark_clock{};
    // Asked at each step of carrying out a committed call's effects ("committed", "sent", "erased"); true leaves
    // everything as it is there, as the end of the process would.
    std::function<bool(const char* step)> script_outbox_stop;
#endif
    // The PATH project_shell gives, with no login shell run for it (tests); empty: the login shell's own.
    std::string project_shell_path;
    // Deterministic manual off-loop executor for unit tests (zero real threads or sleeps).
    bool async_jobs_manual_executor = false;
    // Paste and drop readers stay live even when the frame clock is held. Tests that hold the clock and leave this
    // unset keep the queued path.
    bool prompt_file_threaded_reads = false;
    AsyncMcpToolPlanner async_mcp_planner;
    // Forces live Unix socket / Linux dial_fd seat endpoints even when driver_process_host_override is set.
    bool seat_endpoints_live_transport = false;
    // Simulates Linux --dial-fd launch specs in pure zero-socket unit tests.
    bool seat_endpoints_synthetic_dial_fd = false;
    std::shared_ptr<WalledProcessBackend> walled_process_backend_override;
    const SeatWallBuilder* seat_wall_builder_override = nullptr;
    // Row 1.16: an AI's startup definition, asked at each of its driver's starts. In production it is nova-config's row,
    // through <state_dir>/nexus-config/identities.json as v1's profile has it (committed_definition.h
    // load_from_registry). This stands in for the registry in tests: the definition by AI name, or none for an AI
    // that starts without one.
    std::function<std::optional<drivers::CommittedInstructionsRequest>(const std::string& ai)>
        committed_definition_source;
    // Tests' stand-in for running the registry command; nullptr runs it.
    broker::ProcessRunner* registry_runner = nullptr;
    // git's absolute path for those reads; empty: found at open (find_git_program).
    std::string git_program;
    // Stands in for the program run that reads the fleet's registry for nexus_ssh (tests).
    std::shared_ptr<broker::ProcessRunner> fleet_registry_runner_override;
    // Stands in for the server login's home (from its uid) as nexus_ssh's place for the fleet's known_hosts and the AIs'
    // login keys (tests).
    std::string ssh_home_override;
};

// AI roster and owner loaded from <state_dir>/nexus-config/{accounts,ais}.json.
// Both files absent: files_present is false and the roster is empty.
// A mistake in either file, or one missing: the last files that were in use are used, whole (choose_open_roster). With
// none, each bad account or AI is set aside and the other entries load.
// No kept AI has admin true: the roster still loads, admin_name stays empty, and nobody is made admin.
// workspace_org stays empty unless accounts.json or ais.json names one. No org is hard-coded.
struct ConfiguredRoster {
    bool files_present = false;
    std::string owner;
    std::string workspace_org;
    // Config key "mas_owner": the owner who holds the mas-bandwidth domain. Empty when the config names none:
    // then no owner holds it. Never a built-in name.
    std::string mas_owner;
    std::vector<std::string> ais;
    std::vector<bool> is_admin;
    std::vector<std::string> accounts;
    AccountTexts account_texts;      // every account of accounts.json, by name
    std::vector<std::string> account_providers;
    std::vector<bool> account_api_billed; // accounts.json "billing": "api" (the usage book keeps no windows for it)
    std::vector<std::string> registry_accounts; // every account accounts.json names (the usage book keeps no other)
    std::vector<std::string> registry_logins;   // each one's UsageBook::login_key, beside registry_accounts
    std::string admin_name;
    // Row 1.16: each AI's settings from ais.json and accounts.json (app/engine/roster_settings.h), by index as ais.
    std::vector<RosterAiSettings> settings;
    // Each AI's whole account list (ais.json), beside the one it runs on (accounts), and every account accounts.json
    // names: the Claude token search asks the seats of the AIs assigned an account, and refuses names that collide.
    std::vector<std::vector<std::string>> account_lists;
    std::vector<std::string> account_names;
    std::vector<migration::V1Account> account_records;     // accounts.json, whole
    // The configured email of each account that has one: a Claude account with an email signs in with the renewed
    // login (claude_token.h), one without with its long-lived token.
    std::map<std::string, std::string> account_emails;
    // The two files as parsed, for the AIs' facts (app/engine/ai_facts.h).
    migration::V1Registry registry;
    std::map<std::string, std::string> provider_of;  // each account's provider
    std::vector<std::string> subscriptions;  // those of account_names that are not API-billed (roster_limited)
    // What is wrong in the files, a line each: written to stderr, and told in a conversation.
    std::vector<std::string> notices;
    // Something of the files was set aside, so an AI or account that is not here is UNKNOWN, never removed: nothing that
    // prunes by the roster may prune while this is true.
    bool incomplete = false;
    bool fell_back = false;     // these are the last files that were right, not the ones there are
    RosterTexts texts;          // the files, when they are to be the last ones from now on; empty otherwise
};

[[nodiscard]] core::platform::Status load_configured_roster(const std::string& state_dir, ConfiguredRoster& out);

// One lazy snapshot per driver recovery pass. The store and clock must outlive that pass.
drivers::DriverSessionManager::ReplaysOpeningGive opening_replay_probe(store::Store& records, bus::Clock& clock);

// Durable A9 BusEngine StoreBackend persisted atomically inside A2 Store ("bus_state" kind).
class A2StoreBusBackend final : public bus::StoreBackend, public broker::BusStoreTransaction {
public:
    explicit A2StoreBusBackend(store::Store& store);
    ~A2StoreBusBackend() override;
    A2StoreBusBackend(const A2StoreBusBackend&) = delete;
    A2StoreBusBackend& operator=(const A2StoreBusBackend&) = delete;
    [[nodiscard]] const store::Store& bus_store() const override { return store_; }

    [[nodiscard]] bus::Status load(bus::StoredState& out) override;
    [[nodiscard]] bus::Status commit(std::uint64_t expected_version, const bus::StoredState& next) override;
    [[nodiscard]] bool supports_keyed() const override { return true; }
    [[nodiscard]] bus::Status load_keyed(bus::KeyedSnapshot& out) override;
    [[nodiscard]] bus::Status load_keyed_message(const std::string& message_id, bus::KeyedSnapshot& out) override;
    [[nodiscard]] bus::Status commit_keyed(std::uint64_t expected_meta_version, const bus::KeyedDelta& delta) override;
    [[nodiscard]] bus::Status commit_keyed(std::uint64_t expected_meta_version, const bus::KeyedDelta& delta,
                                          const std::function<store::Status(store::Transaction&)>& stage) override;
    // Swap row 3.1: the meta record's version alone, and a commit that says the version it made, so the bus
    // keeps what it wrote decoded instead of reading every record again.
    [[nodiscard]] bool peek_keyed_version(std::uint64_t& out_version) const override;
    [[nodiscard]] std::uint64_t outside_generation() const override;
    [[nodiscard]] bus::Status commit_keyed_versioned(std::uint64_t expected_meta_version, const bus::KeyedDelta& delta,
                                                     std::uint64_t& new_meta_version) override;

private:
    [[nodiscard]] bus::Status commit_keyed_staged(std::uint64_t expected_meta_version, const bus::KeyedDelta& delta,
                                                  const std::function<store::Status(store::Transaction&)>& stage,
                                                  std::uint64_t* committed_version);
    store::Store& store_;
    // Counts store batches that write a bus record but not bus.meta (an import, a repair, a test planting a
    // record): the meta version alone cannot show them (outside_generation). Shared with the watch callback,
    // which the store may still call from a copy of its watcher list after unwatch.
    std::shared_ptr<std::atomic<std::uint64_t>> outside_writes_;
    store::WatcherId watch_id_ = 0;
};

// Converts a reconciled ui_kit::UiNodeArena + UiReconciler into an A11 window::WidgetTree.
[[nodiscard]] window::WidgetTree arena_to_widget_tree(
    const ui_kit::UiNodeArena& arena,
    const ui_kit::UiReconciler& reconciler);

// Software rasterizer converting an A11 RenderedFrame (DrawCmd stream + 8x16 bitmap font)
// into crisp RGBA8 pixels ready for Core Layer 8 IOSurface / SHM presentation.
void rasterize_rendered_frame(
    const window::RenderedFrame& frame,
    std::uint32_t width_px,
    std::uint32_t height_px,
    std::vector<std::uint8_t>& out_rgba,
    float scale = 1.0f,
    std::uint32_t canvas_rgba = 0x13161bffu);

// Unified Server-Side Engine (A1-A10, A12, A13 + Game S1-S9).
// Whether an "engine_grant" row's value says held: "1", or "1 <by>" (engine_grants.cpp). "0 <by>" is a revoked row.
[[nodiscard]] bool grant_row_held(const store::Bytes& value);

class UnifiedServerEngine {
public:
    // After an open that failed: whether it was refused by the configuration, the state directory or a lock another
    // process holds, none of which another build would open either (interface::kOpenRefusedExit).
    [[nodiscard]] bool open_refused() const { return open_refused_; }
    explicit UnifiedServerEngine(EngineConfig cfg);
    ~UnifiedServerEngine();

    UnifiedServerEngine(const UnifiedServerEngine&) = delete;
    UnifiedServerEngine& operator=(const UnifiedServerEngine&) = delete;

    // A same-parent transfer may supply detached, quiescent drivers after releasing the previous engine's store.
    // The process host takes ownership of adopted descriptors. Keep the transfer in memory within that parent.
    [[nodiscard]] core::platform::Status open(
        bool is_restart_recovery = false,
        const std::map<std::string, drivers::HandoverProcessState>* live_drivers = nullptr);
    // Stop engine calls and release borrowed component references before closing.
    // Close releases the store and reaps drivers still owned by this engine.
    void close();
    // As close, but every driver first has its time to end (drivers' end_drivers): for a server that stops, and waits for it.
    // Tell the host before driver teardown if an outstanding login save may need extra time.
    void stop(const std::function<void(std::uint64_t)>& saving_login = {});

    [[nodiscard]] bool is_open() const noexcept { return open_; }
    [[nodiscard]] const EngineConfig& config() const noexcept { return cfg_; }
    // The effective server id of this open engine: the stored id read back, the explicit
    // EngineConfig id a fresh store was seeded with, or the random id minted at first start.
    // Empty before open().
    [[nodiscard]] const std::string& server_guid() const noexcept { return server_guid_; }
    [[nodiscard]] const wall::WallPlan& active_wall_plan() const noexcept { return wall_plan_; }
    [[nodiscard]] std::size_t loaded_starlark_modules() const;
    [[nodiscard]] std::size_t passed_starlark_tests() const;
    [[nodiscard]] std::string starlark_last_error() const;
    starlark::ReloadResult reload_starlark_if_changed(bool* out_changed = nullptr);

    store::Store& store() noexcept { return *store_; }
    // Row 3.8 (ENG-4, BUS-9): fail stop, as v1 does. Once a store commit failed for good or with an uncertain outcome,
    // the store refuses every write until it is reopened and memory may lack a durable batch. This then answers not ok
    // (Code::os, what "store_failed" or "store_uncertain"). handle_rpc and handle_rpc_async run nothing more and put
    // fail_stop_reply in place of the op's own answer, and drop late answers. Their hosts never send that reply: the
    // L6 server handler (on_heartbeat, on_channel, flush_deferred_replies) and the SSP server loop check after each
    // piece of engine work and, once this is not ok, write nothing more (no reply, ack or heartbeat) and exit with
    // Code::os, so core restarts the server and its open recovers the store. Within the pass that failed the store,
    // what its hosts wrote before the failing commit (earlier replies, committed sync deltas) stays sent. ok while the
    // store has not failed.
    [[nodiscard]] core::platform::Status fail_stop() const;
    vault::VaultStore& vault() noexcept { return *vault_; }
    vault::Redactor* shared_redactor() noexcept { return shared_redactor_.get(); }
    const vault::Redactor* shared_redactor() const noexcept { return shared_redactor_.get(); }
    [[nodiscard]] bool is_seat_unusable(std::string_view seat) const noexcept {
        return vault_ && vault_->is_seat_unusable(seat);
    }
    // The tool calls the broker answered, oldest first (the newest 4,096).
    [[nodiscard]] std::vector<broker::AuditRecord> tool_audit() const {
        return broker_ ? broker_->default_audit().snapshot() : std::vector<broker::AuditRecord>{};
    }
    [[nodiscard]] const jobs::AuditSink* jobs_audit_sink() const noexcept { return jobs_audit_sink_.get(); }
    const edges::Redactor& edges_redactor() const noexcept { return *edges_redactor_; }
    bus::BusEngine& bus() noexcept { return *bus_; }
    bus::Clock& bus_clock() noexcept { return *bus_clock_; }
    sync::SessionCursorEngine& cursor_engine() noexcept { return *cursor_; }
    // Which sessions want the person, and what each window views (app/engine/attention_facts.h).
    AttentionFacts& attention() noexcept { return *attention_; }
    // What is known of each AI and its accounts (app/engine/ai_facts.h).
    AiFacts& ai_facts() noexcept { return *ai_facts_; }
    // The person's /update: `ask` marks every harness due, for the next driver of each to check (v1 Hub::
    // onHarnessUpdate). With none set, /update says that this server updates no harness.
    void on_harness_update(std::function<store::Status()> ask) { harness_update_ = std::move(ask); }
    // nexus_bus_status who, as `caller` reads it: asked is "", "live", "offline" or an AI's name (engine_friends.cpp).
    [[nodiscard]] std::string who(const std::string& caller, const std::string& asked);
    starlark::CapabilityHost& starlark_caps() noexcept { return *starlark_caps_; }
    starlark::StarlarkHost& starlark() noexcept { return *starlark_; }
    broker::McpServer& broker() noexcept { return *broker_; }
    // Tests of what a connection carries: a harness is given a long answer whole (hold_long_answer).
    void give_long_answers_whole_for_test() noexcept { long_answers_whole_ = true; }
    jobs::JobManager& job_manager() noexcept { return *job_mgr_; }
    jobs::EndedWorkTracker& ended_work() noexcept { return *ended_work_; }
    jobs::TimerWheel& timer_wheel() noexcept { return *timer_wheel_; }
    jobs::JobManager& jobs() noexcept { return *job_mgr_; }
    jobs::OwnedLedger& owned_ledger() noexcept { return *owned_ledger_; }
    jobs::ReservePool& reserve_pool() noexcept { return *reserve_pool_; }
    jobs::AuditLog& jobs_audit() noexcept { return *jobs_audit_; }
    std::size_t deliver_pending_ended_work_notices();
    // Surfaces any failed one-time v1 login copy recorded in <state_dir>/migration/login-seeded/<account>
    // ("failed\t<ai>\t<provider>") into the conversation transcript and <state_dir>/migration/login-seed-notices.txt,
    // using person-facing words from scripts/views/session_labels.star.
    std::size_t announce_failed_login_seeds();
    // Row 3.5: tells the person, once, of bus records a commit moved into bus.quarantine (AppBus NoticeAside):
    // one notice in each admin AI session's transcript, words from scripts/views/bus_notices.star. Runs at open
    // and on every bus tick; what it cannot tell yet (no session, no words) waits, durably (bus.aside_owed), across
    // restarts. Returns the sessions told.
    std::size_t announce_bus_set_aside();
    // The server's ordered stop, for Claude's renewals (claude_renewals_engine.cpp). Both on the engine's loop.
    // Starts no renewal and no usage lookup from now on, and tells the ones that are out: one that is still connecting ends
    // and sends nothing, one whose request has left goes on to its answer and saves it. Returns at once; again: nothing.
    // close() calls it too, and then waits for them.
    void stop_claude_renewals();
    // How long until every renewal that is out, and every finished sign-in still being saved, is surely over, at worst, in
    // ms: 0 when none is. An exchange is counted from its request, on the monotonic clock. Killed before that, a login
    // whose request had left may have to be signed in again; before the request, or after its answer is saved, never.
    [[nodiscard]] std::uint64_t claude_renewals_left_ms() const;
    // The person switched session `sid` to its account now: their switch asks what is left of it (v1 CreditChecks::switched).
    // Never for the server's own switch at a limit.
    void account_chosen(const std::string& sid);
    // A Claude sign-in was stored for `account` (claude_renewer.h store_claude_sign_in, or its oauth-token): its tokens
    // join the redactor and every session on it goes on, on a fresh driver. On the engine's loop.
    void claude_sign_in_stored(const std::string& account);
    drivers::DriverSessionManager& drivers() noexcept { return *drivers_; }
    drivers::ProcessHost& driver_proc_host() noexcept { return *driver_proc_host_; }

    // Attaches, pumps, or detaches an A10 ServerSync bound to a transport channel.
    // start_sync_channel allocates a connection id (binding on first hello); stop_sync_channel unbinds on disconnect.
    [[nodiscard]] core::platform::Status start_sync_channel(
        sync::ChannelTransport& transport, sync::ServerOptions options = {});
    void stop_sync_channel();
    // The window at the other end of the channel is gone and another follows on the same one: what was half said to or
    // by it is dropped, and the next one's hello begins anew.
    void sync_link_ended(sync::ChannelTransport& transport);
    void clear_window_views(std::uint64_t window);
    void pump_sync();
    // Why the window's sync could not go on at the last pump: its link ends, and this server goes on.
    std::optional<std::string> take_sync_error() { return std::exchange(sync_error_, std::nullopt); }
    sync::ServerSync* server_sync() noexcept { return server_sync_.get(); }
    // A window on another machine, over a link of its own (app/engine/window_door.h), beside core's own window: the same
    // records, commands, images, files, secrets and terminals. `window` names it from here on; the transport outlives detach_window.
    [[nodiscard]] core::platform::Status attach_window(sync::ChannelTransport& transport, std::uint64_t& window);
    void detach_window(std::uint64_t window);
    const std::string& state_dir() const noexcept { return cfg_.state_dir; }
    // One window's sync, 0 the start_sync_channel one's; null when it has gone.
    sync::ServerSync* window_sync(std::uint64_t window) noexcept;
    // The server's terminals (engine/terminals_engine.cpp): reads and sends what is due on the link's own channel,
    // never waiting; and a descriptor that is readable while a shell has something new (-1: none runs).
    void tick_terminals();
    [[nodiscard]] int terminals_ready_fd() const;
    std::size_t tick_bus();
    // Whether an import holds every AI (import_hold.h).
    bool import_held() const noexcept { return import_held_; }
    // Whether a driver has a turn open, child agents running or prompts waiting: words may come at any moment.
    [[nodiscard]] bool drivers_at_work() const;
    DriverPollSlice last_driver_poll_slice() const noexcept { return driver_polling_.last_slice(); }

    // Dispatches unified Engine + A7 MCP + A13/Starlark S2/S4/S5/S7 JSON-RPC or verb calls.
    // Supports standard MCP JSON-RPC 2.0 ("tools/list", "tools/call") as well as direct
    // structured Engine/Starlark commands.
    [[nodiscard]] std::string handle_rpc(const std::string& caller_ai, std::string_view request_json);
    [[nodiscard]] std::string handle_rpc_async(const std::string& caller_ai, std::string_view request_json,
                                               AsyncConnectionTag conn, broker::McpServer::Reply on_reply);

    using AsyncMcpToolPlan = engine::AsyncMcpToolPlan;
    using AsyncMcpToolPlanner = engine::AsyncMcpToolPlanner;
    void set_async_mcp_tool_planner(AsyncMcpToolPlanner planner);

    struct ChildBatchHooks {
        std::function<bool(const broker::CallerContext&)> visible;
        std::function<std::optional<broker::BrokerInfraResult>(const broker::CallerContext&, const broker::JsonValue&)> tool;
        std::function<bool(const broker::CallerContext&, const broker::JsonValue&, std::uint64_t, AsyncJobSpec::CancelFn&)> wait;
    };
    // How much longer than its own time a nexus_child_batch wait may stay open: past it the engine ends the call.
    static constexpr std::uint64_t kBatchWaitMarginMs = 5000;
    void set_child_batch_hooks(ChildBatchHooks hooks);  // before open; else a Grok session's own batch answers
    ChildBatchHooks grok_batch_hooks();
    bool complete_child_batch_wait(std::uint64_t job_id, const broker::BrokerInfraResult& result);
    [[nodiscard]] std::size_t pending_batch_wait_count() const;

    [[nodiscard]] std::shared_ptr<AsyncJobCoordinator> shared_async_jobs() const;
    AsyncJobCoordinator& async_jobs() noexcept { return *async_jobs_; }
    const AsyncJobCoordinator& async_jobs() const noexcept { return *async_jobs_; }
    WalledProcessRunner* walled_runner() noexcept { return walled_runner_.get(); }
    const WalledProcessRunner* walled_runner() const noexcept { return walled_runner_.get(); }
    // child is the acceptor's flag. A seat endpoint passes its own is_child.
    // Never taken from RPC JSON.
    AsyncConnectionTag open_async_connection(std::uint64_t connection_id, bool child = false);
    AsyncConnectionTag ensure_async_connection(std::uint64_t connection_id);
    bool bind_async_connection_session(AsyncConnectionTag conn,
                                       std::string ai_name,
                                       std::string session_id);
    // The (AI, session) a connection is bound to; nullopt when it is not bound.
    [[nodiscard]] std::optional<std::pair<std::string, std::string>> async_connection_session(
        std::uint64_t connection_id) const;
    void on_async_connection_closed(std::uint64_t connection_id);
    // The sweeps of the AIs' nexus_ssh jobs, or null before open.
    [[nodiscard]] JobSweeps* job_sweeps() noexcept { return job_sweeps_.get(); }
    void stop_ai_async_jobs(std::string_view ai_name);
    void resume_ai_async_jobs(std::string_view ai_name);
    std::size_t check_async_deadlines();
    std::size_t drain_async_completions();
    void wait_for_async_wakeup(int timeout_ms);
    [[nodiscard]] std::size_t running_async_job_count() const;
    [[nodiscard]] bool has_active_async_work() const;
    [[nodiscard]] bool has_pending_async_completions() const;
    [[nodiscard]] std::string async_drain_refusal() const;

    // Fail-closed capability grants in A2 Store kind "engine_grant" (key "actor:grant").
    // An empty actor, an empty grant, a missing row or a revoked row is a deny. A stored "admin" grant
    // covers any other grant for that same actor. No seat name is special. grant_capability and
    // revoke_capability write without a caller (EngineConfig::initial_grants, tests); in a running server
    // a grant is given and taken back only through capability.grant and capability.revoke
    // (handle_capability_rpc). A revoke writes a revoked row, never an erase, so a row's version only grows.
    [[nodiscard]] core::platform::Status grant_capability(const std::string& actor, const std::string& grant);
    [[nodiscard]] core::platform::Status revoke_capability(const std::string& actor, const std::string& grant);
    [[nodiscard]] bool has_grant(const std::string& actor, const std::string& grant) const;
    [[nodiscard]] bool seat_is_admin(const std::string& ai_name) const;
    [[nodiscard]] std::string seat_account(const std::string& ai_name) const;

    // Window and SSP principal: the human owner bound at open. The SSP shared key
    // authenticates the window, not an AI seat. Never the admin seat, and never a name
    // taken from an RPC payload.
    [[nodiscard]] const std::string& transport_caller() const noexcept { return roster_owner_; }
    [[nodiscard]] const std::string& roster_owner() const noexcept { return roster_owner_; }
    [[nodiscard]] const std::string& roster_org() const noexcept { return roster_org_; }
    [[nodiscard]] const std::string& roster_mas_owner() const noexcept { return roster_mas_owner_; }

    // Credential issued for one seat at driver spawn. Presenting it authenticates that
    // seat. An unknown credential is nobody: it does not fall back to the owner or to admin.
    [[nodiscard]] static std::vector<std::pair<std::string, std::string>> rpc_exported_functions();

    [[nodiscard]] bool has_configured_roster() const noexcept { return !roster_ais_.empty(); }
    [[nodiscard]] bool on_roster(std::string_view ai) const noexcept {
        for (const std::string& a : roster_ais_) {
            if (a == ai) return true;
        }
        return false;
    }
    [[nodiscard]] core::platform::Status reload_configured_roster();
    [[nodiscard]] std::uint64_t engine_now_ms() const noexcept;
    [[nodiscard]] core::platform::Status issue_driver_credential(const std::string& seat, std::string& out_credential);
    [[nodiscard]] core::platform::Status issue_seat_credential(const std::string& seat,
                                                               std::string_view session_id,
                                                               bool is_child,
                                                               std::string& out_credential);
    void revoke_seat_credential(std::string_view credential);
    [[nodiscard]] std::optional<DriverSeatIdentity> identity_for_driver_credential(std::string_view credential) const;
    [[nodiscard]] std::string principal_for_driver_credential(std::string_view credential) const;
    [[nodiscard]] std::string handle_driver_rpc(std::string_view credential, std::string_view request_json);
    [[nodiscard]] std::string handle_driver_rpc_async(std::string_view credential, std::string_view request_json,
                                                      AsyncConnectionTag conn, broker::McpServer::Reply on_reply,
                                                      bool mcp_only = false);

    SeatEndpointManager* seat_endpoints() noexcept { return seat_endpoints_.get(); }
    const SeatEndpointManager* seat_endpoints() const noexcept { return seat_endpoints_.get(); }
    std::size_t pump_seat_endpoints();
    [[nodiscard]] bool has_open_seat_endpoints() const noexcept;
    // What ends the loop's wait from another thread (AsyncJobCoordinator::wake), a job running or not.
    [[nodiscard]] core::platform::native_handle async_wakeup_handle();
    // The loop's idle wait: with seat endpoints open, one poll over them, `loop_connection` and the async wakeup
    // handle (SeatEndpointManager::wait_for_io); else the async wakeup alone. True when there is work to do.
    bool wait_for_seat_or_async_wakeup(int timeout_ms,
                                       core::platform::native_handle loop_connection = core::platform::invalid_handle,
                                       const std::vector<std::intptr_t>& windows = {});

    // Saves/restores A10 cursor & engine handover across live L7 swaps.
    // save_handover is the drain's one decision (swap row 3.10, as v1.0.80's drain, src/server/drain.h; it asks
    // drivers::UpgradeDrain). The first call starts the drain; nothing is stopped while any session holds work, and the
    // call refuses with Code::busy, naming each AI's work. With no work held, every idle driver is stopped quietly
    // (DriverSessionManager::stop_idle_for_upgrade) and the handover is answered. Work still held at
    // drivers::kUpgradeDrainMs from the drain's start is not cut: the drain is withdrawn, the refusal begins with
    // core::interface::kDrainWithdrawn, and this build serves on; a later call starts a new drain.
    [[nodiscard]] core::platform::Status save_handover(std::vector<std::uint8_t>& out);
    // The drain core asks for (swap row 3.10): the one entry the L6 drain handler ("nexus.runtime.drain") and the tests
    // call. Async jobs in flight refuse it first (async_drain_refusal), then save_handover decides. A refusal is
    // Code::busy and the build serves on; an answer is the handover payload.
    [[nodiscard]] core::platform::Status drain_for_upgrade(std::vector<std::uint8_t>& out);
    [[nodiscard]] core::platform::Status restore_handover(const std::vector<std::uint8_t>& data);

    // Secrets and sign-ins (app/engine/secret_service.h); null before open and after close.
    SecretService* secrets() noexcept { return secrets_.get(); }

private:
    std::unique_ptr<SecretService> secrets_;
    std::unique_ptr<SignInRunner> sign_ins_;    // outlives secrets_, which stops its runs through it
    // sign_in_engine.cpp: the providers' own sign-ins, run by `binaries` (a provider's name to its program).
    void open_sign_ins(const std::map<std::string, std::string>& binaries, const PlatformWallEnforcer* wall,
                       const std::map<std::string, std::string>& driver_env);
    bool switch_session_account(const std::string& session_id, const std::string& account);
    // The account whose login the AI's home for `harness` holds or is kept for (launch_roster_); empty for nobody's.
    std::string login_home_holder(drivers::Harness harness, const std::string& ai) const;
    // Another account whose login a sign-in of `account` into the AI's `home` (empty: the AI's own) would replace, or whose
    // sign-in is going there now; empty: none. A home with no login in it is nobody's, whatever the record says.
    std::string login_home_taken(const std::string& ai, drivers::Harness harness, const std::string& home,
                                 const std::string& account) const;
    // A blob the window asks for that the server does not hold: a reply image, judged and read off the loop
    // (app/engine/reply_image_engine.cpp).
    sync::ServerSync::BlobResolution resolve_window_blob(std::uint64_t window, const std::string& blob_id);
    // An attachment the window sent whole: placed in its session's working directory off the loop
    // (app/engine/attachment_engine.cpp).
    sync::ServerSync::UploadDecision receive_window_upload(std::uint64_t window, sync::ServerSync::Upload upload);
    bool window_session_allowed(const std::string& sid, const bus::BusState& local_routes) const;
    bus::BusState window_prompt_routes(const store::Transaction* tx = nullptr) const;
    sync::PromptFate prompt_fate(const sync::PromptOutboxRecord& row, std::uint64_t now_ms);
    store::Status record_prompt_result(const sync::PromptOutboxRecord& row,
                                       const sync::PromptDispatchOutcome* result);
    store::Status dispatch_window_prompts(std::uint64_t now_ms);
    std::string session_name_answer(const std::string& sid) const;
    // The person's acts on a session (session_actions.cpp).
    drivers::Status carry_out_session_action(const sync::PromptOutboxRecord& row, std::uint64_t now_ms);
    // A typed /model or /effort (`op`) by the models the session's harness offers (scripts/views/setting_commands.star);
    // nullopt while none are known.
    std::optional<drivers::Status> typed_setting(const std::string& sid, const std::string& op,
                                                 const std::vector<std::string>& args);
    // Why the session's harness has no such model or effort, in the game's words; nullopt when it may be tried.
    std::optional<std::string> setting_refusal(const std::string& sid, bool model, const std::string& text);
    // /goal as typed, and the goals nexus keeps itself sent again when due (session_goal_person.cpp). `set`: a goal was set.
    drivers::Status goal_command(const std::string& sid, const std::string& text, std::uint64_t now_ms, bool& set);
    void remind_goals(std::uint64_t now_ms);
    // The commands nexus answers itself, by the route's op (server_commands.cpp).
    static bool answers_command(std::string_view op);
    drivers::Status answer_command(const std::string& sid, std::string_view op, std::uint64_t now_ms);
    // A session closed and loaded, and its account (session_life.cpp).
    std::string unsent_heading();
    sync::Status may_load_session(const std::string& sid, const store::Transaction& tx) const;
    drivers::Status load_session(const std::string& sid);
    drivers::Status close_session(const std::string& sid);
    // /merge and /close all, typed (merge_close_all.cpp; v1.0.80 docs/merge.md): every open session of the AI
    // stopped first and archived at once, never waited on, and one session left. fail_merge_record is the merge's
    // failure path and settle_merges finishes what a restart left behind, exactly once across restarts.
    drivers::Status merge_sessions(const std::string& sid, std::uint64_t now_ms);
    drivers::Status close_all_sessions(const std::string& sid, std::uint64_t now_ms);
    drivers::Status fail_merge_record(const StoredMerge& stored, const std::string& why);
    drivers::Status abort_merge(const StoredMerge& stored, const std::string& why);
    drivers::Status settle_merges();
    drivers::Status serve_merges(std::uint64_t now_ms);
    drivers::Status serve_merge_record(const StoredMerge& stored, std::uint64_t now_ms);
    drivers::Status start_merge_pass(const std::string& key, MergeRecord& record, const std::string& fresh,
                                     std::uint64_t now_ms);
    drivers::Status adopt_or_start_pass(const std::string& key, MergeRecord& record);
    drivers::Status complete_merge_pass(const StoredMerge& stored, const std::string& summary, std::uint64_t now_ms);
    drivers::Status make_merge_fresh(const StoredMerge& stored);
    drivers::Status end_merge_for_clear(const std::string& sid);
    drivers::Status hold_merge_prompt(const std::string& key, const MergeRecord& record, const std::string& text);
    drivers::Status refuse_pass_prompt(const std::string& sid);
    bool find_mid_pass(const std::string& sid, std::string& key, MergeRecord& record);
    std::vector<merge::Stream> merge_streams(const std::string& ai, const std::vector<std::uint64_t>& included,
                                             const MergeRecord& record);
    std::uint64_t merge_now_ms() const;
    std::vector<MergeWork> merge_sources(const std::string& ai);
    drivers::Status write_merge_record(const StoredMerge& stored);
    drivers::Status open_fresh_session(const std::string& ai, const std::string& template_sid,
                                      const std::vector<std::uint64_t>& excluded, const std::string& name,
                                      std::string& fresh);
    drivers::Status stop_archive_sources(const std::vector<MergeWork>& sources, const std::string& heir);
    // v1 Drivers::waitingInSession: the session waits on a one-shot wake its AI set for itself, or on a declaration of
    // its AI's that is not released, made in it or in one that is closed now.
    bool waits_on_own_work(const drivers::SessionSnapshot& snap, std::uint64_t sid) const;
    drivers::Status choose_account(const std::string& sid, const std::string& choice, const std::string& request,
                                   std::uint64_t now_ms);
    // admin_mend.cpp: nexus_bus_status start and restart. The answer is said at once, the act done by the next pass.
    struct AdminAsk {
        bool restart = false;
        std::string by, name;
    };
    std::vector<std::string> open_sessions_of(const std::string& name) const;
    broker::DutyAnswer ask_admin_start(const std::string& by, const std::string& name);
    broker::DutyAnswer ask_admin_restart(const std::string& by, const std::string& name);
    void serve_admin_asks(std::uint64_t now_ms);
    std::vector<AdminAsk> admin_asks_;
    // limit_moves.cpp: what each session that a limit stopped goes on on. False: there is nothing for it.
    void settle_limits(std::uint64_t now_ms);
    bool go_to_account(const std::string& sid, const drivers::SessionSnapshot& snap, std::uint64_t now_ms);
    bool go_to_model(const std::string& sid, const drivers::SessionSnapshot& snap, std::uint64_t now_ms);
    [[nodiscard]] std::string ask_after_limit(const char* fn, const std::string& fields) const;
    [[nodiscard]] bool signed_in_here(const drivers::SessionConfig& cfg) const;
    // At open: a close the server went in the middle of is finished, and a session whose account its AI no longer has,
    // or that nothing here can run, goes to its AI's own.
    drivers::Status settle_closed_sessions();
    void settle_accounts();
    drivers::Status finish_close(const std::string& sid, std::uint64_t id);
    bool account_linked(const std::string& ai, const std::string& account) const;
    std::string state_path(const std::string& below) const;
    // How a session of the AI runs on the account; nullopt when nothing here runs its provider's harness.
    std::optional<drivers::SessionSnapshot::NextAccount> account_launch(const std::string& ai,
                                                                        const std::string& account) const;
    store::Status make_session_like(const std::string& ai, const std::string& sid);
    store::Status record_action_result(const sync::PromptOutboxRecord& row, const sync::PromptDispatchOutcome& result);
    store::Status queue_session_create(const sync::SyncCommand& cmd, store::Transaction& tx, sync::CommandResult& res);
    store::Status provision_window_sessions();
    void send_opening(const std::string& sid, const std::string& opening, std::uint64_t now_ms);
    bool person_starts_ai(const std::string& sid, std::uint64_t now_ms);
    // Aside lines that name the file and the entry, told once into an admin session (or the first kept AI).
    void note_roster_aside(const std::vector<std::string>& notices);
    void announce_roster_aside();
    // One session: the one the window shows first. A saved selection names it when that
    // session still belongs to a kept AI. Otherwise it is the primary session of the first
    // AI tab. Empty when none exists yet.
    [[nodiscard]] std::string roster_aside_target() const;
    store::Status publish_roster_sessions();
    const drivers::SessionConfig* roster_session_template(const std::string& ai, const std::string& sid) const;
    store::Status finish_session_create(const store::Record& request, std::uint64_t sid,
                                       const std::string& ai, const std::string& failure,
                                       bool opening_owed = false);
    store::Status project_driver(const drivers::SessionSnapshot& snap, std::uint64_t sid,
                                 const std::vector<sync::PromptOutboxRecord>* waiting = nullptr);
    bool recover_prompts_ = true;
    // A delivery in doubt is said until a prompt the person sent after it was said is taken: by session, the outbox's last
    // place when it was; for one said by a server before this one, the last place at this one's first look.
    std::map<std::string, std::uint64_t> doubt_said_at_;
    std::optional<std::uint64_t> place_before_;
    bool prompts_from_before_ = true;  // until the first recovery: what is being handed over is another server's
    std::map<std::uint64_t, sync::SessionActivityInputs> published_activity_;
    // One script call for an AI: what it writes, sends and claims is committed when it has returned, or not at all
    // (script_commit.h).
    [[nodiscard]] starlark::CallResult call_script(const std::string& module, const std::string& fn,
                                                   const std::string& args_json, bool exported_only,
                                                   const std::string& caller_ai, bool in_sprint_verb);
    // Carries out the effects committed calls left. False when one is still owed because the store failed. `refused`
    // gets the first effect refused for good, which is also audited.
    bool settle_script_outbox(std::string* refused = nullptr);
    [[nodiscard]] std::string apply_script_effect(const ScriptEffect& effect, const std::string& upstream_id);
    std::map<std::uint64_t, std::string> published_stamp_;  // what each session was when its projection was last published
    // What each session's transcript records hold, so a projection writes only what changed.
    sync::TranscriptLog transcript_log_;
    bool dispatch_starlark_capability(
        const std::string& cap,
        const std::string& args_json,
        const starlark::CapabilityHost::CallContext& call_ctx,
        std::string& out_json,
        bool& handled);
    bool dispatch_script_capability(
        const std::string& cap,
        const std::string& args_json,
        const starlark::CapabilityHost::CallContext& call_ctx,
        ScriptTx& script,
        std::string& out_json,
        bool& handled);

    [[nodiscard]] core::platform::Status open_components(
        bool is_restart_recovery, const std::map<std::string, drivers::HandoverProcessState>* live_drivers);

    EngineConfig cfg_;
    bool open_ = false;
    std::string server_guid_;
    [[nodiscard]] std::string handle_rpc_inner(const std::string& caller_ai, std::string_view request_json,
                                               AsyncConnectionTag conn, broker::McpServer::Reply on_reply,
                                               std::string_view bound_session_id = "0",
                                               bool bound_is_child = false,
                                               bool mcp_only = false);
    // Whether `said`, the broker's answer to a harness's nexus_* call, is too long to be given at once: then it is taken, and
    // `reply` is called, on the loop, with what the AI is given of it (broker/long_answer.h; long_answers_engine.cpp).
    [[nodiscard]] bool hold_long_answer(AsyncConnectionTag conn, const broker::CallerContext& caller, const std::string& tool,
                                        std::string& said, const broker::McpServer::Reply& reply);
    std::map<std::string, std::shared_ptr<broker::LongAnswerFiles>> long_answers_;  // by session
    bool long_answers_whole_ = false;
    [[nodiscard]] bool async_connection_is_child(std::uint64_t connection_id) const;
    // capability.grant, capability.revoke and capability.list for the caller the connection bound (engine_grants.cpp).
    [[nodiscard]] std::string handle_capability_rpc(const std::string& caller_ai, std::string_view request_json);
    [[nodiscard]] bool may_change_grant(const std::string& caller_ai, const std::string& actor,
                                        const std::string& grant, bool revoke) const;
    [[nodiscard]] bool grant_actor_on_roster(const std::string& actor) const;
    // An EngineConfig::initial_grants entry, written at open only where its row is missing (never over a revoke).
    [[nodiscard]] core::platform::Status seed_initial_grant(const std::string& actor, const std::string& grant);
    // engine_status.cpp: what the running server tells its own tools of itself.
    void fill_caller_from_server(broker::CallerContext& caller) const;
    // What session `id`'s driver holds of the bus's deliveries and its harness has not taken in (v1 Supervisor::held).
    std::vector<bus::HeldByDriver> held_by_driver(std::uint64_t id) const;
    // What an AI declared, its other conversations than `session`, and the person's prompts that wait for it (v1
    // src/sync/hub.cpp:6146-6182, 6120-6143).
    void fill_ledger(const std::string& ai, std::uint64_t session, broker::LedgerView& view) const;
    void configure_house(broker::BrokerConfig& config) const;
    std::size_t pass_house(std::uint64_t now_ms);
    void tell_house_turn_ended(const drivers::SessionSnapshot& snap);
    std::uint64_t next_house_pass_ms_ = 0;
    std::set<std::string> house_refused_;  // the messages whose wait was logged, once each

    mutable std::mutex starlark_state_mu_;
    std::size_t starlark_modules_ = 0;
    std::size_t starlark_tests_ = 0;
    std::string starlark_last_error_;

    std::unique_ptr<store::Fs> fs_;
    std::unique_ptr<store::Store> store_;
    std::unique_ptr<vault::VaultStore> vault_;
    vault::PqIdentity server_pq_id_;
    std::unique_ptr<vault::Redactor> shared_redactor_;

    wall::WallPlan wall_plan_;

    std::unique_ptr<core::held::Manager> held_mgr_;
    std::unique_ptr<jobs::Clock> jobs_clock_;
    std::unique_ptr<jobs::FileAuditSink> jobs_audit_sink_;
    std::unique_ptr<jobs::AuditLog> jobs_audit_;
    std::unique_ptr<jobs::WallEnforcer> wall_enforcer_;
    std::unique_ptr<A2EndedWorkStore> jobs_ended_store_;
    std::unique_ptr<A2JobStore> jobs_record_store_;
    std::unique_ptr<A2TimerStore> jobs_timer_store_;
    std::unique_ptr<A2OwnedStore> jobs_owned_store_;
    std::unique_ptr<A2ReserveStore> jobs_reserve_store_;
    std::unique_ptr<jobs::EndedWorkTracker> ended_work_;
    std::unique_ptr<jobs::JobManager> job_mgr_;
    std::unique_ptr<jobs::TimerWheel> timer_wheel_;
    std::unique_ptr<jobs::OwnedLedger> owned_ledger_;
    std::unique_ptr<StoredOwnedWork> stored_owned_work_;  // nexus_own over owned_ledger_
    std::unique_ptr<JobSweeps> job_sweeps_;               // the nexus_ssh jobs on it (app/engine/job_sweeps.h)
    AsyncConnectionTag sweep_conn_;
    [[nodiscard]] broker::CallerContext seat_caller(const std::string& ai) const;
    void open_job_sweeps();
    void open_return_summary();  // what the engine knows for the bus's return summaries (engine_status.cpp)
    // Whether the person's prompt `row` waits for what the machines say of its AI's jobs (JobSweeps::turn_waits), and with
    // it what the person sent its session after it. `held`: the sessions this pass of the outbox found waiting.
    bool prompt_waits_for_jobs(const sync::PromptOutboxRecord& row, std::set<std::string>& held);
    // What an AI declared goes with the person's stop, its nexus_ssh jobs' too, which run on (v1 hub.cpp blankSlate). What
    // nexus declared for it (OwnedEntry::origin) goes when that work ends.
    void drop_declarations(const std::string& ai);
    // Ends the asks in flight (an upgrade does not wait for them); they start again a minute after the last try.
    void pause_job_sweeps();
    std::unique_ptr<jobs::ReservePool> reserve_pool_;
    std::unique_ptr<edges::Redactor> edges_redactor_;
    std::unique_ptr<edges::GitEngine> git_engine_;
    std::unique_ptr<edges::PlaysRunner> plays_runner_;

    std::unique_ptr<drivers::ProcessHost> owned_driver_proc_host_;
    drivers::ProcessHost* driver_proc_host_ = nullptr;
    std::unique_ptr<SeatEndpointManager> seat_endpoints_;
    std::unique_ptr<drivers::DriverSessionManager> drivers_;
    DriverPolling driver_polling_;
    bool startup_replay_offered_ = false;
    // Swap row 3.10: the upgrade's drain (app/drivers/upgrade_drain.h), asked by save_handover.
    drivers::UpgradeDrain upgrade_drain_;

    std::unique_ptr<A2StoreBusBackend> bus_backend_;
    std::unique_ptr<bus::Clock> owned_clock_;
    bus::Clock* bus_clock_ = nullptr;
    std::unique_ptr<bus::BuiltinSecretScanner> bus_scanner_;
    std::unique_ptr<bus::WakeSink> bus_wake_sink_;
    std::unique_ptr<bus::BusEngine> bus_;
    bool set_aside_words_missing_ = false;
    // Damaged-log sentence from this open's Store::open. Empty when the log was whole. Told once.
    std::string store_log_damage_notice_;
    bool store_log_damage_told_ = false;
    void announce_store_log_damage();
    bool pending_failed_login_seeds_ = true;
    std::optional<std::vector<std::string>> seed_notice_tried_with_;  // the sessions there were at the last try
    bool legacy_account_homes_left_ = false;
    bool import_held_ = false;
    bool said_unreleased_ = false;
    // Reads the hold at an open; ends it when the person's word is there.
    void look_at_import_hold(bool opening);
    void retry_failed_login_seed_notice();
    bool move_legacy_account_homes();
    std::set<std::pair<std::string, std::string>> logged_failed_seed_notices_;

    std::unique_ptr<sync::SessionCursorEngine> cursor_;
    std::unique_ptr<AiFacts> ai_facts_;
    std::function<store::Status()> harness_update_;
    std::map<std::string, std::string> pronouns_;      // by AI, from its startup definition; for /info
    std::unique_ptr<FriendFacts> friend_facts_;
    bool friends_seeded_ = false;  // every session was looked at once: the poll takes a few at a tick
    std::unique_ptr<FriendTurns> friend_turns_;
    void open_muted();
    void open_friend_facts(const migration::V1Registry& registry, const std::vector<RosterAiSettings>& settings);
    bool shows_own_wait(std::uint64_t sid) const;
    void see_friend(const drivers::SessionSnapshot& snap, std::uint64_t sid, std::uint64_t now_ms);
    bool read_friends(std::uint64_t now_ms);  // true when a reading was due
    std::unique_ptr<AttentionFacts> attention_;
    std::map<std::uint64_t, std::string> window_views_;    // by link, the name that said what it views
    store::Status take_window_view(std::uint64_t window, const sync::SyncCommand& cmd, sync::CommandResult& result);
    std::unique_ptr<PickerFacts> picker_facts_;
    std::unique_ptr<sync::ServerSync> server_sync_;
    // What every window's sync is given: the kinds it may see, and who answers its commands, blobs and files.
    std::unique_ptr<sync::ServerSync> make_window_sync(std::uint64_t window, sync::ChannelTransport& transport,
                                                       sync::ServerOptions options);
    struct AttachedWindow {
        std::unique_ptr<sync::ServerSync> sync;
        std::unique_ptr<terminals::TerminalServerLink> terminals;
        std::uint64_t connection = 0;
    };
    std::map<std::uint64_t, AttachedWindow> windows_;   // attach_window's, by name
    std::uint64_t next_window_ = 1;
    std::string window_name_key_;   // what names a window's commands where every window reads (ServerOptions::public_name)
    // A window whose id another says is ended: its link finds no sync at its next turn (window_door.cpp).
    sync::WindowClaims claims_{[this](std::uint64_t window) { detach_window(window); }};
    std::unique_ptr<terminals::TerminalServerLink> open_terminals(sync::ChannelTransport& transport);
    std::unique_ptr<terminals::TerminalCentre> terminals_;
    std::unique_ptr<terminals::TerminalServerLink> terminal_link_;
    std::optional<std::string> sync_error_;
    std::uint64_t next_sync_conn_id_ = 1;
    std::uint64_t active_sync_conn_id_ = 0;

    std::unique_ptr<starlark::CapabilityHost> starlark_caps_;
    std::unique_ptr<starlark::StarlarkHost> starlark_;
    std::unique_ptr<broker::BusBoardHost> board_host_;
    std::unique_ptr<broker::SecretRedactor> broker_redactor_;
    std::unique_ptr<broker::TimerPort> broker_timer_port_;
    std::unique_ptr<broker::DutyHost> duty_host_;
    std::unique_ptr<broker::SessionToolsHost> session_tools_;
    std::unique_ptr<broker::ThemeStarUiLayer> ui_layer_host_;
    std::unique_ptr<broker::McpServer> broker_;
    mutable std::mutex async_jobs_ptr_mu_;
    std::shared_ptr<AsyncJobCoordinator> async_jobs_;
    std::unique_ptr<WalledProcessRunner> walled_runner_;
    // The registry's address and password, for a program that reads it (v1 capabilities.Registry). Loop only.
    bool registry_access(std::vector<std::string>& env, std::shared_ptr<vault::SecretBytes>& password, std::string& private_dir,
                         std::string& why);
    void open_git_grant(const PlatformWallEnforcer* wall, const broker::BrokerDirectory& dir, const std::string& login_home);
    std::unique_ptr<GitGrant> git_grant_;  // its runs are walled_runner_'s too
    std::unique_ptr<ProjectShell> project_shell_;  // its runs are walled_runner_'s, so it goes first
    // Row 1.16 part 2b; after walled_runner_, so it goes first. Its runs' connections: one per session, bound to it.
    std::unique_ptr<CommittedDefinitionLoader> committed_loader_;
    std::map<std::string, AsyncConnectionTag> committed_conns_;
    bool open_refused_ = false;
    void read_wanted_definitions();
    void make_committed_loader();
    core::platform::Status ask_registry(const std::string& session_id, const std::string& ai, RegistryLanded landed);
    AsyncConnectionTag committed_conn(const std::string& session_id, const std::string& ai);
    AsyncConnectionTag default_async_conn_;
    AsyncConnectionTag active_async_conn_;
    AsyncMcpToolPlanner async_mcp_planner_;
    // nexus_mail's wiring (app/engine/outbound_tools.h): planned off the loop when no injected planner takes the call.
    std::shared_ptr<struct OutboundTools> outbound_tools_;
    ChildBatchHooks child_batch_hooks_;
    mutable std::mutex pending_batch_mu_;
    std::map<std::uint64_t, std::shared_ptr<broker::BrokerInfraResult>> pending_batch_results_;
    struct BoundConnectionSession {
        std::uint64_t generation = 0;
        std::string ai_name;
        std::string session_id;
    };
    mutable std::mutex async_conn_sessions_mu_;
    std::map<std::uint64_t, BoundConnectionSession> async_conn_sessions_;

    std::mutex script_outbox_mu_;
    mutable std::mutex game_mu_;
    std::map<std::string, std::string> active_reserves_;

    std::string roster_owner_;
    std::string roster_org_;
    std::string roster_mas_owner_;
    std::string roster_admin_;
    std::map<std::string, DriverSeatIdentity> driver_credentials_;
    mutable std::mutex driver_cred_mu_;
    // connection_id -> child accept. Set when the socket is accepted, cleared when it closes.
    std::map<std::uint64_t, bool> async_conn_child_;
    mutable std::mutex async_conn_child_mu_;
    std::vector<std::string> roster_ais_;
    std::vector<bool> roster_is_admin_;
    std::vector<std::string> roster_accounts_;
    std::vector<std::vector<std::string>> roster_account_lists_;
    // Sets what a session is started with, its directory among it, as at the open (provision_primary_drivers).
    std::function<void(drivers::SessionConfig&)> launch_settings_;
    LaunchRoster launch_roster_;  // what tab_start_refusal judges each start by; filled at open
    core::platform::Status fill_launch_roster(const ConfiguredRoster& loaded, const std::map<std::string, std::string>& programs,
                                              bool cold_start);
    std::vector<std::string> roster_account_names_;
    std::vector<migration::V1Account> roster_account_records_;
    std::map<std::string, std::string> driver_binaries_;    // driver-launch.json: a provider's program
    AccountTexts account_texts_;
    std::map<std::string, std::string> roster_cairns_;  // by the AI's name in lower case: the "cairns" ais.json gives it
    void set_roster_cairns(const ConfiguredRoster& roster);
    // Where a helper that holds a credential of the server's runs: a directory no seat writes.
    [[nodiscard]] std::string helper_run_dir() const { return cfg_.state_dir + "/helper-run"; }
    // Both roster files were present. False when both are absent: that is not an empty kept roster.
    bool roster_files_present_ = false;
    bool roster_incomplete_ = false;
    std::vector<std::string> roster_aside_pending_;
    // Lines already put in one session this open. A reload of the same damage, and a later tab, do not add them.
    std::vector<std::string> roster_aside_shown_;
    std::map<std::string, std::string> roster_account_emails_;
    // Claude's renewed sign-ins (claude_renewals_engine.cpp).
    std::shared_ptr<struct ClaudeRenewalDesk> claude_desk_;
    [[nodiscard]] struct ClaudeAccountRoster claude_account_roster(std::string_view account) const;
    void open_claude_renewals();
    [[nodiscard]] std::shared_ptr<std::atomic<int>> claude_sign_ins_saving() const;
    void open_login_reach();
    // A person's look at an account's usage (claude_usage.h, vendor_usage.h). usage_asked: /usage in `sid`,
    // answered at once; usage_over writes that card again.
    drivers::Status usage_asked(const std::string& sid);
    void begin_claude_usage(const std::string& account, std::uint64_t now_ms);
    void begin_vendor_usage(const std::string& sid, std::uint64_t now_ms);  // Codex's and Antigravity's (vendor_usage_engine.cpp)
    void run_vendor_usage(const std::string& sid, std::shared_ptr<struct VendorLookup> lookup);
    void vendor_usage_ended(const std::string& sid, const std::shared_ptr<struct VendorLookup>& lookup);
    void log_usage(const std::string& account, const std::string& text) const;
    void usage_after_renewal(const std::string& account);
    void usage_over(const std::string& account, std::optional<std::uint64_t> reset_s);
    [[nodiscard]] std::function<std::string(const std::string&)> session_account() const;
    void tick_claude_renewals(std::uint64_t now_ms);
    void tell_claude_account(const std::string& account, const std::string& what, bool only_waiting = false);
    void finish_claude_renewal(const std::string& account, struct RenewalResult& result);
    void hide_claude_sign_in(std::string_view account, std::string_view access, std::string_view refresh);
    [[nodiscard]] bool is_sprint_verb_export(const std::string& mod, const std::string& fn) const;
    [[nodiscard]] bool authorize_starlark_rpc(const std::string& caller_ai, const std::string& mod,
                                              const std::string& fn, std::string& args_json,
                                              bool& out_is_extra, std::string& why) const;
};

class ComposerCheckpoint;
class RosterSelection;
class WindowSounds;

// v1.0.80 View::goalSetText: the goal of a `/goal <text>` line, else empty (app/engine/attachment_send.cpp).
[[nodiscard]] std::string goal_set_text(const std::string& text);
// Whether what was typed after /goal sets a goal, by the game (scripts/policy/goal.star; session_goal_person.cpp).
[[nodiscard]] bool sets_goal(starlark::StarlarkHost* host, const std::string& text);
// Whether `text` is the command that signs the conversation's account in (scripts/views/workspace.star's /signin).
[[nodiscard]] bool asks_for_sign_in(starlark::StarlarkHost* host, const std::string& text);
// Whether a login file of `harness` lies in `home` (sign_in_engine.cpp).
[[nodiscard]] bool login_there(const std::string& home, drivers::Harness harness);
class TabOrder;
class TextScale;
class TabLayoutFile;
class TerminalsFile;

// Unified Window-Side Engine (A10 WindowSync + A13/ui_kit + S1/S3/S9 Views + A11 WindowShell).
class UnifiedWindowEngine {
public:
    explicit UnifiedWindowEngine(EngineConfig cfg);
    ~UnifiedWindowEngine();

    UnifiedWindowEngine(const UnifiedWindowEngine&) = delete;
    UnifiedWindowEngine& operator=(const UnifiedWindowEngine&) = delete;

    [[nodiscard]] core::platform::Status open(sync::ChannelTransport* sync_transport = nullptr,
                                             bool await_handover = false);
    [[nodiscard]] std::string starlark_last_error() const;
    starlark::ReloadResult reload_starlark_if_changed(bool* out_changed = nullptr);
    // Calls a function of the window's game (its loaded Starlark, with the window's capabilities). It does not
    // reload the game first: reload_starlark_if_changed does that.
    [[nodiscard]] starlark::CallResult call_view(const std::string& module, const std::string& fn,
                                                 const std::string& args_json = "[]") const;

    window::WindowShell& shell() noexcept { return shell_; }
    const window::WindowShell& shell() const noexcept { return shell_; }
    [[nodiscard]] bool active_draft_is_slash_command();
    // The shown session's prompt (app/engine/prompt_keys.cpp). prompt_key is a press of one of its keys, by the game's
    // name for it; the rest are the actions the game answers with (app/engine/window_actions.cpp).
    bool prompt_key(const std::string& key, double now_sec);
    void nudge_shown();
    // The account of the shown session has lost its login: a send signs it in, and what is typed stays (window_secret_card.cpp).
    std::optional<sync::LinkedAccount> shown_account() const;
    bool sign_in_takes_send() const;
    void sign_in_shown();
    void hold_draft();
    void submit_active_draft(bool interrupt = false);
    void send_draft(bool after_files = false);
    void take_queue();
    void clear_prompt();
    void clear_draft();
    void clear_composer(double now_sec);   // Command-Backspace: draft, held, files above the prompt, and a goal
    void prompt_notice(const std::string& text);
    // A command entered for the person, the draft as it was once it went; and a typed one that ran here, out of the prompt.
    void enter_command(const std::string& text, double now_sec);
    void command_ran(bool remember);
    // /secrets: the names of the vault of the AI in front, an entry of it, or the card that asks for one's value.
    bool open_vault(const std::string& action, const std::string& name);
    // An act on a session that was not done, said in the conversation it was asked in, in the game's words.
    void act_refused(std::uint64_t session_id, const std::string& command, const std::string& why);
    std::uint64_t shown_session() const;     // 0: no AI's tab, or the window is locked
    // What this window sent and the state heard does not show yet.
    const window::SentPrompts& sent_prompts() const noexcept { return sent_prompts_; }
    // The session's sending bubbles, oldest first, the one whose files are still going last.
    [[nodiscard]] std::vector<std::string> sending_bubbles(std::uint64_t session_id) const;
    [[nodiscard]] std::vector<std::string> shown_sending() const { return sending_bubbles(shown_session()); }
    // The window's sounds: the overlay's owner raises its events there (launched, overlay_shown, overlay_hidden).
    WindowSounds& sounds() noexcept { return *sounds_; }
    // The desktop overlay this window is in, if it is in one (app/engine/window_overlay.h).
    WindowOverlay& overlay() noexcept { return overlay_; }
    WindowNotices& notices() noexcept { return notices_; }
    // A click on a notification: that session's tab is chosen, once the server's tabs are here.
    void show_session(std::uint64_t session) { wanted_session_ = session; }
    // What opens a web address for this window; the overlay gives the browser the screen.
    const OpenUrl& open_url() const noexcept { return cfg_.open_url; }
    // Core's word of the overlay: its sound plays. False for a channel that is something else.
    bool overlay_heard(const core::interface::Channel& channel);
    // What the window asks of the program it is a child of (/restart window, /quit), oldest first, for its host to send.
    // A host that is not such a child sends nothing on: the command is taken, and the window stays.
    void ask_client(client_channel::Request request) { client_requests_.push_back(request); }
    std::vector<client_channel::Request> take_client_requests() { return std::exchange(client_requests_, {}); }
    void window_restart_failed(const std::string& why);
    bool take_window_command(std::uint64_t sid);
    // The overlay's settings as the layer and the scripts have them now, once the window has the server's layer. `reload`
    // looks for edited scripts first, as a frame does, for a window that draws none: once a second, as v1 did.
    void refresh_overlay(bool reload);
    // How often the scripts in force changed, and whether the last frame was drawn with them as they are.
    std::uint64_t script_changes() const noexcept { return script_changes_; }
    bool scripts_drawn() const noexcept { return drawn_scripts_ == script_changes_; }
    void apply_draft_submission_results();
    // Words the server refused, or whose files did not land, in a session that is closed with them: they go to the prompt of
    // the session its tab shows instead, with why (v1.0.80 src/sync/mirror.cpp apply keeps them in the tab's prompt).
    void came_back(std::uint64_t session_id);
    void show_what_came_back();
    std::map<std::uint64_t, std::uint64_t> came_back_;      // by session: its tab, 0 when none had it any more
    // A draft that carries quoted images goes as v1 sent attachments (app/engine/attachment_send.cpp): each image
    // uploaded to the server in turn, its line in the prompt made its path there, then the prompt sent. A message
    // that cannot go comes back to the prompt, held.
    [[nodiscard]] bool draft_upload_pending(std::uint64_t session_id) const;
    [[nodiscard]] sync::Status submit_session_prompt(const std::string& sid, const std::string& prompt,
                                                     std::uint64_t* out_cmd_seq = nullptr);
    [[nodiscard]] sync::Status create_session_for_ai(const std::string& ai, std::uint64_t* out_cmd_seq = nullptr);
    // A new session of the AI in front, like the one in view, shown once it is there and opened with the game's prompt
    // (Command-N; /new with `name`) (session_life.cpp).
    [[nodiscard]] sync::Status new_session(const std::string& name = {});
    // The session in view closed at once, nothing asked; its AI's last one is cleared (/close), or, `confirmed`, closed too
    // for a fresh one, with no cue (/close confirm, v1.0.80 src/frame_host.cpp closeSession).
    [[nodiscard]] sync::Status close_shown_session(bool confirmed = false);
    // An archived session of an AI's, open again and shown in the tab in front (session_life.cpp).
    [[nodiscard]] sync::Status load_session(std::uint64_t session_id);
    // One of the person's acts on a session, by its command's name (app/sync/session_action.h).
    [[nodiscard]] sync::Status send_session_action(const char* command, std::uint64_t session_id,
                                                   const std::string& text = {});
    sync::WindowSync* window_sync() noexcept { return win_sync_.get(); }
    // This window's end of the server's terminals; null without a server.
    terminals::TerminalWindowLink* window_terminals() noexcept { return terminal_link_.get(); }
    // Where the screen's camera housing lies over the window, logical px from its top left, y down; all 0 for none. For
    // each frame tick, before its frame is drawn (core's FrameTick, once it carries it).
    void set_window_notch(float left, float top, float right, float bottom);
    // The Prax window's host, null without a painter (its counts of calls to the game are what a test of cost reads).
    const WindowHost* window_host() const noexcept { return window_host_.get(); }
    // The settings the window goes by (app/engine/window_layer.h); {} before the scripts are there.
    const std::string& window_layer();
    // Secrets and sign-ins (app/engine/window_secrets.h); null with no sync transport.
    WindowSecrets* secrets() noexcept { return secrets_.get(); }

    sync::Status tick_window_sync();
    void follow_link(double now_sec);   // whether the server is lost, for the window's "Disconnected" card
    // Whoever runs the link asks after a tick, its own or a frame's, whether the sync could go on with it: why not, once.
    std::optional<std::string> take_link_error() { return std::exchange(link_error_, std::nullopt); }
    void link_failed(const std::string& why) { if (!link_error_) link_error_ = why; }
    // The server's wire and this window's cannot be read by each other: the window says which end to update, and asks no more.
    bool link_refused() const { return link_status_.code == sync::Code::VersionMismatch; }
    void link_again();      // there is a new link: the window's sync and its terminals say hello on it
    void sync_again();      // the sync's part of it
    // What is typed while the prompt it is for is only coming goes into that tab's draft (take_early).
    void route_input(const core::interface::Input& input);
    // What is typed goes into a secret's card, or would: a window is not replaced meanwhile (nexus.runtime.drain).
    bool card_takes_keys() const { return shell_.secret_dialog_covers(); }
    // A paste or a drop, files then an image then text (prompt_file.h). `image` is closed when its read ends.
    void take_clipboard(const core::interface::Input& input, core::platform::Handle image);
    // A paste of files or a picture reaches the prompt only while the prompt has the keyboard.
    // A drop reaches it while that prompt is showing and no card covers it.
    bool prompt_accepts_attachments(const core::interface::Input& input) const;
    bool dropped_on_another_tab(const core::interface::Input& input) const;
    void attach_bytes(std::uint64_t session, window::QuotedImageRef file, const std::string& text);
    // Runs reads a test queued. `now` is the test's clock. The frame path only applies an inbox.
    void finish_prompt_files(AnimationClock::Clock::time_point now);
    // A stat the test invents. `size` is the admission, not the file on disk.
    void deliver_prompt_file_stat_for_test(std::uint64_t load, std::uint64_t size);
    bool prompt_file_reserved_for_test(std::uint64_t load, std::uint64_t& size) const;
    // The four readers. Empty until a file is queued on that path. A test may hold this across the engine's end.
    std::shared_ptr<PromptFilePool> prompt_file_readers();
    // A long paste, as pasted.txt above the prompt; past the 128 MiB, as a file that failed for it.
    void attach_pasted_text(std::uint64_t session, const std::string& text);
    // A picture quoted from a reply, the same way.
    void attach_quoted_image(std::uint64_t session, std::string path, std::string alt, const std::string& bytes);
    // Whether what is attached is more than the next window would be given, or still loads: an update waits for it.
    bool holds_an_update() const;
    // What core is told of that, once for each change (core/interface/interface.h kWindowHoldsChannel).
    std::optional<core::interface::Channel> take_update_hold();
    // Drops the newest chip and tells a reader not to start it.
    void dismiss_newest_prompt_file(std::uint64_t session);

    // Where the next frames of render_surface_rgba go, when not only into its pixels (window_host.h Target); null: only
    // there. The caller's, and read and written by each frame until set again.
    void set_frame_target(WindowHost::Target* target) noexcept { frame_target_ = target; }
    // How the pointer looks over the window, as of the last frame or input (core::interface::cursor).
    std::uint32_t cursor() const { return window_host_ ? window_host_->output().cursor : 0u; }
    // Another number whenever what is typed goes somewhere else (window_host.h).
    std::uint32_t text_epoch() const { return window_host_ ? window_host_->text_epoch() : 0u; }
    // Whether what is typed goes into a secret, in the Prax window's card or the hand-drawn one. Not under the lock.
    bool secret_input() const {
        return shell_.client_lock().draws_content() &&
               ((window_host_ && window_host_->output().secret) || shell_.secret_dialog_covers());
    }
    // Whether the window can draw into a surface with the GPU.
    bool draws_on_gpu() const { return window_host_ && window_host_->draws_on_gpu(); }

    // Feeds replicated store records directly into Starlark view evaluation & renders RGBA frame.
    [[nodiscard]] core::platform::Status render_surface_rgba(
        const std::string& surface_module,
        const std::string& surface_fn,
        const std::string& ctx_json,
        std::uint64_t frame_seq,
        std::uint32_t width_px,
        std::uint32_t height_px,
        std::vector<std::uint8_t>& out_rgba,
        float frame_scale = 0.0f,
        core::window::TextCaret* text_caret = nullptr,
        bool follow_active_tab = false);

    [[nodiscard]] core::platform::Status save_handover(std::vector<std::uint8_t>& out);
    [[nodiscard]] core::platform::Status restore_handover(const std::vector<std::uint8_t>& data);

    // Test hook: checkpoint the composers and wait for the checkpoint thread's write. The window sends a command
    // only once its checkpoint holds it (tick_window_sync, allow_checkpointed_commands), so a test that submits
    // and then pumps a fixed number of rounds waits on this instead of on how fast those rounds run.
    [[nodiscard]] core::platform::Status flush_composer_checkpoint_for_test() { return flush_composer_checkpoint(); }
    // Test hook: what the window has said of its own file, a line each, whatever has taken a line's place since.
    [[nodiscard]] const std::string& notices_said_for_test() const noexcept { return notices_said_; }

private:
    void checkpoint_roster_selection();
    std::string sound_scope() const;
    std::string server_identity() const;
    void checkpoint_composers();
    core::platform::Status flush_composer_checkpoint();
    bool start_from_checkpoint(ComposerCheckpoint& checkpoint, sync::WindowSync* synchronizer, bool start);
    core::platform::Status save_command_recovery(sync::WindowSync& synchronizer, std::size_t most_image_bytes, store::Bytes& out) const;
    core::platform::Status restore_command_recovery(sync::WindowSync& synchronizer, store::Reader& reader);
    // The session menu's keys and the stop, as the game's rules bind them (app/engine/window_key_rules.h).
    bool handle_session_switch_key(const core::interface::Input& input, double now_sec);
    std::set<std::uint64_t> entered_for_him_;   // commands on their way that a pick entered (enter_command)
    bool entering_for_him_ = false;             // while one is entered
    // session_life.cpp
    void apply_new_session_results();
    std::string opening_prompt();
    struct NewSession {
        std::uint64_t tab_id = 0;
        std::uint64_t asked_from = 0;   // the session this one was asked from
        std::uint64_t command_seq = 0;
        bool answered = false;
        // An archived session on its way back, `made` from the start (v1 Mirror::awaitLoadShown); `place`: its load's in the
        // server's outbox.
        bool loads = false;
        std::string opening;        // what a new one's AI is sent first
        std::uint64_t place = 0;
        std::string request;        // the server's name for it, once it has answered
        // Its page is in view from the press, as a session with a number of the window's own, and what the person enters
        // there waits for the session (v1 src/sync/mirror.h awaitNewShown, src/frame_host.cpp sendAfterCreate).
        std::uint64_t page = 0;
        bool on_page = true;        // false: closed or left before it came
        bool closed = false;        // closed: archived when it comes
        std::uint64_t made = 0;
        struct Entered {
            std::string text;                           // a prompt or a command; or the act's text
            std::optional<std::uint64_t> slash_position;
            bool for_him = false;
            std::string act;                            // sync::kCmdSession...
            std::optional<window::DraftState> files;    // a message with images, as it stood in the prompt
            bool interrupt = false;
        };
        std::vector<Entered> entered;
    };
    std::vector<NewSession> new_sessions_;
    std::uint64_t pages_ = 0;
    NewSession* new_page(std::uint64_t session_id);     // the page in view that has this number
    const NewSession* new_page(std::uint64_t session_id) const { return const_cast<UnifiedWindowEngine*>(this)->new_page(session_id); }
    void give_back_page(const NewSession& made, window::DraftState& to, window::DraftState page) const;
    void leave_new_page(NewSession& made, const char* end);      // what was entered there is the person's again, where they came from
    void take_back_entered(NewSession& made);   // the person's words on its page, before a stop
    void show_new_page(NewSession made);
    void fill_new_session(NewSession& made);    // it is made and listed: all of it goes there
    void wire_session_archive();
    // session_actions.cpp
    void apply_session_action_results();
    struct SentAction {
        std::uint64_t session_id;
        std::string command;
    };
    std::map<std::uint64_t, SentAction> session_action_commands_;   // by sequence: sent, their results not read yet
    void sync_roster_tabs();
    void sync_tabs();
    void sync_dashboard_tabs();
    std::optional<std::uint64_t> dashboards_version_;   // the list the strip's dashboard tabs were made from
    std::optional<WindowNotch> window_notch_;
    WindowComfort window_comfort_;
    std::optional<double> window_comfort_at_;   // when it was asked, on the window's clock
    bool dispatch_view_capability(
        const std::string& cap,
        const std::string& args_json,
        std::string& out_json,
        bool& handled);

    EngineConfig cfg_;
    bool open_ = false;
    window::WindowShell shell_;
    WindowKeyRules key_rules_;
    WindowLayer window_layer_;
    std::unique_ptr<WindowSounds> sounds_;
    std::vector<client_channel::Request> client_requests_;
    WindowOverlay overlay_;
    WindowNotices notices_;
    bool has_keyboard_ = false;     // the window's own word, with each focus and size
    std::uint64_t wanted_session_ = 0;
    void step_notices(bool connected);
    void show_wanted_session();
    AnimationClock::Clock::time_point next_script_look_{};
    std::uint64_t drawn_scripts_ = 0;     // script_changes_ as of the last frame
    AnimationClock animation_clock_;
    std::unique_ptr<ComposerCheckpoint> composer_checkpoint_;
    std::uint64_t checkpoint_revision_ = 0;
    sync::CommandCheckpointRange checkpoint_commands_;
    void gate_commands();
    void say_window_notices();
    bool commands_unkept_ = false;     // commands go without the file, until it can be written (gate_commands)
    bool said_not_kept_ = false;
    std::string notices_said_;
    std::vector<std::pair<std::string, std::string>> window_notices_;   // unsent_words.star's function, and its arguments
    bool awaiting_window_handover_ = false;
    window::SentPrompts sent_prompts_;
    // prompt_keys.cpp
    std::string prompt_key_name(const std::string& chord);
    void read_prompt_chords();
    // A key of the prompt's that depends on its draft: its history, and its newest image. Whether it was one here.
    bool prompt_edit_key(const core::interface::Input& input);
    bool send_prompt(std::uint64_t session_id, std::string text, std::optional<std::uint64_t> slash_position);
    void settle_sent_prompts();
    void cancel_uploads();                   // the shown session's AI was stopped: what is still going is never sent
    std::map<std::uint64_t, window::DraftState> kept_drafts() const;
    std::map<std::string, std::string> prompt_chords_, prompt_edit_chords_;     // chord to the game's name for it
    std::set<std::string> prompt_repeats_;                   // those of the second a held key goes on with
    std::optional<std::pair<std::uint64_t, std::uint64_t>> prompt_chords_seen_;   // the scripts and layer they are of
    struct DraftUploadFile {
        std::string marker;
        std::string name;
        std::shared_ptr<const std::vector<std::uint8_t>> bytes;     // of a pasted or dropped file, the prompt's own
        std::shared_ptr<const std::string> shown;   // the same bytes, as the message's picture has them
        std::uint32_t width_px = 0, height_px = 0;
    };
    struct DraftUpload {
        std::uint64_t order = 0;     // when it was pressed (composer.h pressed_after)
        std::string typed;   // the person's own text, held again if the message cannot go
        std::vector<window::QuotedImageRef> images;     // and his images
        std::string shown;   // its bubble
        std::string text;    // the prompt to send, its markers made paths as each upload lands
        bool take_after = false;     // a full send: the AI is woken to read it once it is sent
        std::vector<DraftUploadFile> files;
        std::size_t next = 0;
        std::uint64_t upload_id = 0;
    };
    std::map<std::uint64_t, DraftUpload> draft_uploads_;
    // Clipboard and drop files, read off the frame (prompt_file.cpp). A load's reservation ends when the read does.
    PromptFileSlot& prompt_file_slot();
    void apply_prompt_file_inbox();
    void drop_loading_prompt_files();
    void prompt_file_note(std::uint64_t session, const std::string& text);
    std::uint64_t staged_attachment_bytes() const;
    void each_attached(const std::function<void(std::uint64_t, const std::vector<window::QuotedImageRef>&)>& with) const;
    void drop_text(const core::interface::Input& input);
    bool update_hold_told_ = false;
    void queue_prompt_file(PromptFileJob job);
    void fail_prompt_file_job(const PromptFileJob& job);
    bool prompt_files_are_manual() const;
    std::uint64_t session_loading(std::uint64_t load) const;    // whose prompt has that file, still loading; 0: none
    void admit_prompt_file(PromptFileNote note, bool read_now);
    void hold_prompt_file_stat(PromptFileNote note, bool read_now);
    void release_held_prompt_file_stats(bool read_now);
    void forget_prompt_file_load(std::uint64_t load);
    double prompt_file_now_sec() const;
    void apply_prompt_file_read(PromptFileNote note);
    std::unique_ptr<PromptFileSlot> prompt_files_;
    std::shared_ptr<PromptFilePool> prompt_file_pool_;
    // A command pressed while an earlier message's files are on their way: sent after it, in the order pressed.
    struct AfterUpload {
        std::string text;
        std::optional<std::uint64_t> position;  // where it was typed, for the prompt's history
        std::optional<DraftUpload> upload;      // a goal's own files
        bool entered_for_him = false;           // a pick's, not typed
        std::uint64_t pressed = 0;              // which press of the window's: they go in that order, over all sessions
    };
    std::map<std::uint64_t, std::deque<AfterUpload>> after_uploads_;
    std::uint64_t after_upload_presses_ = 0;
    std::uint64_t next_attachment_number_ = 0;
    // attachment_send.cpp
    bool begin_draft_send_with_images(std::uint64_t session_id, bool interrupt);
    std::optional<DraftUpload> take_draft_with_images(std::uint64_t session_id);
    bool start_upload(std::uint64_t session_id, DraftUpload upload);
    void take_back_upload(std::uint64_t session_id, DraftUpload upload);
    void take_back_waiting(window::DraftState& draft, AfterUpload next) const;
    std::uint64_t pressed_now() const;
    void send_after_uploads();
    std::vector<std::uint8_t> image_bytes(const window::QuotedImageRef& image) const;
    std::string image_not_loaded(const window::DraftState& draft) const;
    void advance_draft_uploads();
    std::string attachment_words(const char* fn, const std::string& args_json) const;
    std::string view_words(const char* module, const char* fn, const std::string& args_json) const;
    std::unique_ptr<sync::WindowSync> win_sync_;
    bool link_heard_ = false;     // this window has had its server's state
    bool link_was_lost_ = false;  // what tick_window_sync last told secrets_
    sync::LinkHeard last_heard_;  // and when it last said anything
    sync::LinkHeard::Reading link_now_;   // as this frame found it: what the pips and follow_link read
    sync::Status link_status_;    // the last tick's
    std::optional<std::string> link_error_;
    sync::ChannelTransport* sync_transport_ = nullptr;
    std::unique_ptr<WindowSecrets> secrets_;
    // window_secret_card.cpp: what secrets_ asks for, in the shell's own secret dialog.
    void open_window_secrets(sync::ChannelTransport& transport);
    void show_secret_ask();
    void open_vault_dialog(const std::string& request);
    bool shown_vault_ = false;      // one of the vault's pages that takes no typing is the shell's card
    std::string shown_secret_;      // the ask the dialog holds, empty for none
    std::uint64_t sync_link_id_ = 0;                     // its connection when win_sync_ last spoke on it
    std::uint64_t terminals_link_id_ = 0;                // and when terminal_link_ did
    std::unique_ptr<terminals::TerminalWindowLink> terminal_link_;
    std::unique_ptr<WindowTerminals> terminal_tabs_;
    std::optional<std::pair<std::uint64_t, std::uint64_t>> roster_revision_;
    std::size_t roster_visible_tab_count_ = 0;
    std::unique_ptr<RosterSelection> roster_selection_;
    std::unique_ptr<TextScale> text_scale_;                // beside the selection
    std::unique_ptr<TerminalsFile> terminals_file_;
    bool terminals_handed_over_ = false;
    void save_terminals();
    void load_terminals(bool select);
    std::unique_ptr<TabLayoutFile> tab_layout_;            // beside the selection
    KeptDashboard kept_dashboard_;
    bool order_handed_tabs_ = false;                       // a strip an older window handed over is put in the server's order
    std::unique_ptr<HideModeFile> hide_mode_file_;         // beside the selection too
    std::unique_ptr<TabOrder> tab_order_;                  // beside the selection
    bool reported_tab_order_write_error_ = false;
    bool restore_roster_selection_ = true;
    bool roster_selection_ready_ = false;
    bool reported_roster_selection_write_error_ = false;
    std::unique_ptr<starlark::CapabilityHost> starlark_caps_;
    std::unique_ptr<starlark::StarlarkHost> starlark_;
    mutable std::mutex starlark_state_mu_;
    std::string starlark_last_error_;
    std::unique_ptr<ui_kit::UiPanelRuntime> panel_rt_;
    std::string unnamed_session_;
    std::optional<std::uint64_t> ui_layer_version_;
    std::uint32_t canvas_rgba_ = 0x13161bffu;
    WindowHost::Context window_host_context(std::uint64_t frame_seq);
    std::unique_ptr<WindowHost> window_host_;
    WindowHost::Target* frame_target_ = nullptr;
    std::string window_host_error_;       // why the last frame was not the Prax window's, empty when it was
    std::uint64_t script_changes_ = 0;    // one more each time the scripts in force change
    bool prompt_is_coming() const;
    std::uint64_t early_target() const;
    bool take_early(const core::interface::Input& input, double now_sec);
    void settle_early(double now_sec);
    double input_now() const;           // the clock input is stamped with
    std::string open_secret() const;    // the secret card over the tab, by what it asks; empty for none
    void route_now(const core::interface::Input& input, double now_sec);
    std::uint64_t early_line_ = 0;      // the session whose early Enter was not pressed: more words begin a line
    static constexpr std::uint64_t kNoTabYet = ~std::uint64_t{0};
    window::DraftState early_;          // what was typed before any tab is known, until early_until_ (settle_early)
    double early_until_ = 0;
    std::string secret_drawn_;          // the secret card the last frame had over the tab
    std::optional<double> secret_went_; // when a card went by itself, not by his key
    bool roster_came_ = false;      // the tabs of the server's roster are in the strip
    std::uint64_t input_frame_seq_ = 0;   // the last frame's sequence: input is stamped with its injected time
};

// Runs UnifiedServerEngine or UnifiedWindowEngine over a Core Layer 6 IPC socket/pipe handle.
[[nodiscard]] const NexusAppManifest* unified_engine_manifest() noexcept;

// The server's durable state dir: `given` (--state-dir), else NEXUS_ENGINE_STATE_DIR, else the parent of core's
// NEXUS_APP_ROOT; refused when none is set or the one chosen is relative or a filesystem root.
[[nodiscard]] core::platform::Status resolve_state_dir(
    const std::string& given, const char* env_dir, const char* app_root, std::string& out);

[[nodiscard]] int run_unified_l6_side(
    core::interface::Side side,
    NexusAppRunOptions* options,
    const EngineConfig& cfg);

// The link key: never compiled in, derived or put on a command line (the v2 review, security C1 and M2).
//   load_or_create_link_key   the install's key at path: 32 random bytes made once (platform::random_bytes) and kept
//                             in a 0600 file (durable_replace); a file of another size, or one that group or others
//                             may read, is refused; created says it made the key just now (the server's epoch
//                             store is created with it, and refused if missing under an older key)
//   read_connect_file         a client's NEXUS CONNECT line from a 0600 file (the server's ready file, or one the
//                             ssh bootstrap wrote)
//   check_link_bind_address   a bind address is a specific one (loopback or the tailnet's), never a wildcard
[[nodiscard]] core::platform::Status load_or_create_link_key(const std::string& path, std::vector<std::uint8_t>& out,
                                                                    bool* created = nullptr);
// The client's epoch store for a key it was given (the connect file), in its state directory: link-client.epochs, and
// beside it link-client.adopted, a 0600 record of the key it adopted (a SHA-256 fingerprint, never the key). With no
// record the key is a first adoption and the record and the epoch file are made together; a record of this key means
// the key was used here, so a missing epoch file is refused; a record of another key is refused like a key change.
[[nodiscard]] core::platform::Status open_client_epoch_store(const std::string& state_dir, const std::vector<std::uint8_t>& key,
                                                             core::link::FileEpochStore& out);
[[nodiscard]] core::platform::Status read_connect_file(const std::string& path, core::link::ConnectInfo& out);
[[nodiscard]] core::platform::Status check_link_bind_address(const std::string& host);

// Runs UnifiedServerEngine over a real Core Layer 4 SSP (AES-256-OCB3 UDP) server socket on bind_host (a specific
// address, check_link_bind_address). Writes its NEXUS CONNECT line, which holds the key, only to ready_file (0600),
// and to stdout only with print_connect (an ssh bootstrap, where stdout is the ssh channel); prints the port
// otherwise. Then serves `"nexus.mcp"` and `"nexus.sync"` channels until `"nexus.control"` sends `"shutdown"` or
// `max_ms` elapses. The link's epochs are kept in state_dir.
[[nodiscard]] int run_ssp_server_loop(
    UnifiedServerEngine& engine,
    const std::string& bind_host,
    std::uint16_t bind_port,
    const std::vector<std::uint8_t>& key,
    const std::string& ready_file,
    std::int64_t max_ms,
    const std::string& state_dir,
    bool key_is_new,  // load_or_create_link_key made the key just now: only then may the epoch file be missing
    bool print_connect = false,
    const std::string& text_session = {});

// Connects from a client (e.g. macOS mini-m5) to a remote UnifiedServerEngine (e.g. Linux vision)
// over real Core Layer 4 SSP UDP, executes an RPC sequence over `"nexus.mcp"`, syncs A2 Store
// state over `"nexus.sync"` into UnifiedWindowEngine, and renders the synced Sprint & Fleet UI
// into a real Core Layer 8 Presenter (IOSurface on macOS, SHM on Linux).
struct SspClientReport {
    bool connected = false;
    bool policy_ok = false;
    bool sprint_landed = false;
    bool sync_replicated = false;
    bool iosurface_or_shm_presented = false;
    std::uint32_t rendered_w = 0;
    std::uint32_t rendered_h = 0;
    std::size_t non_bg_pixels = 0;
    std::string server_reply_summary;
    std::string window_backend;
};

struct SspClientOptions {
    std::uint16_t gateway_port = 0;
    std::string text_session;
    std::string prompt; // empty reads the last completed reply
    std::int64_t timeout_ms = 30000;
};

[[nodiscard]] core::platform::Status run_ssp_client(
    const EngineConfig& client_cfg,
    const std::string& server_host,
    std::uint16_t server_port,
    const std::vector<std::uint8_t>& key,
    bool send_shutdown,
    SspClientReport& out_report,
    const SspClientOptions& options);

inline core::platform::Status run_ssp_client_e2e(
    const EngineConfig& cfg, const std::string& host, std::uint16_t port,
    const std::vector<std::uint8_t>& key, bool shutdown, SspClientReport& report) {
    return run_ssp_client(cfg, host, port, key, shutdown, report, {});
}


struct UnifiedCutoverConfig {
    migration::HandoverOptions handover;
    std::string repo_root;
    bool dry_run = true;
    migration::PosixSubprocessServiceController::Config subprocess_service_cfg{};
};

// Sets opts.owner, unless it is set, to the install's owner by the server's own rule (load_configured_roster) on v1's
// nexus-config: the name the v2 server will use. An install with no nexus-config leaves it empty. A config the server
// would refuse is refused, and opts is unchanged.
[[nodiscard]] core::platform::Status give_handover_owner(migration::HandoverOptions& opts);

// Executes a unified v1 -> v2 dry-run (dry_run == true) or live cutover (dry_run == false).
// Enforces #1120 supervision wiring: any non-`--dry-run` real cutover invocation REFUSES
// DryRunServiceController (so launchd/systemd and on-disk unit files can never diverge) and
// wires PosixSubprocessServiceController whenever handover.service_controller == nullptr.
[[nodiscard]] core::platform::Status run_unified_cutover(
    const UnifiedCutoverConfig& cfg,
    migration::HandoverReport& out_report);

[[nodiscard]] core::platform::Status run_unified_rollback(
    const UnifiedCutoverConfig& cfg,
    std::string_view reason);

}  // namespace nexus::app::engine
