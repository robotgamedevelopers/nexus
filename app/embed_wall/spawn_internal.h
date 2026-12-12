// nexus embed, part B: what spawn_posix.cpp shares with wrap.cpp.
#pragma once

#include "embed_wall.h"
#include "plan.h"

#include <string>
#include <vector>

namespace nexus::app::embed_wall {

// The request checks every launch passes before any wall is built: paths real and carried safely, the binary inside
// the install, the session private (0700, ours) and apart from the install, cwd inside the session, no secret in
// argv or env.
Status check_request(const WallConfig& cfg, const std::vector<std::string>& argv, const std::vector<std::string>& env,
                     const std::string& cwd, plan::Paths& paths, std::string& resolved_cwd);

}  // namespace nexus::app::embed_wall
