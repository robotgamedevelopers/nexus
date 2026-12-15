#pragma once

#include "platform/platform.h"

#include <string>
#include <utility>

namespace nexus::app::application {

// Client-home storage for text belonging to AIs whose primary tab disappeared.
// Pass the link target as entered and the roster's AI name. Session IDs and tab
// titles are not durable identity. Read before restoring, then acknowledge the
// exact bytes only after they have been retained by the receiving composer.
class KeptDrafts {
public:
    explicit KeptDrafts(std::string path) : path_(std::move(path)) {}

    [[nodiscard]] core::platform::Status read(const std::string& server, const std::string& ai,
                                              std::string& text) const;
    [[nodiscard]] core::platform::Status keep(const std::string& server, const std::string& ai,
                                              const std::string& text) const;
    [[nodiscard]] core::platform::Status acknowledge(const std::string& server, const std::string& ai,
                                                     const std::string& text) const;

private:
    [[nodiscard]] core::platform::Status update(const std::string& server, const std::string& ai,
                                                const std::string& text, bool remove) const;
    std::string path_;
};

}  // namespace nexus::app::application
