// The window child's side of the overlay (core/window/overlay.h is the window's own): what the game says of it
// (scripts/views/window_overlay.star: the hotkey, its timings, what hides it) goes up to core, whenever the settings
// layer or a script changed; so does the wish that it hide or show; and what core says happened is a sound's event.
//
// It says nothing until core asks: a window with no overlay has no use for it.
#pragma once

#include "app/engine/overlay_channel.h"
#include "app/starlark/starlark.h"
#include "app/sync/sync.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::engine {

inline constexpr char kWindowOverlayModule[] = "scripts/views/window_overlay.star";

class WindowOverlay {
public:
    // Core's word: the event it is (window/sound_events.h), null for a question, or for what is not core's word.
    const char* heard(const core::interface::Channel& channel);
    bool asked() const noexcept { return asked_; }

    // Asks the game again when the layer or the scripts changed, and queues the settings that differ from the last sent.
    // Settings that do not resolve, or are out of range, leave the last good ones, with a line saying why.
    void refresh(const starlark::StarlarkHost& game, const sync::WindowSync* win);

    // `hand_off`: the keyboard goes to another program (the browser), not back to the app from before.
    void hide(bool hand_off = false);
    void show();
    // A key on the lock screen, which holds no part of the window but itself: whether the game took it.
    bool lock_key(const starlark::StarlarkHost& game, const sync::WindowSync* win, const std::string& chord);

    // What to send core, oldest first.
    std::vector<core::interface::Channel> take() { return std::exchange(out_, {}); }

private:
    void say(overlay_channel::ToCore what);

    bool asked_ = false;
    std::optional<std::pair<std::uint64_t, std::uint64_t>> seen_;  // the scripts and the layer last asked with
    std::vector<std::uint8_t> sent_;
    std::string reported_;  // the last error said, so that it is said once
    std::vector<core::interface::Channel> out_;
};

}  // namespace nexus::app::engine
