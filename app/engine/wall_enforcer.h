// Production OS wall enforcer bridging app/wall (macOS Seatbelt / Linux Landlock+seccomp via nexus-wall-exec)
// into A6 JobManager (jobs::WallEnforcer), A8 DriverSessionManager (drivers::WallWrapper), and off-loop runners.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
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

    using PlanPostBuildHookForTest = std::function<void(wall::WallPlan&)>;
    void set_post_build_plan_hook_for_test(PlanPostBuildHookForTest hook) {
        post_build_plan_hook_for_test_ = std::move(hook);
    }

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
                                              std::vector<int>& preserve_fds) const;

private:
    [[nodiscard]] core::platform::Status build_driver_policy(const drivers::SessionConfig& scfg,
                                                             const drivers::WallOptions& wopts,
                                                             wall::WallPolicySpec& out_pspec) const;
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
                                                        const BrokerWallRequest* broker = nullptr) const;
    [[nodiscard]] std::string resolve_wall_exec_bin(std::string* refusal_reason) const;

    std::string state_dir_;
    std::string wall_exec_bin_;
    std::string real_login_home_;
    std::string core_root_;
    bool state_case_fold_ = kDefaultCaseFold;
#if defined(__linux__)
    std::vector<int> pinned_proc_fds_;
#endif
    mutable std::mutex reaper_mu_;
    mutable std::atomic<bool> stop_reaper_{false};
    mutable std::atomic<std::uint64_t> stale_seq_{0};
    mutable std::thread stale_reaper_;
    PlanPostBuildHookForTest post_build_plan_hook_for_test_;
};

}  // namespace nexus::app::engine
