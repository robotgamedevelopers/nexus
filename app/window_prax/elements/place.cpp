#include "place.h"

#include "kit_names.h"

namespace nexus::app::window_prax {

bool PlaceSpec::read(Reader& r, const JsonValue& node, const std::string& where) {
    *this = {};
    const auto size = [&](const char* px, const char* percent, PrKitSize& out) {
        std::optional<float> v, share;
        if (!r.length(node, px, v, where) || (percent != nullptr && !r.number(node, percent, 0, 100, share, where))) {
            return false;
        }
        if (v) out = prKitPx(*v);
        if (share) out = prKitPercent(*share);
        any = any || v || share;
        return true;
    };
    const auto margin = [&](const char* name, float& out) {
        std::optional<float> v;
        if (!r.length(node, name, v, where, -kMaxLength)) return false;
        if (v) out = *v;
        any = any || v;
        return true;
    };
    std::optional<PrKitFlex> flex;
    std::optional<PrKitAlign> self;
    std::optional<float> weight;
    if (!size("width", "width_percent", kit.width) || !size("height", "height_percent", kit.height) ||
        !size("min_width", nullptr, kit.minWidth) || !size("min_height", nullptr, kit.minHeight) ||
        !size("max_width", "max_width_percent", kit.maxWidth) || !size("max_height", nullptr, kit.maxHeight) ||
        !margin("margin_top", kit.margin.top) || !margin("margin_right", kit.margin.right) ||
        !margin("margin_bottom", kit.margin.bottom) || !margin("margin_left", kit.margin.left) ||
        !r.choice(node, "flex", kFlexes, flex, where) || !r.choice(node, "self", kAligns, self, where) ||
        !r.number(node, "weight", 0, 1000, weight, where)) {
        return false;
    }
    if (flex) kit.flex = *flex;
    if (self) kit.align = *self;
    if (weight) kit.weight = *weight;
    any = any || flex || self || weight;
    return true;
}

}  // namespace nexus::app::window_prax
