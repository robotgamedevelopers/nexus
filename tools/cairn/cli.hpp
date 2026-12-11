#pragma once

#include <ostream>
#include <string>
#include <vector>

namespace cairn {

bool cairn_help(std::ostream& w, const std::string& path);
int cairn_run(const std::vector<std::string>& args, const std::string& stdin_data,
              std::ostream& stdout_os, std::ostream& stderr_os);

}  // namespace cairn
