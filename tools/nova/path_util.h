#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::nova {

using RealpathFn = std::function<std::optional<std::string>(const std::string&)>;

bool isAbs(std::string_view p);
std::string cleanPath(std::string_view p);
std::string baseName(std::string_view p);
std::string dirName(std::string_view p);
std::string joinPath(std::string_view a, std::string_view b);
std::vector<std::string> splitColon(std::string_view s);
std::vector<std::string> splitPathList(std::string_view s);

std::optional<std::string> diskRealpath(const std::string& p);
bool executableFile(const std::string& p);
std::string selfExecutablePath();

bool startsWith(std::string_view s, std::string_view prefix);
bool endsWith(std::string_view s, std::string_view suffix);

}  // namespace nexus::nova
