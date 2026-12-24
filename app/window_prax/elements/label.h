// A line or a paragraph of text.
//
//   text; role (one of the kit's: "body", "meta", "mono", ...), tone ("primary", "muted", ...), ink (#rrggbb[aa])
//   wrap ("auto", "wrap", "nowrap", "clip"), align ("start", "center", "end"), preserve (its spaces and line ends)
//   and where it sits (place.h)
#pragma once

#include "element.h"
#include "place.h"

#include "pr/kit_text.h"

namespace nexus::app::window_prax {

// A label's own fields, for an element that holds one inside it (a tab's title).
struct LabelSpec {
    std::string text;
    std::optional<PrKitTextRole> role;
    std::optional<PrKitTone> tone;
    std::optional<PrKitWrap> wrap;
    std::optional<PrKitTextAlign> align;
    std::optional<bool> preserve;
    std::optional<PrColor> ink;
    PlaceSpec place;

    bool read(Reader& r, const JsonValue& node, const std::string& where);
    // The label under `parent`; `key` is its key there and the name its box is asked for by, empty for none.
    PrLayoutNode declare(Frame& f, PrLayoutNode parent, const std::string& key) const;
};

std::unique_ptr<Element> make_label();

}  // namespace nexus::app::window_prax
