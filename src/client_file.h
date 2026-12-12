// Durable replacements in a window's existing home. Implemented alongside the draft writer in tab_order.cpp.
#pragma once

#include <string>

namespace nexus {

// The caller serializes replacements of the same path. A failure after rename can leave the new name visible.
bool replaceClientFile(const std::string& path, const std::string& text, std::string& why);

// Confirm an already-visible replacement before reporting success on retry.
bool confirmClientFile(const std::string& path, std::string& why);

} // namespace nexus
