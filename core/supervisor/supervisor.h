// nexus core, layer 7: application supervisor (docs/design/nexus-2.md, "Swapping the application layer" and
// "Application supervisor"). Plain C++17 over layer 1 (platform/platform.h) and layer 2 (boot::Clock); held to its
// rules by core/models/CoreSupervisor.tla and bound by core/tests/supervisor_walk.cpp (CoreSupervisorTrace.tla).
//
// Owns the paired (app server, app window) swap machine across six stages:
//   1. Place            content-addressed under <root>/apps/<hash>/; shunned hashes refused; placing != running
//   2. Start beside     spawns candidate pair beside last_good, lends held processes, passes opaque handover bytes
//   3. Check            verifies Core.schema major.minor on both peers, ready, server self-check, first window surface
//   4. Switch           at frame boundary only, presents candidate surface and activates held/input routing
//   5. Probation        2 minutes (120,000 ms) keeping old pair alive and idle with its last surface; heartbeats checked
//   6. Last good / Rollback & Rescue   promotes after probation, or rolls back at frame boundary, shuns broken build,
//                       restarts crashed last_good up to crash-loop threshold before entering Rescue
//
// Narrow traits RecordStore (L3), HeldHost (L5), and AppPeer (L6) decouple the state machine so core/supervisor/
// compiles standalone and binds cleanly to L3/L5/L6.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "boot/boot.h"
#include "platform/platform.h"

namespace nexus::core::supervisor {

using platform::Code;
using platform::Status;
using PairId = std::uint64_t;

inline constexpr std::int64_t kProbationMs = 120000;

struct SchemaVersion {
    std::uint32_t major = 1;
    std::uint32_t minor = 0;

    bool accepts(const SchemaVersion& app_min) const {
        return major == app_min.major && app_min.minor <= minor;
    }
    std::string str() const {
        return std::to_string(major) + "." + std::to_string(minor);
    }
};

enum class AppRole { server, window };
enum class ActiveSlot { none, last_good, candidate };

struct AppPackage {
    SchemaVersion schema{};
    std::string server_bytes;
    std::string window_bytes;
    std::string signature;
};

struct ShunEntry {
    std::string id;
    std::string reason;
    std::int64_t at_ms = 0;
};

struct SupervisorRecord {
    std::string last_good;
    std::string probation;
    std::string rescue_build;
    std::string rescue_reason;
    std::uint64_t next_frame_seq = 1;
    std::vector<ShunEntry> shun;
    std::vector<std::uint8_t> handover;
    std::vector<std::string> held_ids;
};

// Narrow L3 trait: durable record of last_good, probation, shun, held_ids, and opaque handover bytes.
class RecordStore {
public:
    virtual ~RecordStore() = default;
    virtual Status load(SupervisorRecord& out) = 0;
    virtual Status save(const SupervisorRecord& record) = 0;
};

// Narrow L5 trait: held child processes owned by core across application swaps and crashes.
class HeldHost {
public:
    virtual ~HeldHost() = default;
    virtual std::vector<std::string> list_held() const = 0;
    virtual Status lend_to(PairId pair) = 0;
    virtual Status activate(PairId pair) = 0;
    virtual void revoke(PairId pair) = 0;
};

struct AppEvent {
    enum class Kind {
        hello,
        self_check_passed,
        self_check_failed,
        ready,
        surface_frame,
        heartbeat,
        handover,
        exited,
    };

    PairId pair = 0;
    AppRole role = AppRole::server;
    Kind kind = Kind::heartbeat;
    SchemaVersion version{};
    std::uint64_t surface_handle = 0;
    std::uint64_t frame_number = 0;
    std::vector<std::uint8_t> bytes;
    platform::ExitStatus exit_status{};
    std::string detail;
};

// Narrow L6 trait: paired (app server, app window) lifecycle, framing, presentation, and event polling.
class AppPeer {
public:
    virtual ~AppPeer() = default;
    virtual Status start_pair(PairId pair, const std::string& build_id, const std::string& app_dir,
                              const std::vector<std::uint8_t>& handover) = 0;
    virtual Status stop_pair(PairId pair) = 0;
    virtual Status request_handover(PairId pair, std::vector<std::uint8_t>& out) = 0;
    virtual void send_frame_tick(PairId pair, std::uint64_t frame_seq) = 0;
    virtual void switch_presentation(PairId active_pair, std::uint64_t surface_handle, std::uint64_t frame_seq) = 0;
    virtual void set_idle(PairId pair, bool idle) = 0;
    virtual void poll_events(std::vector<AppEvent>& out) = 0;
};

// Signature/hash verification seam checked at placement under apps/<hash>/.
class PackageVerifier {
public:
    virtual ~PackageVerifier() = default;
    virtual Status verify(const std::string& content_hash, const AppPackage& pkg) = 0;
};

PackageVerifier& default_verifier();
std::string hash_package(const AppPackage& pkg);
bool valid_build_id(const std::string& id);

// Concrete durable L3/artifact store implemented purely over layer 1 (durable_replace, durable_make_directory, Lock).
class FileRecordStore : public RecordStore {
public:
    explicit FileRecordStore(std::string root);
    Status load(SupervisorRecord& out) override;
    Status save(const SupervisorRecord& record) override;

    Status read_manifest_version(const std::string& build_id, SchemaVersion& out) const;
    bool is_placed(const std::string& build_id) const;
    std::string app_dir(const std::string& build_id) const;

    const std::string& root() const { return root_; }

private:
    std::string root_;
};

Status place_package(const std::string& root, RecordStore& store, PackageVerifier& verifier, const AppPackage& pkg,
                     std::string& out_id);

enum class Phase {
    stopped,
    running,
    checking,
    ready_to_switch,
    probation,
    rollback_pending,
    restarting_last_good,
    rescue,
};

enum class Step {
    place = 1,
    start_swap,
    cand_hello,
    cand_self_check,
    cand_ready,
    cand_surface,
    cand_crash_check,
    check_timeout,
    finish_check,
    cand_crash_before_switch,
    frame_switch,
    probation_advance,
    promote,
    cand_crash_probation,
    cand_hb_stall,
    probation_hb_timeout,
    frame_rollback,
    lg_idle_crash,
    lg_crash,
    lg_restart_ready,
    lg_restart_present,
    lg_restart_fail,
    power_loss,
};

class Observer {
public:
    virtual ~Observer() = default;
    virtual void on_step(Step step, const std::string& build_id, bool flag = true, const std::string& detail = {}) = 0;
};

struct Options {
    SchemaVersion core_version{1, 0};
    std::int64_t check_timeout_ms = 30000;
    std::int64_t probation_ms = kProbationMs;
    std::int64_t heartbeat_timeout_ms = 5000;
    std::int64_t crash_loop_window_ms = 300000;
    std::int64_t max_frame_wait_ms = 32;
    int crash_loop_limit = 3;
    bool monitor_running_heartbeats = true;
    bool has_window = true;
};

struct StatusSnapshot {
    Phase phase = Phase::stopped;
    std::string last_good;
    std::string candidate;
    std::string rescue_build;
    std::string rescue_reason;
    ActiveSlot active_slot = ActiveSlot::none;
    PairId active_pair = 0;
    PairId last_good_pair = 0;
    PairId candidate_pair = 0;
    std::uint64_t presented_surface = 0;
    std::uint64_t next_frame_seq = 1;
    bool last_good_idle = false;
    std::size_t shun_count = 0;
    std::size_t lg_crashes_in_window = 0;
    std::vector<std::uint8_t> handover;
};

class Supervisor {
public:
    Supervisor(std::string root, RecordStore& store, HeldHost& held, AppPeer& peer, boot::Clock& clock,
               Options options = {}, PackageVerifier& verifier = default_verifier(), Observer* observer = nullptr);

    Status place(const AppPackage& pkg, std::string& out_id);
    Status start();
    Status swap(const std::string& build_id);
    Status rollback_to(const std::string& build_id);
    Status unshun(const std::string& build_id);
    Status step();
    void on_frame_tick();
    Status enter_rescue(const std::string& reason);
    Status recover_clean(const std::string& reason = {});

    StatusSnapshot snapshot() const;
    const SupervisorRecord& record() const { return record_; }
    bool is_shunned(const std::string& build_id, std::string* reason = nullptr) const;
    void inject_early_promote_for_test(bool enable) { fault_early_promote_ = enable; }

private:
    struct CheckState {
        std::int64_t started_ms = 0;
        bool server_hello = false;
        bool window_hello = false;
        bool self_check_ok = false;
        bool server_ready = false;
        bool window_ready = false;
        bool has_surface = false;
        std::uint64_t surface_handle = 0;
        std::uint64_t frame_number = 0;
        bool emitted_hello = false;
        bool emitted_self_check = false;
        bool emitted_ready = false;
        bool emitted_surface = false;
    };

    std::string app_dir(const std::string& build_id) const;
    bool placed_on_disk(const std::string& build_id) const;
    Status read_manifest(const std::string& build_id, SchemaVersion& out) const;
    void add_shun(const std::string& build_id, const std::string& reason, std::int64_t now);
    void fail_checking_candidate(const std::string& reason, Step obs_step, std::int64_t now);
    void fail_restart_last_good(const std::string& reason, std::int64_t now);
    void begin_restart_last_good(const std::string& reason, std::int64_t now);
    void transition_rescue(const std::string& build_id, const std::string& reason, bool persist = true);
    void record_lg_crash(std::int64_t now);
    bool crash_loop_reached(std::int64_t now);
    void emit(Step s, const std::string& id, bool flag = true, const std::string& detail = {});
    void perform_frame_switch(std::int64_t now);
    void perform_frame_rollback(std::int64_t now);
    void perform_restart_present(std::int64_t now);
    bool handle_check_event(const AppEvent& ev, CheckState& st, bool is_candidate, std::int64_t now,
                            Step& fail_step, std::string& fail_reason);

    std::string root_;
    RecordStore& store_;
    HeldHost& held_;
    AppPeer& peer_;
    boot::Clock& clock_;
    Options options_;
    PackageVerifier& verifier_;
    Observer* observer_ = nullptr;

    SupervisorRecord record_{};
    Phase phase_ = Phase::stopped;
    PairId next_pair_id_ = 1;
    PairId active_pair_ = 0;
    PairId lg_pair_ = 0;
    PairId cand_pair_ = 0;
    std::string cand_id_;
    bool lg_idle_ = false;
    std::uint64_t presented_surface_ = 0;
    std::uint64_t lg_surface_ = 0;
    std::uint64_t cand_pending_surface_ = 0;
    bool cand_has_new_surface_ = false;
    std::int64_t lg_srv_hb_ms_ = 0;
    std::int64_t lg_win_hb_ms_ = 0;
    std::int64_t cand_srv_hb_ms_ = 0;
    std::int64_t cand_win_hb_ms_ = 0;
    std::int64_t probation_deadline_ms_ = 0;
    std::int64_t frame_wait_since_ms_ = 0;
    std::vector<std::uint8_t> candidate_handover_;
    CheckState check_{};
    bool restart_ready_to_present_ = false;
    bool swap_from_running_ = false;
    std::string pending_fail_id_;
    std::string pending_fail_reason_;
    std::vector<std::int64_t> lg_crash_times_;
    bool record_corrupt_ = false;
    bool fault_early_promote_ = false;
};

}  // namespace nexus::core::supervisor
