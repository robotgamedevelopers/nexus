#pragma once

#include <string>

#include "core/boot/boot.h"
#include "core/platform/platform.h"

namespace nexus::app::cutover {

// Generates and strictly validates macOS launchd plist and Linux systemd user unit files
// pointing exclusively at `<home_dir>/.nexus/core/boot` outside any placed core or app build.
[[nodiscard]] core::platform::Status validate_service_definition(
    core::boot::Service kind,
    const std::string& content,
    const std::string& expected_home_dir);

[[nodiscard]] core::platform::Status generate_and_validate_service(
    const std::string& core_binary_path,
    core::boot::Service kind,
    const std::string& home_dir,
    const std::string& output_file_path,
    std::string& out_content);

}  // namespace nexus::app::cutover
