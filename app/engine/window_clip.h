// What an element of the window copies, or hands the engine for the draft: text and an image's bytes, which are long data
// and so never go through the game's Starlark. A copy is written at once (WindowEdits::copy). What is for the draft is the
// game's to place: the element names it in the event it emits ("clip": id), the game answers with an action that names it
// again, and the action finds it here (WindowEdits::hand_over).
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace nexus::app::engine {

// An image decoded at its full size, as displayed: RGBA8 rows, straight alpha, sRGB.
struct ClipPixels {
    std::vector<std::uint8_t> rgba;
    std::uint32_t width = 0, height = 0;
};

struct WindowClip {
    std::string text;
    std::string html;                            // empty: the text says it all
    std::shared_ptr<const std::string> image;    // an image's own bytes, never a picture of them; null for none
    std::string image_type;                      // "image/png" and the rest, by the bytes' magic
    std::string image_path, image_alt;           // as the reply named it
    // Decodes `image`, for a target that reads an image only as pixels; false when it does not decode or is past the
    // limits of an image a reply shows. Slow, and called on a thread of the engine's: it holds nothing but the bytes.
    std::function<bool(ClipPixels&)> decode;
};

}  // namespace nexus::app::engine
