// The menu and back bar use logical points at the current text zoom.
#pragma once

#include "ui_settings.h"

namespace nexus {

struct PhoneLayout {
    float gap, side, vertical, row, talkBottom;
    float backEdge, barTop, backSize;

    // Reserve the back button's whole footprint on both sides so the title stays centred.
    float titleInset;
    float titleWidth(float width) const { return std::max(0.f, width - 2 * titleInset); }
};

inline PhoneLayout phoneLayout(const UiMetrics& ui, float zoom) {
    // Keep the bar's multiply-add order, including rounding on arm64.
    const float edge = ui.phone_back_edge * zoom;
    return {ui.phone_menu_gap * zoom, ui.phone_menu_side * zoom, ui.phone_menu_vertical * zoom,
            ui.phone_menu_row_height * zoom, ui.phone_talk_bottom * zoom, edge,
            ui.phone_bar_top * zoom, ui.phone_back_size * zoom, edge + ui.phone_back_size * zoom};
}

} // namespace nexus
