// Production OS wall enforcer bridging app/wall (macOS Seatbelt / Linux Landlock+seccomp via nexus-wall-exec)
// into A6 JobManager (jobs::WallEnforcer) and A8 DriverSessionManager (drivers::WallWrapper).
#pragma once

#include <string>
#include <vector>

#include "app/drivers/sessions.h"
#include "app/engine/walled_runner.h"
#include "app/jobs/jobs.h"
#include "app/wall/wall.h"

namespace nexus::app::engine {

class PlatformWallEnforcer final : public jobs::WallEnforcer, public SeatWallBuilder {
public:
    PlatformWallEnforcer(std::string state_dir, std::string wall_exec_bin = {});

    [[nodiscard]] core::platform::Status wrap_seat_argv(const SeatWallRequest& req,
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
    [[nodiscard]] core::platform::Status ensure_seat_tmp_dir(const std::string& seat_name,
                                                             std::string& out_tmp_dir) const;
    [[nodiscard]] core::platform::Status build_driver_policy(const drivers::SessionConfig& scfg,
                                                             const drivers::WallOptions& wopts,
                                                             wall::WallPolicySpec& out_pspec) const;
    [[nodiscard]] core::platform::Status validate_policy_paths(const wall::WallPolicySpec& pspec,
                                                               const std::string& account_home) const;
    [[nodiscard]] core::platform::Status wrap_with_plan(const wall::WallPolicySpec& pspec,
                                                        std::vector<std::string>& argv,
                                                        core::held::SpawnRequest* held_req,
                                                        std::vector<int>* driver_preserve_fds,
                                                        std::vector<std::string>* out_env = nullptr) const;
    [[nodiscard]] std::string resolve_wall_exec_bin(std::string* refusal_reason) const;

    std::string state_dir_;
    std::string wall_exec_bin_;
};

}  // namespace nexus::app::engine
