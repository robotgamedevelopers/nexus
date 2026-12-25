// What core and the window child say of the overlay, as channel data, the way the prompt's caret goes. Core speaks
// first: it asks, and a window that core never asked has no overlay and says nothing.
//
//   core to the window     ask, launched, shown, hidden
//   the window to core     its settings, and that the overlay hide or show
#pragma once

#include "app/store/codec.h"
#include "core/interface/interface.h"
#include "core/window/overlay.h"

#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

namespace nexus::app::engine::overlay_channel {

inline constexpr char kFromCore[] = "core.window.overlay", kToCore[] = "app.window.overlay";
inline constexpr std::uint64_t kChannelId = 0x4e584f56;
// v1.0.80's bounds (src/window_app.cpp:871-882, 1076): 64 apps, and 255 bytes of a bundle id.
inline constexpr std::size_t kMostApps = 64, kMostText = 255;

using core::window::OverlayNotice;
using core::window::OverlaySettings;

enum class FromCore : std::uint8_t { ask = 1, launched, shown, hidden };
enum class ToCore : std::uint8_t { settings = 1, hide, hide_hand_off, show };

inline core::interface::Channel data(const char* name, std::vector<std::uint8_t> payload) {
    return {core::interface::ChannelOp::data, kChannelId, name, {}, std::move(payload)};
}

inline core::interface::Channel encode(FromCore said) { return data(kFromCore, {static_cast<std::uint8_t>(said)}); }

inline core::interface::Channel encode(OverlayNotice notice) {
    switch (notice) {
        case OverlayNotice::launched: return encode(FromCore::launched);
        case OverlayNotice::shown: return encode(FromCore::shown);
        case OverlayNotice::hidden: break;
    }
    return encode(FromCore::hidden);
}

inline bool decode(const core::interface::Channel& channel, FromCore& out) {
    if (channel.name != kFromCore || channel.id != kChannelId || channel.op != core::interface::ChannelOp::data ||
        channel.payload.size() != 1 || channel.payload[0] < 1 || channel.payload[0] > 4) return false;
    out = static_cast<FromCore>(channel.payload[0]);
    return true;
}

// Whether `s` is one core may be given: v1's ranges, and a hotkey with a modifier.
inline bool fits(const OverlaySettings& s) {
    const auto within = [](double v, double least, double most) { return std::isfinite(v) && v >= least && v <= most; };
    if (!within(s.timing.show_seconds, 0, 1) || !within(s.timing.hide_seconds, 0, 1) ||
        !within(s.timing.scale_from, 0.5, 1) || !within(s.key_check_seconds, 0.01, 60) || s.hotkey_code.empty() ||
        s.hotkey_code.size() > kMostText || (s.hotkey_modifiers & 15u) == 0 || s.hotkey_modifiers > 15u ||
        s.hide_when_apps_open.size() > kMostApps) return false;
    for (const auto& app : s.hide_when_apps_open) if (app.empty() || app.size() > kMostText) return false;
    return true;
}

inline std::vector<std::uint8_t> payload_of(const OverlaySettings& s) {
    const auto parts = [](double v) { return static_cast<std::uint64_t>(std::llround(v * 1e6)); };
    store::Writer w;
    w.u8(static_cast<std::uint8_t>(ToCore::settings));
    for (const double v : {s.timing.show_seconds, s.timing.hide_seconds, s.timing.scale_from, s.key_check_seconds}) w.u64(parts(v));
    w.u8(static_cast<std::uint8_t>((s.protect_focus ? 1 : 0) | (s.foreground_priority ? 2 : 0) | (s.accessory ? 4 : 0)));
    w.str(s.hotkey_code);
    w.u32(s.hotkey_modifiers);
    w.u32(static_cast<std::uint32_t>(s.hide_when_apps_open.size()));
    for (const auto& app : s.hide_when_apps_open) w.str(app);
    return w.take();
}

// What the window asked; its settings in `settings` when that is what it is.
inline bool decode(const core::interface::Channel& channel, ToCore& out, OverlaySettings& settings) {
    if (channel.name != kToCore || channel.id != kChannelId || channel.op != core::interface::ChannelOp::data) return false;
    store::Reader r(channel.payload);
    const auto what = r.u8();
    if (!r.ok() || what < 1 || what > 4) return false;
    out = static_cast<ToCore>(what);
    if (out != ToCore::settings) return r.done();
    OverlaySettings s;
    for (double* v : {&s.timing.show_seconds, &s.timing.hide_seconds, &s.timing.scale_from, &s.key_check_seconds})
        *v = static_cast<double>(r.u64()) / 1e6;
    const auto flags = r.u8();
    s.protect_focus = (flags & 1) != 0;
    s.foreground_priority = (flags & 2) != 0;
    s.accessory = (flags & 4) != 0;
    s.hotkey_code = r.str_at_most(kMostText);
    s.hotkey_modifiers = r.u32();
    const auto apps = r.u32();
    if (!r.ok() || apps > kMostApps) return false;
    s.hide_when_apps_open.clear();
    for (std::uint32_t i = 0; i < apps; ++i) s.hide_when_apps_open.push_back(r.str_at_most(kMostText));
    if (!r.ok() || !r.done() || !fits(s)) return false;
    settings = std::move(s);
    return true;
}

}  // namespace nexus::app::engine::overlay_channel
