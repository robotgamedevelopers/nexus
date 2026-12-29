// nexus core, layer 7: application supervisor (docs/design/nexus-2.md, "Swapping the application layer" and
// "Application supervisor"). Plain C++17 over layers 1-6; held to its rules by core/models/CoreSupervisor.tla.
#pragma once

#include <cstdint>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "boot/boot.h"
#include "held/held.h"
#include "interface/interface.h"
#include "platform/platform.h"
#include "record/record.h"

namespace nexus::core::supervisor {

using platform::Code; using platform::Status; using PairId = std::uint64_t;

inline constexpr std::int64_t kProbationMs = 120000; inline constexpr std::size_t kMaxGoodRing = 3;

struct SchemaVersion { std::uint32_t major = 1, minor = 0, min_minor = 0; SchemaVersion() = default;
    SchemaVersion(std::uint32_t maj, std::uint32_t min) : min_minor(min) { this->major = maj; this->minor = min; }
    SchemaVersion(std::uint32_t maj, std::uint32_t min_m, std::uint32_t cur_m) : min_minor(min_m) { this->major = maj; this->minor = cur_m; }
    bool accepts(const SchemaVersion& app) const { return major == app.major && app.min_minor <= app.minor && app.min_minor <= minor; }
    std::string str() const { return std::to_string(major) + "." + std::to_string(minor); }
    std::string req_str() const { return std::to_string(major) + "." + std::to_string(min_minor); } };

enum class AppRole { server, window }; enum class ActiveSlot { none, last_good, candidate };

// An application package. A unified application (place_application) is one library for both roles: its window_bytes are
// its server_bytes, or, when it ships the window role's own module (application_window, roadmap row 4.3), that module's
// bytes, placed beside the library as window_module_name() and listed in manifest.bin by its SHA-256. Either way the
// build id (hash_package) and the signature cover every byte placed.
struct AppPackage { SchemaVersion schema{}; std::uint64_t min_readable_state_epoch = 0, current_state_epoch = 0; std::string server_bytes, window_bytes, signature; };
// window_module_sha256: the window module manifest.bin lists (lowercase hex), empty when the package ships none.
struct ManifestInfo { SchemaVersion schema{}; std::uint64_t min_readable_state_epoch = 0, current_state_epoch = 0; std::string signature, window_module_sha256; };
struct ShunEntry { std::string id, reason; std::int64_t at_ms = 0; }; struct SupervisorRecord { std::string last_good, probation, rescue_build, rescue_reason;
    std::vector<std::string> good_ring, held_ids; std::uint64_t next_frame_seq = 1; std::vector<ShunEntry> shun; std::vector<std::uint8_t> handover;
    std::vector<record::HeldProcess> held_processes; };

class RecordStore { public: virtual ~RecordStore() = default; virtual Status load(SupervisorRecord& out) = 0; virtual Status save(const SupervisorRecord& record) = 0;
    virtual bool build_placed(const std::string& root, const std::string& build_id) const;
    virtual Status read_build_manifest(const std::string& root, const std::string& build_id, SchemaVersion& out) const;
    virtual Status read_build_manifest_info(const std::string& root, const std::string& build_id, ManifestInfo& out) const;
    virtual Status verify_build_placed(const std::string& root, const std::string& build_id, class PackageVerifier& verifier) const; };

class HeldHost { public: virtual ~HeldHost() = default; virtual std::vector<std::string> list_held() const = 0; virtual Status lend_to(PairId pair) = 0;
    virtual Status activate(PairId pair) = 0; virtual void revoke(PairId pair) = 0; };

// Durable HeldTable adapter backed by layer 3 CoreRecord::held_processes + held.meta.
class RecordHeldTable final : public held::HeldTable { public: explicit RecordHeldTable(std::string root) : root_(std::move(root)) {}
    Status load(held::HeldSnapshot& out) override; Status save_meta(held::HeldId next_id, held::Epoch core_epoch) override;
    Status upsert(const held::HeldRecord& record) override; Status remove(held::HeldId id) override; private: std::string root_; };

// Real held::Manager-backed HeldHost staging candidate pairs at lend_to() and handing off fds atomically at activate().
class ManagerHeldHost final : public HeldHost { public: using PairLender = std::function<Status(PairId, held::HeldId)>;
    explicit ManagerHeldHost(held::Manager& mgr) : mgr_(mgr) {} void bind_pair_channel(PairId pair, platform::Handle conn);
    void set_pair_lender(PairLender fn) { lender_ = std::move(fn); }
    std::vector<std::string> list_held() const override; Status lend_to(PairId pair) override; Status activate(PairId pair) override; void revoke(PairId pair) override;
    PairId active_pair() const noexcept { return active_pair_; } bool is_staged(PairId pair) const { return staged_.count(pair) > 0; } private: held::Manager& mgr_;
    std::set<PairId> staged_; std::map<PairId, platform::Handle> channels_; PairLender lender_; PairId active_pair_ = 0; };

struct AppEvent {
    enum class Kind { hello, self_check_passed, self_check_failed, ready, surface_frame, heartbeat, handover, exited, open_refused,
        opening };  // its server is opening its store, and goes on saying so (interface::kOpeningChannel)
    PairId pair = 0; AppRole role = AppRole::server; Kind kind = Kind::heartbeat; SchemaVersion version{};
    std::uint64_t min_readable_state_epoch = 0, current_state_epoch = 0, surface_handle = 0, frame_number = 0;
    std::vector<std::uint8_t> bytes; platform::ExitStatus exit_status{}; std::string detail;
};

class AppPeer {
public: virtual ~AppPeer() = default;
    virtual Status start_pair(PairId pair, const std::string& build_id, const std::string& app_dir, const std::vector<std::uint8_t>& handover) = 0;
    virtual Status start_pair_limited(PairId pair, const std::string& build_id, const std::string& app_dir,
                                      const std::vector<std::uint8_t>& handover, const platform::ResourceLimits& limits) {
        (void)limits; return start_pair(pair, build_id, app_dir, handover);
    }
    virtual Status start_pair_with_window_handover(
        PairId pair, const std::string& build_id, const std::string& app_dir,
        const std::vector<std::uint8_t>& server_handover, const std::vector<std::uint8_t>& window_handover,
        const platform::ResourceLimits& limits) {
        (void)window_handover;
        return start_pair_limited(pair, build_id, app_dir, server_handover, limits);
    }
    virtual Status stop_pair(PairId pair) = 0;
    virtual Status request_handover(PairId pair, std::vector<std::uint8_t>& out) = 0;
    virtual Status request_pair_handover(PairId pair, std::vector<std::uint8_t>& server,
                                         std::vector<std::uint8_t>& window) {
        window.clear();
        return request_handover(pair, server);
    }
    // True only after a terminal server acknowledgement. Even if the window
    // subsequently failed, the server output then belongs to last-good recovery.
    virtual bool terminal_handover(PairId) const { return false; }
    virtual void send_frame_tick(PairId pair, std::uint64_t frame_seq) = 0;
    virtual void switch_presentation(PairId active_pair, std::uint64_t surface_handle, std::uint64_t frame_seq) = 0;
    virtual void set_idle(PairId pair, bool idle) = 0;
    virtual void poll_events(std::vector<AppEvent>& out) = 0;
    virtual bool pair_alive(PairId) const { return true; }
    // Input from the window for the pair it shows (the daemon routes it; the rescue chord never comes here).
    virtual void send_input(PairId pair, interface::Message& message) {
        (void)pair;
        (void)message;
    }
};

class PackageVerifier {
public: virtual ~PackageVerifier() = default;
    virtual Status verify(const std::string& content_hash, const AppPackage& pkg) = 0;
    virtual Status verify_for_root(const std::string& root, const std::string& content_hash, const AppPackage& pkg) { (void)root; return verify(content_hash, pkg); }
    virtual Status verify_placed(const std::string& root, const std::string& build_id, const AppPackage& disk_pkg) { return verify_for_root(root, build_id, disk_pkg); }
};

PackageVerifier& default_verifier();
std::string hash_package(const AppPackage& pkg);
bool valid_build_id(const std::string& id);

class FileRecordStore : public RecordStore {
public: explicit FileRecordStore(std::string root, record::SurvivalOptions survival = {}, bool init_slots = false);
    Status init_survival();
    Status release_ballast(bool* released = nullptr);
    Status load(SupervisorRecord& out) override;
    Status save(const SupervisorRecord& record) override;
    bool build_placed(const std::string& root, const std::string& build_id) const override;
    Status read_build_manifest(const std::string& root, const std::string& build_id, SchemaVersion& out) const override;
    Status read_build_manifest_info(const std::string& root, const std::string& build_id, ManifestInfo& out) const override;
    Status verify_build_placed(const std::string& root, const std::string& build_id, PackageVerifier& verifier) const override;

    Status read_manifest_info(const std::string& build_id, ManifestInfo& out) const;
    Status read_manifest_version(const std::string& build_id, SchemaVersion& out) const;
    Status load_placed_package(const std::string& build_id, AppPackage& out) const;
    Status verify_placed_package(const std::string& build_id, PackageVerifier& verifier) const;
    bool is_placed(const std::string& build_id) const;
    std::string app_dir(const std::string& build_id) const;
    const std::string& root() const { return root_; }

private: std::string root_;
    record::SurvivalOptions survival_;
    bool init_slots_ = false;
    std::set<std::string> known_shuns_;
};

const char* application_library_name();
// The window module's file name beside the application library in apps/<build id>/ (the name the build gives it).
const char* window_module_name();
Status place_package(const std::string& root, RecordStore& store, PackageVerifier& verifier, const AppPackage& pkg, std::string& out_id);
Status place_application(const std::string& root, RecordStore& store, PackageVerifier& verifier, const AppPackage& pkg, std::string& out_id);

enum class Phase { stopped, running, checking, ready_to_switch, probation, rollback_pending, restarting_last_good, rescue,
    // last_good refused its open, for a reason a person mends (interface::kOpenRefusedExit): nothing is counted or
    // shunned, the rescue view shows the reason, and it is tried again every Options::refused_retry_ms.
    refused };
enum class Step {
    place = 1, start_swap, cand_hello, cand_self_check, cand_ready, cand_surface, cand_crash_check, check_timeout,
    finish_check, cand_crash_before_switch, frame_switch, probation_advance, promote, cand_crash_probation,
    cand_hb_stall, probation_hb_timeout, frame_rollback, lg_idle_crash, lg_crash, lg_restart_ready,
    lg_restart_present, lg_restart_fail, power_loss, ring_step_back, promote_retry,
    cand_refused, lg_refused, lg_retry,
};

class Observer {
public: virtual ~Observer() = default;
    virtual void on_step(Step step, const std::string& build_id, bool flag = true, const std::string& detail = {}) = 0;
};

struct Options {
    SchemaVersion core_version{1, 0};
    std::int64_t check_timeout_ms = 30000, probation_ms = kProbationMs, heartbeat_timeout_ms = 5000;
    std::int64_t crash_loop_window_ms = 300000, max_frame_wait_ms = 32;
    int crash_loop_limit = 3;
    std::int64_t refused_retry_ms = 5000;
    bool monitor_running_heartbeats = true, headless = false, monitor_idle_heartbeats = false;
    platform::ResourceLimits candidate_limits{};
    std::size_t emergency_fd_reserve = 8;
};

struct StatusSnapshot {
    Phase phase = Phase::stopped;
    std::string last_good, candidate, rescue_build, rescue_reason;
    std::vector<std::string> good_ring;
    ActiveSlot active_slot = ActiveSlot::none;
    PairId active_pair = 0, last_good_pair = 0, candidate_pair = 0;
    std::uint64_t presented_surface = 0, next_frame_seq = 1;
    bool last_good_idle = false;
    std::size_t shun_count = 0, lg_crashes_in_window = 0;
    std::int64_t opening_ms = 0;  // nothing is shown yet, and the server has been opening its store for this long
    std::vector<std::uint8_t> handover;
};

struct WalkFaultAccess;

class Supervisor {
public: Supervisor(std::string root, RecordStore& store, HeldHost& held, AppPeer& peer, boot::Clock& clock,
               Options options = {}, PackageVerifier& verifier = default_verifier(), Observer* observer = nullptr);

    Status place(const AppPackage& pkg, std::string& out_id);
    Status start();
    Status swap(const std::string& build_id);
    Status rollback_to(const std::string& build_id);
    Status unshun(const std::string& build_id);
    // Shuns a build that is neither last_good nor the candidate (those are stepped back or rolled back instead).
    Status shun(const std::string& build_id, const std::string& reason);
    Status step();
    void on_frame_tick();
    Status enter_rescue(const std::string& reason);

    StatusSnapshot snapshot() const;
    const SupervisorRecord& record() const { return record_; }
    bool is_shunned(const std::string& build_id, std::string* reason = nullptr) const;

private: friend struct WalkFaultAccess;
    void inject_early_promote_for_test(bool enable) { fault_early_promote_ = enable; }
    struct CheckState {
        std::int64_t started_ms = 0;
        bool server_hello = false, window_hello = false, self_check_ok = false, server_ready = false, window_ready = false, has_surface = false;
        std::uint64_t surface_handle = 0, frame_number = 0;
        bool emitted_hello = false, emitted_self_check = false, emitted_ready = false, emitted_surface = false;
        std::int64_t opening_since_ms = 0, opening_heard_ms = 0;  // 0: its server has not said that it opens
        // What the time for the check runs from: a server that says it opens its store has that time from when it said so last.
        std::int64_t waits_from_ms() const noexcept { return opening_heard_ms > started_ms ? opening_heard_ms : started_ms; }
        bool ready() const noexcept { return server_hello && window_hello && self_check_ok && server_ready && window_ready && has_surface; }
    };

    std::int64_t monotonic_now_ms();
    void sync_external_shuns();
    void stop_and_revoke(PairId& pair);
    void clear_cand_state();
    void begin_probation_rollback(const std::string& why, Step step, std::int64_t now);
    void present_pending(PairId pair, std::uint64_t& pending, bool& has_new, std::uint64_t* dst, bool clear_pending);
    std::string app_dir(const std::string& build_id) const;
    bool placed_on_disk(const std::string& build_id) const;
    Status read_manifest(const std::string& build_id, ManifestInfo& out) const;
    Status verify_placed(const std::string& build_id) const;
    void add_shun(const std::string& build_id, const std::string& reason, std::int64_t now);
    void push_good_ring(const std::string& build_id);
    Status save_record_durable();
    void fail_checking_candidate(const std::string& reason, Step obs_step, std::int64_t now,
                                 bool restore_held_owner = false, bool refused = false);
    void refuse_last_good(const std::string& why, std::int64_t now);
    void fail_restart_last_good(const std::string& reason, std::int64_t now);
    void advance_good_ring_or_rescue(const std::string& failing_id, const std::string& reason, std::int64_t now);
    void begin_restart_last_good(const std::string& reason, std::int64_t now);
    Status validate_options() const;
    void perform_frame_switch(std::int64_t now);
    void perform_frame_rollback(std::int64_t now);
    void perform_restart_present(std::int64_t now);
    void activate_lg(std::uint64_t surf, std::int64_t now);
    void transition_rescue(const std::string& build_id, const std::string& reason, bool persist_record = true);
    void record_lg_crash(std::int64_t now);
    bool crash_loop_reached(std::int64_t now);
    void emit(Step s, const std::string& id, bool flag = true, const std::string& detail = {});
    Status validate_candidate(const char* op, const std::string& id, ManifestInfo* out_mf = nullptr) const;
    bool update_peer_event(bool is_cand, const AppEvent& ev, std::int64_t now, bool update_surface);
    bool handle_check_event(const AppEvent& ev, CheckState& st, bool is_candidate, std::int64_t now, Step& fail_step, std::string& fail_reason);

    std::string refused_why_;          // Phase::refused: what the application said
    std::int64_t refused_at_ms_ = 0;
    std::int64_t opening_ms_ = 0;
    std::string root_;
    RecordStore& store_;
    HeldHost& held_;
    AppPeer& peer_;
    boot::Clock& clock_;
    Options options_;
    PackageVerifier& verifier_;
    Observer* observer_ = nullptr;

    platform::EmergencyFdReserve fd_reserve_;
    SupervisorRecord record_{};
    Phase phase_ = Phase::stopped;
    PairId next_pair_id_ = 1, active_pair_ = 0, lg_pair_ = 0, cand_pair_ = 0;
    std::string cand_id_, pending_fail_id_, pending_fail_reason_;
    // A start of last_good that failed, judged at the next step as a failed restart is (begin_restart_last_good).
    std::string pending_start_fail_;
    bool lg_idle_ = false, lg_has_new_surface_ = false, cand_has_new_surface_ = false, restart_ready_to_present_ = false;
    bool swap_from_running_ = false, swap_from_refused_ = false, has_clock_ms_ = false, fault_early_promote_ = false;
    std::uint64_t presented_surface_ = 0, lg_surface_ = 0, lg_pending_surface_ = 0, cand_pending_surface_ = 0;
    std::vector<std::uint8_t> cand_handover_;
    // Live incumbent window state for cold rollback, scoped to this swap.
    bool terminal_drain_ = false;
    std::vector<std::uint8_t> rollback_window_handover_;
    std::vector<std::uint8_t> unsaved_server_handover_;
    std::int64_t waited_ms_ = 0;    // for stopped servers that saved a login (stop_and_revoke): not in monotonic_now_ms
    std::int64_t lg_srv_hb_ms_ = 0, lg_win_hb_ms_ = 0, cand_srv_hb_ms_ = 0, cand_win_hb_ms_ = 0;
    std::int64_t probation_started_ms_ = 0, frame_wait_since_ms_ = 0, last_clock_ms_ = 0, promote_retry_at_ms_ = 0;
    CheckState check_{};
    std::vector<std::int64_t> lg_crash_times_;
};

// The running daemon's control channel (daemon.h, ControlChannel): where it listens for a root (POSIX: <root>/control;
// Windows: a pipe named for the root), and one request to it, one line each way. Refusals: not_found or closed when
// no daemon listens there (the caller then works on the record itself), os.
std::string control_endpoint(const std::string& root);
Status control_request(const std::string& root, const std::string& request, std::string& reply);

// whole.md L1: resolves the `app.phase` line for `core status`, preferring the running daemon's live
// phase over the on-disk record and reporting "stopped" (not "running") when no daemon is running.
std::string resolve_status_phase(bool daemon_up, const std::string& live_reply,
                                 bool has_last_good, bool in_probation, bool has_rescue_reason);

int recovery_verb(const std::vector<std::string>& args, std::FILE* out = stdout, std::FILE* err = stderr);
int cli_main(int argc, char** argv, std::FILE* out = stdout, std::FILE* err = stderr);

}  // namespace nexus::core::supervisor
