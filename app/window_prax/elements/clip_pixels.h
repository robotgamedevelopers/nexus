// An image's file bytes decoded for the clipboard (v1.0.80 src/clip_write.cpp decodeFull): at its full size, its
// orientation applied, within the limits of an image a reply shows (v1: src/image_check.h). On any thread.
#pragma once

#include "app/engine/window_clip.h"

#include <string>

namespace nexus::app::window_prax {

bool decode_for_clip(const std::string& bytes, engine::ClipPixels& out);

}  // namespace nexus::app::window_prax
