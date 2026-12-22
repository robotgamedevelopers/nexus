#pragma once

#include "../store/store.h"
#include "pq_sign.h"
#include "status.h"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace nexus::app::drivers {

inline constexpr std::uint64_t kUpdateDayMs = 24ULL * 60ULL * 60ULL * 1000ULL;

// Semantic version helper (`major.minor.patch`, supports optional `v` prefix / `-suffix` stripped).
bool parse_semver(std::string_view text, std::uint64_t& maj, std::uint64_t& min, std::uint64_t& pat);
int compare_semver(std::string_view a, std::string_view b);

struct UpdatePolicy {
    std::uint64_t every_ms = kUpdateDayMs; // 0 disables timer checks
    std::map<std::string, std::string> pins;     // harness -> pinned version
    std::map<std::string, std::string> ceilings; // harness -> max allowed version
};

struct HarnessMeta {
    std::string harness;
    bool can_check = true;
    std::string source_channel;
};

enum class UpdatePhase { Idle, Checking, WaitingQuiet, Updating, Canary };

struct UpdateBook {
    std::string harness;
    std::string program;
    std::string installed_version;
    std::string latest_version;
    std::string target_version;
    std::uint64_t last_check_ms = 0;
    bool never_checked = true;
    std::set<std::string> refused_versions; // BrokenOnce
    std::string held_version;               // for !can_check harnesses rolled back
    bool too_old = false;
    std::string too_old_seen_version;
    UpdatePhase phase = UpdatePhase::Idle;
    std::string keep_version;
};

struct UpdateStep {
    enum class Kind { None, Check, Install };
    Kind kind = Kind::None;
    std::string target_version;
};

struct CanaryAiResult {
    std::string ai_name;
    bool ready = false;
    std::string reason;
};

struct UpdateResult {
    enum class End { Nothing, Updated, RefusedSignature, Kept, RolledBack, Failed };
    End end = End::Nothing;
    std::string from_version;
    std::string to_version;
    std::string why;
    bool rollback_failed = false;
};

struct UpdatePorts;
namespace claude_renewal {
UpdatePorts with_claude_renewal_check(UpdatePorts ports);
}

// Proof that a set of update ports runs the Claude renewal check (claude_renewal.h with_claude_renewal_check): only
// that function can make one, and the updater refuses to update the harness "claude" through ports without it.
class ClaudeRenewalSeal {
    explicit ClaudeRenewalSeal(int) {}
    friend UpdatePorts claude_renewal::with_claude_renewal_check(UpdatePorts ports);
};

struct UpdatePorts {
    // Checks vendor release metadata and returns latest version string.
    std::function<Status(const std::string& harness, std::string& latest_version)> check_latest;
    // Fetches release binary + hybrid manifest from vendor channel (never placed until verified!).
    std::function<Status(const std::string& harness, const std::string& version,
                         Bytes& binary_out, SignedReleaseManifest& manifest_out)> fetch_release;
    // Stages verified binary at `harness-binaries/<harness>-<version>`, backs up current into `harness-keep`,
    // and atomically swaps symlink/target at `program_path`.
    std::function<Status(const std::string& harness, const std::string& program_path,
                         const std::string& from_version, const std::string& to_version,
                         ByteSpan verified_binary, std::string& kept_backup_path)> stage_backup_and_relink;
    // Restores `kept_backup_path` atomically to `program_path` if canary fails.
    std::function<Status(const std::string& program_path, const std::string& kept_backup_path)> restore_backup;
    // Runs `--check` canary across every active AI configured on `harness`.
    std::function<Status(const std::string& harness, const std::string& candidate_program,
                         std::vector<CanaryAiResult>& ais_out)> run_canary;
    // Set by claude_renewal::with_claude_renewal_check alone; required for the harness "claude".
    std::optional<ClaudeRenewalSeal> claude_renewal_checked;
};

// Engine Layer A8 vendor CLI auto-updater (`HarnessUpdate.tla` + post-quantum hybrid verification).
class HarnessUpdaterEngine {
public:
    static inline constexpr std::string_view kKind = "harness_update_book";

    explicit HarnessUpdaterEngine(std::vector<HarnessMeta> specs = default_metas());

    static std::vector<HarnessMeta> default_metas();

    // Registers an active harness used by >= 1 configured AI (unused harnesses are never fetched or updated).
    void use(const std::string& harness, const std::string& program, const std::string& installed_version = {});
    bool is_used(const std::string& harness) const;

    void refused_start_too_old(const std::string& harness);

    UpdateStep plan_next(const std::string& harness, std::uint64_t now_ms, const UpdatePolicy& policy, bool quiet);

    // Records a check result, respecting ceiling & refused versions.
    Status record_check(const std::string& harness, std::uint64_t now_ms, const std::string& latest_version,
                        const UpdatePolicy& policy);

    // Executes a safe-moment update with PQ hybrid verification (`ML-DSA-65 + Ed25519 + SHA-256`), backup,
    // canary probe, and automatic rollback (`BrokenOnce` recording on canary failure).
    UpdateResult apply_verified_update(const std::string& harness, std::uint64_t now_ms,
                                       const std::string& target_version, const HybridTrustedKeys& keys,
                                       const UpdatePolicy& policy, bool quiet, const UpdatePorts& ports);

    const UpdateBook* book(const std::string& harness) const;
    Status save_to_store(store::Store& st) const;
    Status load_from_store(const store::Store& st);

private:
    bool version_installable(const UpdateBook& b, const std::string& ver, const UpdatePolicy& policy) const;

    std::map<std::string, HarnessMeta> metas_;
    std::map<std::string, UpdateBook> books_;
};

} // namespace nexus::app::drivers
