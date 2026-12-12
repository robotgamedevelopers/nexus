#pragma once

#include "path_util.h"

#include <string>
#include <string_view>
#include <vector>

namespace nexus::nova {

constexpr std::string_view kWallReadVariable = "NEXUS_WALL_READ";
constexpr std::string_view kWallWriteVariable = "NEXUS_WALL_WRITE";
constexpr std::string_view kWallDenyVariable = "NEXUS_WALL_DENY";

std::string envValue(const std::vector<std::string>& env, std::string_view name);
bool wallList(const std::vector<std::string>& env, std::string_view name, std::vector<std::string>& out);

std::vector<std::string> resolvedGrants(const std::vector<std::string>& args, const RealpathFn& realpathFn);
std::vector<std::string> withDenies(const std::vector<std::string>& args, const std::vector<std::string>& env);
std::string grantedDir(const std::vector<std::string>& args);
std::vector<std::string> wallEnv(const std::vector<std::string>& env);

bool wallHolds(const std::vector<std::string>& reads, const std::vector<std::string>& writes,
               const std::vector<std::string>& env, const RealpathFn& realpathFn, std::string& errOut);

}  // namespace nexus::nova
