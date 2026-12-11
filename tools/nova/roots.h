#pragma once

#include "path_util.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::nova {

extern const std::string_view kRootRule;

std::vector<std::vector<std::string>> simpleCommands(std::string_view line);
std::string landing(std::string_view raw, std::string_view cwd, std::string_view home, const RealpathFn& realpathFn);
std::optional<std::string> pathOf(std::string_view word);

std::string rootRefusal(std::string_view line, std::string_view cwd, std::string_view aiDir, std::string_view home,
                        const RealpathFn& realpathFn);
std::string argvRefusal(const std::vector<std::string>& argv, std::string_view cwd, std::string_view aiDir,
                        std::string_view home, const RealpathFn& realpathFn);

std::vector<std::string> runArgv(const std::vector<std::string>& args);
std::string homeOf(const std::vector<std::string>& env);
std::string runDir(std::string_view dir);

}  // namespace nexus::nova
