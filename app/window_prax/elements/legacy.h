// The hand-drawn window's picture (engine::LegacyPicture), where this node's box is: what is under the header until its
// pieces are ported. The picture is of the whole window, and the node shows the part its own box covers, pixel for pixel,
// so a point of it is the same point of the hand-drawn window, whose input it stays (PraxWindow::on_legacy).
//
//   where it sits (place.h). Goes with piece Z of the window port.
#pragma once

#include "element.h"

#include <memory>

namespace nexus::app::window_prax {

std::unique_ptr<Element> make_legacy();

}  // namespace nexus::app::window_prax
