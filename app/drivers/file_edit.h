// An edit of a file by the harness's own tool, as its call asked for it.
#pragma once

#include "json.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::drivers {

struct FileEdit {
    struct Part {
        std::string from, to;
        bool all = false;
    };
    std::string path;
    std::optional<std::string> whole;   // the file written whole
    std::vector<Part> parts;            // or these, one after the other
};

// Claude's Edit, MultiEdit or Write of a script (*.star); none for any other call.
[[nodiscard]] std::optional<FileEdit> claude_file_edit(std::string_view tool, const JsonValue* input);

}  // namespace nexus::app::drivers
