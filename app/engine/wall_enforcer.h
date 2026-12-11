// Production OS wall enforcer bridging app/wall (macOS Seatbelt / Linux Landlock+seccomp via nexus-wall-exec)
// into A6 JobManager (jobs::WallEnforcer) and A8 DriverSessionManager (drivers::WallWrapper).
#pragma once

#include <string>
#include <vector>

#include "app/drivers/sessions.h"
#include "app/jobs/jobs.h"
#include "app/wall/wall.h"

namespace nexus::app::engine {

class PlatformWallEnforcer final : public jobs::WallEnforcer {
public:
    PlatformWallEnforcer(std::string state_dir, std::string wall_exec_bin = {});

    [[nodiscard]] core::platform::Status wrap(const jobs::WallSpec& spec,
                                              core::held::SpawnRequest& request) override;

    [[nodiscard]] drivers::Status wrap_driver(const drivers::SessionConfig& scfg,
                                              const drivers::HarnessLaunchOptions& lopts,
                                              std::vector<std::string>& argv,
                                              std::vector<int>& preserve_fds) const;

    // Per-seat harness home (~/.nexus/server/harness/<driver>/<seat>), keyed by seat name (never account).
    // Unnamed setups where seat == driver (e.g. harness/claude/claude, harness/codex/codex) are allowed.
    [[nodiscard]] static std::string seat_harness_home(const std::string& login_home,
                                                       drivers::Harness harness,
                                                       const std::string& seat_name);

private:
    [[nodiscard]] core::platform::Status validate_policy_paths(const wall::WallPolicySpec& pspec,
                                                               const std::string& account_home) const;
    [[nodiscard]] core::platform::Status wrap_with_plan(const wall::WallPolicySpec& pspec,
                                                        std::vector<std::string>& argv,
                                                        core::held::SpawnRequest* held_req,
                                                        std::vector<int>* driver_preserve_fds) const;
    [[nodiscard]] std::string resolve_wall_exec_bin(std::string* refusal_reason) const;

    std::string state_dir_;
    std::string wall_exec_bin_;
};

}  // namespace nexus::app::engine
