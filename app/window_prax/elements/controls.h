// The small generic nodes.
//
//   spacer    takes the room its parent has left along it. No fields.
//   button    text; variant ("default", "primary", "ghost", "danger"); size ("xs" to "lg"); selected; disabled; and
//             where it sits (place.h). A click, or Enter or Space while it has the keyboard, says
//             {"kind": "pressed", "key"}: a button has a key.
//   image     blob: the id of a synced blob, whose bytes the element reads itself (WindowFacts); fit ("contain",
//             "cover", "fill", "none", "scale_down"); and where it sits. Until its bytes come, and for bytes that are no
//             image, it is an empty box of its size; the bytes that are none say {"kind": "image_failed", "key",
//             "blob"} once.
#pragma once

#include "element.h"

#include <memory>

namespace nexus::app::window_prax {

std::unique_ptr<Element> make_spacer();
std::unique_ptr<Element> make_button();
std::unique_ptr<Element> make_image();

}  // namespace nexus::app::window_prax
