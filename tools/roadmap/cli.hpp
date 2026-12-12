#pragma once

#include <string>
#include <vector>

// nova-roadmap's commands. Exit 0 done, 1 drift, 2 refused.

int roadmap_run(const std::string& dir, const std::vector<std::string>& args, std::string& out, std::string& err);
int roadmap_mcp(const std::string& input, std::string& out, std::string& err, const std::string& project);
std::string roadmap_version();
