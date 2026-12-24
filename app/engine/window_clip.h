// What an element of the window copies, or hands the engine for the draft: text and an image's bytes, which are long data
// and so never go through the game's Starlark. A copy is written at once (WindowEdits::copy). What is for the draft is the
// game's to place: the element names it in the event it emits ("clip": id), the game answers with an action that names it
// again, and the action finds it here (WindowEdits::hand_over).
#pragma once

#include <memory>
#include <string>

namespace nexus::app::engine {

struct WindowClip {
    std::string text;
    std::string html;                            // empty: the text says it all
    std::shared_ptr<const std::string> image;    // an image's own bytes, never a picture of them; null for none
    std::string image_type;                      // "image/png" and the rest, by the bytes' magic
    std::string image_path, image_alt;           // as the reply named it
};

}  // namespace nexus::app::engine
