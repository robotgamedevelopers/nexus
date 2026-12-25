// How an overlay comes by its hotkey: the application is asked for its settings, and the first that come, or the shipped
// ones when none do, register it. v1.0.80 src/main.cpp start and appEvent (its policy check), where the settings were
// read before the hotkey was registered. Time and the system's answer are arguments.
//
// Model: core/models/CoreOverlayLaunch.tla, walked by core/tests/overlay_launch_walk.cpp.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace nexus::core::window {

// The side that asks: whoever owns both the window and the application's connection.
class OverlaySettingsWait {
public:
    static constexpr double kSeconds = 5;

    // True once: ask now.
    bool ask(double now) noexcept {
        if (asked_at_) return false;
        asked_at_ = now;
        return true;
    }
    void configured() noexcept { configured_ = true; }
    // True once, when nothing came in time or the application is gone: use the shipped settings.
    bool fall_back(double now, bool application_gone) noexcept {
        if (configured_ || !(application_gone || (asked_at_ && now >= *asked_at_ + kSeconds))) return false;
        return configured_ = true;
    }

private:
    std::optional<double> asked_at_;
    bool configured_ = false;
};

struct OverlayHotkey {
    std::string code;             // a physical key's W3C code
    std::uint32_t modifiers = 0;  // interface::mod
    bool operator==(const OverlayHotkey& o) const noexcept { return code == o.code && modifiers == o.modifiers; }
};

// The side that registers.
class OverlayHotkeyHolder {
public:
    enum class Took : std::uint8_t {
        launched = 0,   // the first, registered
        refused_first,  // the first, and the system has it not to give: the overlay shows itself
        changed,        // another than before
        kept,           // not to be had: the one before is registered again
        same,           // nothing to do
    };

    // `claim` registers a hotkey in place of any other and says whether it did.
    template <typename Claim>
    Took take(const OverlayHotkey& want, Claim claim) {
        const bool first = !std::exchange(launched_, true);
        if (!first && want == wanted_) return Took::same;
        if (claim(want)) {
            held_ = true;
            wanted_ = want;
            return first ? Took::launched : Took::changed;
        }
        if (first) {
            wanted_ = want;
            return Took::refused_first;
        }
        held_ = claim(wanted_);
        return Took::kept;
    }

    bool held() const noexcept { return held_; }
    const OverlayHotkey& wanted() const noexcept { return wanted_; }

private:
    bool launched_ = false, held_ = false;
    OverlayHotkey wanted_;
};

}  // namespace nexus::core::window
