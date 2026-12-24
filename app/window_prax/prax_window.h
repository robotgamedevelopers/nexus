// The Prax window (roadmap row 4.3): v1's window carried into v2, the engine's half.
//
// The game (scripts/views/*.star) decides what the window shows and how: it returns a kit tree, one node per Prax kit
// call, with every word, size and colour in it, and a kit theme. This class declares that tree through Prax's kit each
// frame and draws it into pixels. It holds no word, colour, size or choice of its own: change the Starlark or the
// settings layer and the next frame shows it (docs/ui-customization.md).
//
// This header is plain C++17 with no Prax header, so the engine's C++17 code can hold a PraxWindow; Prax is behind the
// pointer, in prax_window.cpp (C++20, as Prax's headers need).
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::window_prax {

// A frame's pixels: RGBA8, straight alpha, rows top down, `width_px` * 4 bytes a row.
struct Pixels {
    std::uint32_t width_px = 0;
    std::uint32_t height_px = 0;
    std::vector<std::uint8_t> rgba;
};

// Where the last frame laid out a node that the kit tree keyed, in logical px from the window's top left, and the
// text it drew, if it is a label.
struct NodeBox {
    std::string key;
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    std::string text;
};

class PraxWindow {
public:
    // A window drawn at `pixel_ratio` device pixels per logical px, headless: Prax lays out and draws on its memory
    // device and CPU renderer, with the system's fonts.
    explicit PraxWindow(float pixel_ratio);
    ~PraxWindow();
    PraxWindow(const PraxWindow&) = delete;
    PraxWindow& operator=(const PraxWindow&) = delete;

    // Whether Prax gave a font system, shaper, layout tree, UI context and kit.
    bool ready() const noexcept;

    // The kit's theme, as JSON from the game (window_tabs.star kit_theme): {"variant" (required: dark or light),
    // "palette": {slot: "#rrggbb[aa]"}, "types": {role: {"size", "line_height", "weight", "mono", "italic",
    // "letter_spacing"}}, "ui_family", "mono_family", "default_family"}. A theme with an unknown slot or role, or a
    // value out of its range, is refused with the reason and the one in force stays. The same theme again is a no-op.
    bool set_theme(std::string_view theme_json, std::string& error);

    // One frame of the kit tree `view_json` (window_tabs.star tab_view) at `width` x `height` logical px, at `time_s`
    // seconds of the window's clock. The game's tree is not trusted: one with an unknown kind or value, a size that is
    // not finite or out of its range, or an empty or repeated tab id is refused whole, with the reason, and the tree in
    // force stays. No frame is drawn before the game's theme is set.
    bool frame(std::string_view view_json, double time_s, float width, float height, std::string& error);

    // The last frame's pixels, at its size times the pixel ratio; with `max_rows`, only the top that many rows of
    // device pixels (a band of the window, drawn without paying for the rest).
    bool render(Pixels& out, std::string& error, std::uint32_t max_rows = 0);

    // A pointer event, in logical px from the window's top left, for the kit to take on the next frame.
    enum class Pointer : std::uint8_t { Move, Down, Up, Cancel, Leave };
    void pointer(Pointer kind, float x, float y);

    // A key pressed and released, for the kit to take on the next frame: it moves between a strip's tabs while one of
    // them has the keyboard (prKitTabStrip: Left and Right; the kit has no Home or End there, nor has v1).
    enum class Key : std::uint8_t { Left, Right };
    void key(Key k);

    // The game's id of the tab that has the keyboard (a click focused it), if one does; blur() takes it away.
    std::optional<std::string> focused_tab() const;
    void blur();

    // The last tree's frame again, at `time_s`, so the kit takes the events pushed since.
    bool refresh(double time_s, std::string& error);

    // The game's id of the tab the person chose (a click the kit took), if it is not the one the game's tree selects.
    // Each round (frame or refresh) clears it first: a choice is reported once, on the event that made it.
    std::optional<std::string> chosen_tab() const;

    // The game's id of the tab under a point (logical px), and whether the tree selects it.
    std::optional<std::pair<std::string, bool>> tab_at(float x, float y) const;

    // The game's id of a tab the person dragged to another place in its strip, and that place (counted in the tree's
    // order without the tab). Each round clears it first, as chosen_tab.
    std::optional<std::pair<std::string, std::size_t>> moved_tab() const;
    // The moved tab's strip, its tabs in the tree's order (empty when no tab moved).
    std::vector<std::string> moved_strip() const;

    // How many tab strips the window holds kit state for: those the last tree declared.
    std::size_t strip_count() const noexcept;

    // The box of the node keyed `key` in the last frame, if it drew one.
    std::optional<NodeBox> box(std::string_view key) const;

    // Every keyed node of the last frame, in the order the tree declared them.
    std::vector<NodeBox> boxes() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace nexus::app::window_prax
