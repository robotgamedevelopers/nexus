// v1.0.80 src/image_copy.h, carried (piece W2) but for the long press, a touch screen's.
//
// The gestures that copy a reply's image (issue #1098; docs/policy.md "Images in replies"). Pure logic: no Prax, no
// clock, no window. The frame host feeds them the pointer, the keys and the time (app/window_prax/elements/transcript_motion.cpp); the view draws what they lay out.
//
//   ImageMenuGesture  the window's one context menu: a right press on a reply's image opens it at the pointer with one
//                     row, Copy Image. The opening press lifted where it went down (on the row's corner) only leaves
//                     the menu open (ClickLeavesItOpen); a later click on the row, the opening press slid onto the
//                     row and lifted there, or Enter with the row lit copies; Escape, a press anywhere off it, or a
//                     scroll closes it with nothing done. While it shows it is modal for keys,
//                     as the session menu is. app/window/models/ImageMenu.tla is its model; app/window/tests/image_menu_walk.cpp binds
//                     this code to it by its traces.
//   imageFlashOpacity        the copy's feedback: a brief, subtle white flash over the image alone (ui_style
//                     image_copy_flash_*), one smooth rise and fall, gone by its duration.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace nexus::app::window {

// A box in the window, logical px.
struct ImageMenuBox {
    float left = 0, top = 0, right = 0, bottom = 0;
    float width() const { return right - left; }
    float height() const { return bottom - top; }
    bool contains(float x, float y) const { return x >= left && x < right && y >= top && y < bottom; }
};

struct ImageMenuLayout {
    ImageMenuBox menu;
    std::vector<ImageMenuBox> rows;
    float textMax = 0;      // the widest a row's text may be before it is cut
    std::optional<std::size_t> rowAt(float x, float y) const {
        if (!menu.contains(x, y)) return std::nullopt;
        for (std::size_t i = 0; i < rows.size(); ++i)
            if (rows[i].contains(x, y)) return i;
        return std::nullopt;
    }
};

// Apple's smallest comfortable target: no row is shorter, whatever the settings say (v1: src/account_menu.h).
inline constexpr float kMinImageRowHeight = 44;

// The menu at the pointer: its top left at the press, one row per row, each `rowHeight` (at least 44) tall, as
// wide as the widest text with the padding; moved left and up so it stays inside the window.
inline ImageMenuLayout layoutImageMenu(float x, float y, std::size_t count, float widest, float windowWidth,
                                         float windowHeight, float styleRowHeight, float paddingX) {
    ImageMenuLayout out;
    const float rowHeight = std::max(styleRowHeight, kMinImageRowHeight);
    const float width = std::min(widest + 2 * paddingX, std::max(windowWidth, 0.0f));
    const float height = rowHeight * float(count);
    const float left = std::max(0.0f, std::min(x, windowWidth - width));
    const float top = std::max(0.0f, std::min(y, windowHeight - height));
    out.menu = {left, top, left + width, top + height};
    for (std::size_t i = 0; i < count; ++i) {
        const float rowTop = top + rowHeight * float(i);
        out.rows.push_back({left, rowTop, left + width, rowTop + rowHeight});
    }
    out.textMax = std::max(width - 2 * paddingX, 0.0f);
    return out;
}

class ImageMenuGesture {
public:
    // Closed; Held while the press that opened it (or a press on its row) is down; Open after that press lifted off
    // the row, standing for a click.
    enum class Phase : std::uint8_t { Closed, Held, Open };
    enum class Key : std::uint8_t { Up, Down, Enter, Escape, Other };

    struct Step {
        bool consumed = false;              // the event is the menu's: nothing under it sees it
        bool opened = false;
        bool closed = false;
        std::optional<std::size_t> chosen;  // the row picked: do it
        bool operator==(const Step& o) const {
            return consumed == o.consumed && opened == o.opened && closed == o.closed && chosen == o.chosen;
        }
    };

    // The model's broken variants, for the reversed witnesses of the trace (app/window/tests/image_menu_walk.cpp):
    // OpenCopies copies on the press that opens the menu; OffPressPasses hands a press off the menu, while it shows,
    // on to the transcript (a selection would start under it).
    enum class Fault : std::uint8_t { None, OpenCopies, OffPressPasses };
    Fault fault = Fault::None;

    Phase phase() const { return phase_; }
    bool open() const { return phase_ != Phase::Closed; }
    std::optional<std::size_t> lit() const { return lit_; }

    // A press. `secondary`: the right button (a two-finger click). `onImage`: the press is on a reply's image (the
    // host then lays the menu out at the press before the next event). A secondary press on an image opens the menu
    // there, closed or open; any other press while it shows is the menu's: on its row, held for the lift that picks
    // it; anywhere else, it closes the menu and goes no further.
    Step down(float x, float y, bool secondary, bool onImage, const ImageMenuLayout& layout) {
        Step s;
        if (secondary && onImage) {
            phase_ = Phase::Held;
            fresh_ = true;
            moved_ = false;
            ox_ = x;
            oy_ = y;
            lit_.reset();
            s.opened = s.consumed = true;
            if (fault == Fault::OpenCopies) s.chosen = 0;
            return s;
        }
        if (phase_ == Phase::Closed) return s;
        if (const auto row = layout.rowAt(x, y); row && !secondary) {
            phase_ = Phase::Held;
            fresh_ = false;
            lit_ = row;
            s.consumed = true;
            return s;
        }
        s = close(s);
        if (fault == Fault::OffPressPasses) s.consumed = false;
        return s;
    }

    // The pointer moved: the row under it is lit (off the row, nothing is, unless the keys lit it on an open menu).
    Step move(float x, float y, const ImageMenuLayout& layout) {
        Step s;
        if (phase_ == Phase::Closed) return s;
        if (phase_ == Phase::Held && fresh_ && std::hypot(x - ox_, y - oy_) > kStill) moved_ = true;
        const auto row = layout.rowAt(x, y);
        if (row || phase_ == Phase::Held || !keyed_) lit_ = row;
        s.consumed = phase_ == Phase::Held || layout.menu.contains(x, y);
        return s;
    }

    // The press lifted. On the row: picked, and the menu closes, unless it is the press that opened the menu and it
    // never moved (a click: the menu opens under the pointer). Otherwise the press that opened the menu leaves it open,
    // for a click; a press that began on the row closes it with nothing picked.
    Step up(float x, float y, const ImageMenuLayout& layout) {
        Step s;
        if (phase_ != Phase::Held) return s;
        s.consumed = true;
        if (const auto row = layout.rowAt(x, y); row && (!fresh_ || moved_)) {
            s.chosen = row;
            return close(s);
        }
        if (!fresh_) return close(s);
        phase_ = Phase::Open;
        lit_.reset();
        return s;
    }

    // A key while it is open: Up and Down light the rows (wrapping), Enter picks the lit row and closes, Escape closes;
    // any other key is taken and does nothing.
    Step key(Key k, std::size_t count) {
        Step s;
        if (phase_ != Phase::Open || count == 0) return s;
        s.consumed = true;
        switch (k) {
            case Key::Up:
                lit_ = lit_ ? (*lit_ + count - 1) % count : count - 1;
                keyed_ = true;
                return s;
            case Key::Down:
                lit_ = lit_ ? (*lit_ + 1) % count : 0;
                keyed_ = true;
                return s;
            case Key::Enter:
                s.chosen = lit_;
                return close(s);
            case Key::Escape:
                return close(s);
            case Key::Other:
                return s;
        }
        return s;
    }

    // The system took the press, the view scrolled, or the image or its tab went: closed, nothing picked.
    Step cancel() {
        Step s;
        if (phase_ == Phase::Closed) return s;
        return close(s);
    }

private:
    Step close(Step s) {
        phase_ = Phase::Closed;
        lit_.reset();
        keyed_ = fresh_ = moved_ = false;
        s.closed = s.consumed = true;
        return s;
    }

    Phase phase_ = Phase::Closed;
    std::optional<std::size_t> lit_;
    bool fresh_ = false;
    bool moved_ = false;
    bool keyed_ = false;
    float ox_ = 0, oy_ = 0;
    static constexpr float kStill = 3;      // points a click may move and still be one
};

// The flash's opacity `age` seconds after the copy: one smooth envelope, part of a sine, already showing on the
// copy's own frame (the input's visual change comes on the input), rising to `peak` at three eighths of the way and
// falling back to nothing at `duration`; zero before the copy and from `duration` on.
inline float imageFlashOpacity(double age, double duration, float peak) {
    if (age < 0 || duration <= 0 || age >= duration) return 0;
    return peak * float(std::sin(3.14159265358979323846 * (0.2 + 0.8 * age / duration)));
}

}  // namespace nexus::app::window
