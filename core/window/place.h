// Where a window opens, and where it is put back (v1.0.80 src/main.cpp, the window line of a restart).
// The screen rules are the ones prAppWindowSetPosition uses (appKitPlaceOnScreen, and the main screen when the
// display is gone). Coordinates of a frame are the content's top left on that display, y down, in points.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace nexus::core::window {

struct PlaceRect {
    double x = 0, y = 0, w = 0, h = 0;
};

// `frame` and `work` are AppKit rectangles: origin at the bottom left, y up. `max_w` and `max_h` are the largest
// content size on that screen (the visible frame, less the title bar). Zero means the work rectangle's size.
struct PlaceScreen {
    std::uint32_t id = 0;
    PlaceRect frame{};
    PlaceRect work{};
    double max_w = 0, max_h = 0;
};

struct PlaceFrame {
    std::uint32_t display = 0;
    double x = 0, y = 0;
    std::uint32_t width = 0, height = 0;
};

// `origin_x` and `origin_y` are the content's bottom left in AppKit's global coordinates.
struct PlaceChoice {
    bool have = false;
    PlaceFrame shown{};
    double origin_x = 0, origin_y = 0;
};

// `saved` empty, or a frame with no size: centred on the first screen at `open_w` by `open_h`.
// A saved display that is still there is placed on it. One that is gone uses the first screen, at the same
// position when the window fits, and centred when it does not.
[[nodiscard]] PlaceChoice place_window(const PlaceFrame* saved, double open_w, double open_h,
                                        const PlaceScreen* screens, std::size_t count);

// One window line, as v1 writes it: "window <display> <x> <y> <width> <height>".
[[nodiscard]] std::string encode_window_place(const PlaceFrame& frame);
[[nodiscard]] std::optional<PlaceFrame> decode_window_place(std::string_view text);

// The file is the place a new process reads. It stays until the window moves or is resized.
[[nodiscard]] bool write_window_place(const std::string& path, const PlaceFrame& frame);
[[nodiscard]] std::optional<PlaceFrame> read_window_place(const std::string& path);

}  // namespace nexus::core::window
