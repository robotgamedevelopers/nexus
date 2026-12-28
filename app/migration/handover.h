// Atomic 2-Phase v1.0.38/v1.0.39 -> v2 Live State Migration, OS-Locked Quiescence,
// Dry-Run Verifier, L3/L7 Probation + Store-Equivalence Gate, Post-Probe v1 Integrity
// Re-Verification, macOS launchd / Linux systemd ServiceController, and Instant Rollback.
#pragma once

#include "v1_json.h"
#include "v1_parsers.h"
#include "v1_types.h"
#if defined(NEXUS_MIGRATION_TEST_SEAM) && NEXUS_MIGRATION_TEST_SEAM
#include "handover_test_seam.h"
#endif

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::vault {
class WrapKeyStore;
} // namespace nexus::app::vault

namespace nexus::app::migration {

enum class HandoverPhase : std::uint8_t {
    V1Running = 0,
    DryRunOk = 1,
    Quiesced = 2,
    Snapshotted = 3,
    Importing = 4,
    CutoverProbation = 5,
    V2Committed = 6,
    RolledBackToV1 = 7,
    L9Rescue = 8,
};

enum class ActiveEngine : std::uint8_t {
    V1 = 0,
    Quiesced = 1,
    V2Probation = 2,
    V2 = 3,
    Rescue = 4,
};

enum class ServiceOwner : std::uint8_t {
    V1 = 0,
    V2Staged = 1,
    V2 = 2,
    Rescue = 3,
};

enum class CutoverMarker : std::uint8_t {
    Absent = 0,
    Staged = 1,
    Probation = 2,
    Committed = 3,
    RolledBack = 4,
};

const char* phase_tla_name(HandoverPhase p) noexcept;
const char* engine_tla_name(ActiveEngine e) noexcept;
const char* service_owner_tla_name(ServiceOwner s) noexcept;
const char* marker_tla_name(CutoverMarker m) noexcept;

struct HandoverCounts {
    std::size_t accounts = 0;
    std::size_t ais = 0;
    std::size_t sessions_total = 0;
    std::size_t sessions_archived = 0;
    std::size_t transcript_entries = 0;
    std::size_t queued_prompts = 0;
    std::size_t active_ownerships = 0;
    std::size_t released_ownerships = 0;
    std::size_t presences = 0;
    std::size_t bus_receipts = 0;
    std::size_t client_counters = 0;
    std::size_t wakes_and_timers = 0;
    std::size_t board_notes = 0;
    std::size_t board_attachments = 0;
    std::size_t vault_secrets = 0;
    std::size_t memory_files = 0;
    std::size_t cairn_files = 0;
    std::size_t sprint_streams = 0;
    std::size_t sprint_cards = 0;
    std::size_t client_kept_drafts = 0;
    std::size_t client_composers = 0;
    std::size_t client_ui_keys = 0;
    std::size_t a2_records_committed = 0;
};

struct HandoverReport {
    Status status;
    HandoverPhase phase = HandoverPhase::V1Running;
    ActiveEngine active_engine = ActiveEngine::V1;
    ServiceOwner service_owner = ServiceOwner::V1;
    CutoverMarker marker = CutoverMarker::Absent;
    bool dry_run = false;
    bool v1_byte_identical = true;
    bool v2_fenced = true;
    std::string v1_baseline_sha256;
    std::string rescue_banner;
    HandoverCounts counts;
    std::vector<std::string> service_actions;
};

struct HandoverOptions;

// Explicit supervision cutover controller: clean launchctl bootout/bootstrap on macOS
// and systemctl --user stop/daemon-reload/start on Linux (never kickstart -k).
class ServiceController {
public:
    virtual ~ServiceController() = default;
    [[nodiscard]] virtual Status activate_v2(const HandoverOptions& opts,
                                             std::vector<std::string>& actions_out) = 0;
    [[nodiscard]] virtual Status restore_v1(const HandoverOptions& opts,
                                            std::vector<std::string>& actions_out) = 0;
};

class DryRunServiceController final : public ServiceController {
public:
    explicit DryRunServiceController(std::string launchd_domain = "gui/$UID");
    [[nodiscard]] Status activate_v2(const HandoverOptions& opts,
                                     std::vector<std::string>& actions_out) override;
    [[nodiscard]] Status restore_v1(const HandoverOptions& opts,
                                    std::vector<std::string>& actions_out) override;
    std::size_t activate_calls() const noexcept { return activate_calls_; }
    std::size_t restore_calls() const noexcept { return restore_calls_; }

private:
    std::string launchd_domain_;
    std::size_t activate_calls_ = 0;
    std::size_t restore_calls_ = 0;
};

class PosixSubprocessServiceController final : public ServiceController {
public:
    struct Config {
        std::string launchctl_executable = "/bin/launchctl";
        std::string systemctl_executable;
        std::string launchd_domain;
    };
    PosixSubprocessServiceController();
    explicit PosixSubprocessServiceController(Config cfg);

    [[nodiscard]] Status activate_v2(const HandoverOptions& opts,
                                     std::vector<std::string>& actions_out) override;
    [[nodiscard]] Status restore_v1(const HandoverOptions& opts,
                                    std::vector<std::string>& actions_out) override;

private:
    Config cfg_;
};

struct HandoverOptions {
    V1LoadPaths v1;
    std::string v2_root_dir;
    std::string v2_boot_executable = "/usr/local/bin/nexus-core";
    std::string v2_window_executable = "/Applications/Nexus.app/Contents/MacOS/Nexus";
    std::string v1_build_id = "1039000000000001";
    std::string v2_build_id = "2000000000000002";
    std::uint64_t l3_slot_bytes = 65536;
    std::uint64_t l3_ballast_bytes = 65536;
    ServiceController* service_controller = nullptr;
    // The install's owner from config, recorded as the owner of every seat the handover creates in the A3 vault.
    // Empty records no owner: such a seat never holds the mas-bandwidth domain. Never a built-in name.
    std::string owner;
    // The owner who holds the mas-bandwidth domain from config ("mas_owner"), as the v2 server opens the same vault
    // with it: without it verify_v2_parity refuses a vault whose registry holds that owner's _MAS key. Empty: nobody.
    std::string mas_owner;
    // Where the v2 server keeps its vault's seat-key wrapping key (app/vault/include/nexus/vault/wrap.h): the vault
    // is staged with its seat keys wrapped, never in plaintext, and a re-run opens a vault already wrapped. nullptr:
    // the server's own file store for v2_root_dir (NEXUS_VAULT_WRAP_DIR, else <v2_root_dir>-vault-wrap); refused when
    // the server keeps the key in the keychain, which only the server's own store reaches.
    std::shared_ptr<nexus::app::vault::WrapKeyStore> vault_wrap_store;
    // Cutover C1: the cutover always refuses pre-cutover if v2_boot_executable or the installed
    // <v2_root_dir>/core/current -> cores/<id>/core binary is missing. The time is v1.clock's (the wall clock unless a
    // test passes its own).
#if defined(NEXUS_MIGRATION_TEST_SEAM) && NEXUS_MIGRATION_TEST_SEAM
    // Test builds only (handover_test_seam.h): the shipped HandoverOptions has no such member.
    HandoverTestFaults test_faults;
#endif
};

class HandoverObserver {
public:
    virtual ~HandoverObserver() = default;
    virtual void on_step(std::string_view op, std::string_view domain = {}) = 0;
};

using HealthProbeFn = std::function<bool(const std::string& v2_root_dir, std::string& failure_reason)>;

// Non-destructive OS advisory file lock (flock on POSIX, LockFileEx on Windows) held across quiescence.
class AdvisoryFileLock {
public:
    AdvisoryFileLock() = default;
    AdvisoryFileLock(AdvisoryFileLock&& other) noexcept;
    AdvisoryFileLock& operator=(AdvisoryFileLock&& other) noexcept;
    AdvisoryFileLock(const AdvisoryFileLock&) = delete;
    AdvisoryFileLock& operator=(const AdvisoryFileLock&) = delete;
    ~AdvisoryFileLock();

    [[nodiscard]] static Status try_acquire_exclusive(const std::string& path, AdvisoryFileLock& out);
    bool held() const noexcept { return handle_ != -1; }
    const std::string& path() const noexcept { return path_; }
    void release() noexcept;

private:
    std::intptr_t handle_ = -1;
    std::string path_;
};

class HandoverEngine {
public:
    explicit HandoverEngine(HandoverObserver* observer = nullptr);
    ~HandoverEngine();

    // Non-destructive dry-run verifier in MemFs: zero files created or modified on disk.
    [[nodiscard]] HandoverReport dry_run(const HandoverOptions& opts);

    // True only in a build configured with -DNEXUS_ENABLE_CUTOVER=ON. Otherwise execute_cutover,
    // recover_interrupted and rollback_to_v1 refuse before any side effect.
    [[nodiscard]] static bool cutover_enabled_in_build() noexcept;

    // Atomic 2-phase v1 -> v2 cutover + L7 health & store-equivalence gate + post-probe
    // v1_byte_identical check BEFORE live unit swap + automatic fail-safe rollback.
    [[nodiscard]] HandoverReport execute_cutover(const HandoverOptions& opts,
                                                 const HealthProbeFn& health_probe);

    // Recovers a host that crashed mid-cutover: cutover.marker "committed\n" (written only after the L3 commit and the
    // fence's removal) keeps v2, with v2.fenced as the disk has it; any other marker rolls back to v1 or L9 Rescue.
    [[nodiscard]] HandoverReport recover_interrupted(const HandoverOptions& opts);

    // Explicit manual rollback from v2 probation/cutover back to byte-identical v1.0.38/v1.0.39.
    [[nodiscard]] Status rollback_to_v1(const HandoverOptions& opts, std::string_view reason);

    // Live write gates proving zero split-brain writes across v1 and v2.
    [[nodiscard]] Status accept_v1_live_write();
    [[nodiscard]] Status accept_v2_live_write(const std::string& v2_root_dir);

    // Cold-disk readback verifier proving 100% zero-data-loss parity across A2, A3, A9, L3, and services.
    [[nodiscard]] static Status verify_v2_parity(const V1World& expected,
                                                 const HandoverOptions& opts);

    HandoverPhase phase() const noexcept { return phase_; }
    ActiveEngine active_engine() const noexcept { return active_engine_; }
    ServiceOwner service_owner() const noexcept { return service_owner_; }
    CutoverMarker cutover_marker() const noexcept { return cutover_marker_; }
    int v1_disk_hash() const noexcept { return v1_disk_hash_; }
    int v1_baseline_hash() const noexcept { return v1_baseline_hash_; }
    bool v1_quiesced() const noexcept { return v1_quiesced_; }
    bool v1_bootable() const noexcept { return v1_bootable_; }
    bool v1_concurrent_dirty() const noexcept { return v1_concurrent_dirty_; }
    bool has_os_quiesce_locks() const noexcept { return !quiesce_locks_.empty(); }
    bool a2_committed() const noexcept { return a2_committed_; }
    const std::string& l3_last_good() const noexcept { return l3_last_good_; }
    const std::string& l3_probation() const noexcept { return l3_probation_; }
    bool v2_shunned() const noexcept { return v2_shunned_; }
    bool v2_fenced() const noexcept { return v2_fenced_; }
    std::uint64_t v1_epoch_writes() const noexcept { return v1_epoch_writes_; }
    std::uint64_t v2_live_writes() const noexcept { return v2_live_writes_; }
    std::uint64_t attempts() const noexcept { return attempts_; }
    const std::set<std::string>& imported_domains() const noexcept { return imported_; }

private:
    void emit(std::string_view op, std::string_view domain = {});
    [[nodiscard]] Status acquire_quiesce_locks(const V1LoadPaths& paths);
    void release_quiesce_locks() noexcept;
    [[nodiscard]] Status perform_rollback_internal(const HandoverOptions& opts,
                                                   const V1World* world,
                                                   bool from_health_fail,
                                                   bool force_unit_restore,
                                                   bool v1_tree_known_dirty,
                                                   std::string_view reason,
                                                   std::vector<std::string>& service_actions,
                                                   std::string& rescue_banner_out);

    HandoverObserver* observer_ = nullptr;
    HandoverPhase phase_ = HandoverPhase::V1Running;
    ActiveEngine active_engine_ = ActiveEngine::V1;
    ServiceOwner service_owner_ = ServiceOwner::V1;
    CutoverMarker cutover_marker_ = CutoverMarker::Absent;
    int v1_disk_hash_ = 1;
    int v1_baseline_hash_ = 0;
    bool v1_quiesced_ = false;
    bool v1_bootable_ = true;
    bool v1_concurrent_dirty_ = false;
    std::set<std::string> imported_;
    bool a2_committed_ = false;
    std::string l3_last_good_ = "v1";
    std::string l3_probation_ = "none";
    bool v2_shunned_ = false;
    std::string v2_health_ = "none";
    bool v2_fenced_ = true;
    std::uint64_t v1_epoch_writes_ = 0;
    std::uint64_t v2_live_writes_ = 0;
    std::uint64_t attempts_ = 0;
    V1ChecksumManifest captured_manifest_;
    std::vector<AdvisoryFileLock> quiesce_locks_;
};

} // namespace nexus::app::migration
