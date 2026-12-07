// Composite AppWindowHandover envelope preserving A11 WindowShell (open session, draft bubble,
// scroll offset, client lock, transcripts), ui_kit UiLocalStateMap, S3/S9 Starlark view state,
// and macOS overlay state across live Core L7 application.dylib swaps.
#pragma once

#include "transcript.h"
#include "window_shell.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace nexus::app::application {

struct AppWindowBridgeHandover {
    std::uint64_t generation = 1;
    std::vector<std::uint8_t> window_shell_bytes;
    std::vector<std::uint8_t> ui_kit_bytes;
    std::map<std::uint64_t, std::vector<window::TranscriptEntry>> transcripts;
    float views_scroll_y = 0.0f;
    std::string views_filter;
    std::string views_selected_card;
    bool overlay_visible = true;
    bool overlay_keyed = true;
    float overlay_alpha = 1.0f;
    float overlay_zoom = 1.0f;
    std::vector<std::string> hide_when_apps_open;
};

std::vector<std::uint8_t> encode_bridge_handover(const AppWindowBridgeHandover& src);
bool decode_bridge_handover(const std::uint8_t* data, std::size_t len, AppWindowBridgeHandover& out);

} // namespace nexus::app::application
