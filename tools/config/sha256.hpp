#pragma once

#include <string>
#include <string_view>

namespace nexus::config {

std::string sha256_hex(std::string_view data);

}  // namespace nexus::config
