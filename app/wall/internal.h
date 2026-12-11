// Internal platform hooks shared between policy.cpp, darwin.cpp, linux.cpp, and wall.cpp.
#pragma once

#include "wall.h"

namespace nexus::app::wall::detail {

HostCapabilities probe_host_os();
RunResult exec_plan_posix(const WallPlan& plan, bool capture_output);
bool apply_kernel_wall_in_child(const LinuxWallPlan& lp, bool unwalled, int err_fd);

}  // namespace nexus::app::wall::detail
