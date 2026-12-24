#pragma once

#include "interface/interface.h"

#include <memory>
#include <string>
#include <string_view>

namespace nexus::core::window {

enum class ClipboardCommand { none, copy, cut };

inline ClipboardCommand clipboard_command(std::uint32_t modifiers, std::uint32_t symbol) noexcept {
    if ((modifiers & ~interface::mod::caps_lock) != interface::mod::super) return ClipboardCommand::none;
    if (symbol == 'c' || symbol == 'C') return ClipboardCommand::copy;
    if (symbol == 'x' || symbol == 'X') return ClipboardCommand::cut;
    return ClipboardCommand::none;
}

#if defined(__APPLE__)
bool write_native_clipboard_text(std::string_view text);

// One copy in every flavour a target may read (v1.0.80 src/clip_write.h): the text always; the HTML when there is some;
// and an image's own bytes, as the type they are, with its pixels at full size beside them for a target that reads only
// those, which follow off the calling thread unless another copy came first.
struct ClipboardContent {
    std::string text;
    std::string html;
    std::shared_ptr<const std::string> image;   // null for none
    std::string image_type;                     // "image/png", "image/jpeg", "image/gif" or "image/webp"
};
bool write_native_clipboard(const ClipboardContent& content);
#endif

}  // namespace nexus::core::window
