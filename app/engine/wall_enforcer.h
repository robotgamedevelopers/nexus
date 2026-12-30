// Production OS wall enforcer bridging app/wall (macOS Seatbelt / Linux Landlock+seccomp via nexus-wall-exec)
// into A6 JobManager (jobs::WallEnforcer), A8 DriverSessionManager (drivers::WallWrapper), and off-loop runners.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "app/drivers/sessions.h"
#include "app/engine/walled_runner.h"
#include "app/jobs/jobs.h"
#include "app/wall/wall.h"

namespace nexus::app::engine {

// The temporary directories a harness that has a shell of its own gives it (drivers::build_process_env, and Claude's short one),
// each inside its AI's wall. None for the harnesses whose shell is project_shell: that has the AI's own.
[[nodiscard]] std::vector<std::string> harness_shell_temp_dirs(drivers::Harness harness, const std::string& account_home);

class PlatformWallEnforcer final : public jobs::WallEnforcer, public SeatWallBuilder {
public:
    PlatformWallEnforcer(std::string state_dir,
                         std::string wall_exec_bin = {},
                         std::string login_home = {},
                         std::string core_root = {});
    ~PlatformWallEnforcer() override;

    static constexpr bool kDefaultCaseFold =
#if defined(__APPLE__)
        true;
#else
        false;
#endif

    // Rotates idle seat directories under <state_dir>/tmp into <state_dir>/tmp.stale via descriptor renameat
    // (skipping any seat in `live_seats`) and drains <state_dir>/tmp.stale off the loop without failing startup.
    void schedule_tmp_cleanup(const std::set<std::string>& live_seats = {});
    void wait_for_tmp_cleanup_for_test() const;

    // The directory the server's vault keeps its seat keys' wrapping key in (vault::WrapKeyStore::directory(), so
    // NEXUS_VAULT_WRAP_DIR included). Never granted, nor any directory holding it, and denied to every walled
    // program. <state_dir>-vault-wrap, the default, is always on that list.
    void add_vault_wrap_dir(const std::string& dir);
    [[nodiscard]] const std::vector<std::string>& vault_wrap_dirs() const noexcept { return vault_wrap_dirs_; }

    using PlanPostBuildHookForTest = std::function<void(wall::WallPlan&)>;
    void set_post_build_plan_hook_for_test(PlanPostBuildHookForTest hook) {
        post_build_plan_hook_for_test_ = std::move(hook);
    }

    using SiblingHomesProvider = std::function<std::vector<std::string>(std::string_view seat_name)>;
    void set_sibling_homes_provider(SiblingHomesProvider fn);
    // Every directory the seat's own sessions write (DriverSessionManager::written_dirs).
    void set_written_dirs_provider(SiblingHomesProvider fn);

    // `outer` is `inner` or holds it, links resolved only down to each path's parent (a link at the end is not
    // followed). The engine leaves another AI's work directory off a seat's sibling list when it holds the seat's own.
    [[nodiscard]] static bool directory_holds(const std::string& outer, const std::string& inner);

    // Decides whether `ai_name` is the single designated v1 login recipient for `account` (F2) and populates
    // `out_all_ais` with all configured AI names so another AI's harness home is never read as a source (F1).
    using LoginSeedPolicy =
        std::function<bool(std::string_view account, std::string_view ai_name, std::vector<std::string>& out_all_ais)>;
    void set_login_seed_policy(LoginSeedPolicy fn);

    using OnLoginSeedFailed = std::function<void()>;
    void set_on_login_seed_failed(OnLoginSeedFailed fn);

    // Operator-configured parent directories under which dedicated per-AI external account_home
    // directories may live (default empty: only managed harness/<driver>/<seat> homes are accepted).
    void set_allowed_external_account_roots(std::vector<std::string> roots);

    [[nodiscard]] core::platform::Status check_state_dir_allowlist(const std::string& seat_name,
                                                                   const std::string& c_path,
                                                                   const std::string& raw_label,
                                                                   const std::string& own_account = {}) const {
        return check_state_dir_allowlist(seat_name, c_path, raw_label, own_account, state_case_fold_, true);
    }

    [[nodiscard]] core::platform::Status check_state_dir_allowlist(const std::string& seat_name,
                                                                   const std::string& c_path,
                                                                   const std::string& raw_label,
                                                                   const std::string& own_account,
                                                                   bool case_fold,
                                                                   bool is_write = true) const;

    [[nodiscard]] core::platform::Status ensure_seat_tmp_dir(const std::string& seat_name,
                                                             std::string& out_tmp_dir) const;

    [[nodiscard]] core::platform::Status build_job_policy(const jobs::WallSpec& spec,
                                                          const std::string& directory,
                                                          const std::vector<std::string>& argv,
                                                          const std::vector<std::string>& environment,
                                                          bool inherit_environment,
                                                          wall::WallPolicySpec& out_pspec) const;

    [[nodiscard]] core::platform::Status wrap_argv(const jobs::WallSpec& spec,
                                                   const std::string& directory,
                                                   std::vector<std::string>& argv,
                                                   std::vector<std::string>& environment,
                                                   bool inherit_environment,
                                                   std::vector<int>& preserve_fds) const;

    [[nodiscard]] core::platform::Status wrap_seat_argv(const SeatWallRequest& req,
                                                        std::vector<std::string>& argv,
                                                        std::vector<std::string>& environment,
                                                        std::vector<int>& preserve_fds) const override;
    // The provider's list as it is now (engine loop only); wrap_seat_argv takes it back in its request.
    [[nodiscard]] std::vector<std::string> sibling_homes_of(std::string_view seat_name) const override;
    // Likewise: every directory the seat's own sessions write.
    [[nodiscard]] std::vector<std::string> written_dirs_of(std::string_view seat_name) const override;

    // The broker's own wall (WalledRunMode::BrokerOwned): the run's scratch directory read-write, the request's
    // read dirs read-only, its TCP ports out, ssh allowed; no seat's home, work, memory or tmp, and never unwalled.
    [[nodiscard]] core::platform::Status wrap_broker_argv(const BrokerWallRequest& req,
                                                          std::vector<std::string>& argv,
                                                          std::vector<std::string>& environment,
                                                          std::vector<int>& preserve_fds) const override;

    [[nodiscard]] core::platform::Status wrap(const jobs::WallSpec& spec,
                                              core::held::SpawnRequest& request) override;

    [[nodiscard]] drivers::Status wrap_driver(const drivers::SessionConfig& scfg,
                                              const drivers::HarnessLaunchOptions& lopts,
                                              std::vector<std::string>& argv,
                                              std::vector<int>& preserve_fds,
                                              std::map<std::string, std::string>* driver_env = nullptr) const;

    // A vendor's own sign-in run for an account of a seat (app/engine/sign_in_runner.h): the wall of a program that
    // may write one directory, `stage`, made for this run in the account's own home, and nothing else: not the home's
    // login that is there, no project, no shared temporary directory. It reads the system and its own binary, and
    // reaches TCP 443 on any host. `argv` is the vendor's command, wrapped in place; the descriptors the wrapped one
    // needs are added to `preserve_fds`, the caller's to close once it is started.
    struct LoginWall {
        std::string seat_name;
        drivers::Harness harness = drivers::Harness::Mock;
        std::string account;
        std::string account_home;
        std::string stage;
        std::string terminal;                   // the program's own terminal, for macOS (WallPolicySpec::terminal)
        std::vector<std::uint16_t> listen_tcp;  // WallPolicySpec::net_listen_tcp
        std::vector<std::string> sibling_homes; // sibling_homes(seat_name), asked for on the engine's loop
    };
    // The other AIs' directories, which a seat's wall never grants. On the engine's loop alone: it reads its sessions.
    [[nodiscard]] std::vector<std::string> sibling_homes(std::string_view seat_name) const;
    // Safe on any thread: it reads the disk and what it is given.
    [[nodiscard]] drivers::Status wrap_login(const LoginWall& login, std::vector<std::string>& argv,
                                             std::vector<int>& preserve_fds) const;

    // Per-seat harness home (~/.nexus/server/harness/<driver>/<seat>), keyed by seat name (never session_id).
    [[nodiscard]] static std::string seat_harness_home(const std::string& login_home,
                                                       drivers::Harness harness,
                                                       const std::string& seat_name);

    // One-time upgrade copy of allow-listed vendor login files (Codex, Grok, Antigravity, Muse;
    // never Claude) from an old shared accounts/<account> or harness/<driver>/<account> directory
    // into the AI's per-AI harness/<driver>/<seat> home using O_NOFOLLOW + uid/regular-file/1MiB checks. v1's own
    // directory is never looked into: the import brings its logins (app/migration/importer_roster.cpp).
    static void seed_harness_login_once(const std::string& state_dir,
                                        const std::string& login_home,
                                        drivers::Harness harness,
                                        const std::string& account,
                                        const std::string& target_ai,
                                        const std::string& dst_account_home,
                                        const std::vector<std::string>& all_configured_ais = {},
                                        bool* out_seed_failed = nullptr);

    [[nodiscard]] std::string resolve_wall_exec_bin(std::string* refusal_reason = nullptr) const;

private:
    [[nodiscard]] core::platform::Status check_policy_state_dir_allowlist(const wall::WallPolicySpec& pspec,
                                                                          const std::string& c_path,
                                                                          const std::string& raw_label,
                                                                          const std::string& own_account,
                                                                          bool is_write) const;
    [[nodiscard]] core::platform::Status build_driver_policy(const drivers::SessionConfig& scfg,
                                                             const drivers::WallOptions& wopts,
                                                             const std::vector<std::string>& listed_siblings,
                                                             const std::vector<std::string>& written,
                                                             wall::WallPolicySpec& out_pspec) const;
    // Grants the harness's own binary, read only, when it lies outside the system's directories.
    void add_binary_grant(wall::WallPolicySpec& pspec, const std::string& account,
                          const std::vector<std::string>& argv,
                          const std::map<std::string, std::string>* driver_env) const;
    [[nodiscard]] core::platform::Status compute_expected_write_roots(const wall::WallPolicySpec& pspec,
                                                                      std::vector<std::string>& out_writes) const;
    [[nodiscard]] core::platform::Status validate_policy_paths(const wall::WallPolicySpec& pspec,
                                                               const std::string& account_home,
                                                               const std::string& own_account = {}) const;
    [[nodiscard]] core::platform::Status wrap_with_plan(const wall::WallPolicySpec& pspec,
                                                        std::vector<std::string>& argv,
                                                        core::held::SpawnRequest* held_req,
                                                        std::vector<int>* driver_preserve_fds,
                                                        std::vector<std::string>* out_env = nullptr,
                                                        const std::string& own_account = {},
                                                        const BrokerWallRequest* broker = nullptr,
                                                        std::string* wall_line = nullptr) const;
    void populate_sibling_homes(std::string_view seat_name, std::vector<std::string>& out) const;
    static void keep_out_listed_siblings(const std::vector<std::string>& raw_listed, std::vector<std::string>& out);
    [[nodiscard]] bool is_allowed_external_account_home(const std::string& c_raw,
                                                        const std::string& exp_unres) const;

    std::string state_dir_;
    std::string wall_exec_bin_;
    std::string real_login_home_;
    std::string core_root_;
    bool state_case_fold_ = kDefaultCaseFold;
    std::vector<std::string> vault_wrap_dirs_;
#if defined(__linux__)
    std::vector<int> pinned_proc_fds_;
#endif
    mutable std::mutex reaper_mu_;
    mutable std::atomic<bool> stop_reaper_{false};
    mutable std::atomic<std::uint64_t> stale_seq_{0};
    mutable std::thread stale_reaper_;
    PlanPostBuildHookForTest post_build_plan_hook_for_test_;
    mutable std::mutex config_mu_;
    SiblingHomesProvider sibling_homes_provider_;
    SiblingHomesProvider written_dirs_provider_;
    LoginSeedPolicy login_seed_policy_;
    OnLoginSeedFailed on_login_seed_failed_;
    std::vector<std::string> allowed_external_account_roots_;
};

}  // namespace nexus::app::engine
