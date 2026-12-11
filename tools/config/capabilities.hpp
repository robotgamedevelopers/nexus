#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace nexus::config {

bool is_grant_identifier(std::string_view s);
bool capabilities_granted(const std::string& dir, const std::string& principal, const std::string& capability);
bool capabilities_read_owned(const std::string& path, size_t limit, std::string& out, std::string& error,
                             bool& not_exist);
std::string capabilities_way_out(std::string_view how, std::string_view what);
std::string capabilities_refusal(const std::string& dir, const std::string& principal, const std::string& capability);

}  // namespace nexus::config
