// Internal platform hooks shared between policy.cpp, darwin.cpp, linux.cpp, and wall.cpp.
#pragma once

#include "wall.h"

namespace nexus::app::wall::detail {

HostCapabilities probe_host_os();
RunResult exec_plan_posix(const WallPlan& plan, bool capture_output);
bool apply_kernel_wall_in_child(const WallPlan& plan, int err_fd);
#if defined(__linux__)
std::string resolver_file_of(const std::string& conf);
#endif

}  // namespace nexus::app::wall::detail
