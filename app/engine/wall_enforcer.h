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
                                              std::vector<std::string>& argv) const;

private:
    [[nodiscard]] core::platform::Status wrap_with_plan(const wall::WallPolicySpec& pspec,
                                                        std::vector<std::string>& argv) const;
    [[nodiscard]] std::string resolve_wall_exec_bin() const;

    std::string state_dir_;
    std::string wall_exec_bin_;
};

}  // namespace nexus::app::engine
