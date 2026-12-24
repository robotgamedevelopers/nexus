// How a node sits in its parent: the fields every element of the window shares.
//
//   width, height, min_width, min_height, max_width, max_height       px
//   width_percent, height_percent, max_width_percent                  of the parent
//   margin_top, margin_right, margin_bottom, margin_left              px, less than 0 too
//   flex ("own", "auto", "fixed", "fill", "grow"), weight             along the parent
//   self ("auto", "stretch", "start", "end", "center", "baseline")    across the parent
#pragma once

#include "element.h"

namespace nexus::app::window_prax {

struct PlaceSpec {
    PrKitPlace kit{};
    bool any = false;   // the game gave one of the fields

    bool read(Reader& r, const JsonValue& node, const std::string& where);
};

}  // namespace nexus::app::window_prax
