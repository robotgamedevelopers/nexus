// Internal shared helpers across app/users/ translation units.
#pragma once

#include "users.h"

namespace nexus::app::users::detail {

std::string trim_slashes(std::string p);
bool under_dir(const std::string& path, const std::string& dir);
std::string owner_ace(const std::string& owner_user);
bool is_forbidden_home_root(const std::string& dir, const std::string& owner_home);

}  // namespace nexus::app::users::detail
