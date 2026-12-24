#pragma once

#include "interface/interface.h"

#include <cstdint>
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

// One copy in every flavour a target may read (v1.0.80 src/clip_write.h): the text always, the HTML when there is some,
// and an image's own bytes, as the type they are. The count it had on the clipboard, for add_native_clipboard_pixels; 0
// when the system took nothing.
struct ClipboardContent {
    std::string text;
    std::string html;
    std::shared_ptr<const std::string> image;   // null for none
    std::string image_type;                     // "image/png", "image/jpeg", "image/gif" or "image/webp"
};
long write_native_clipboard(const ClipboardContent& content);

// The image of the copy that had `count`, as pixels at its full size (RGBA8 rows, straight alpha, sRGB, as displayed),
// for a target that reads an image only so: added beside what the copy wrote, never in its place, and not at all once
// another copy came, from any program. On any thread. Core decodes nothing: the caller did, within its own limits.
bool add_native_clipboard_pixels(long count, const std::uint8_t* rgba, std::uint32_t width, std::uint32_t height);
#endif

}  // namespace nexus::core::window
