#include "app/engine/window_overlay.h"

#include "app/broker/json.h"
#include "app/engine/ui_layer_store.h"
#include "app/engine/window_host.h"
#include "app/engine/window_keys.h"
#include "app/starlark/json_lite.h"
#include "app/window/sound_events.h"

#include <algorithm>
#include <cstdio>

namespace nexus::app::engine {

namespace {

namespace jl = nexus::starlark::detail;
using broker::JsonValue;
using overlay_channel::FromCore;
using overlay_channel::ToCore;

bool read_modifiers(const std::string& names, std::uint32_t& out) {
    namespace mod = core::interface::mod;
    out = 0;
    for (std::size_t at = 0; at <= names.size();) {
        const auto end = std::min(names.find('+', at), names.size());
        const auto name = names.substr(at, end - at);
        if (name == "Command" || name == "Super") out |= mod::super;
        else if (name == "Option" || name == "Alt") out |= mod::alt;
        else if (name == "Control") out |= mod::control;
        else if (name == "Shift") out |= mod::shift;
        else return false;
        at = end + 1;
    }
    return true;
}

bool read_settings(const std::string& json, overlay_channel::OverlaySettings& out, std::string& why) {
    JsonValue value;
    if (!broker::parse_json(json, value, why)) return false;
    overlay_channel::OverlaySettings s;
    const auto number = [&](const char* name, double& into) {
        const auto* v = value.find(name);
        if (v == nullptr || !v->is_number()) return false;
        into = v->as_double();
        return true;
    };
    std::string modifiers;
    const auto* apps = value.is_object() ? value.find("hide_when_apps_open") : nullptr;
    if (apps == nullptr || !apps->is_array() || !number("show_seconds", s.timing.show_seconds) ||
        !number("hide_seconds", s.timing.hide_seconds) || !number("scale_from", s.timing.scale_from) ||
        !number("key_check_seconds", s.key_check_seconds) || !value.get_bool("protect_focus", s.protect_focus) ||
        !value.get_bool("foreground_priority", s.foreground_priority) || !value.get_bool("accessory", s.accessory) ||
        !value.get_string("hotkey_code", s.hotkey_code) || !value.get_string("hotkey_modifiers", modifiers)) {
        why = "a setting is missing or of the wrong kind";
        return false;
    }
    if (!read_modifiers(modifiers, s.hotkey_modifiers)) {
        why = "the hotkey needs a physical key code and modifiers such as Command or Command+Shift";
        return false;
    }
    s.hide_when_apps_open.clear();
    for (const auto& app : apps->array_val) {
        if (!app.is_string()) {
            why = "hide_when_apps_open is a list of bundle ids";
            return false;
        }
        s.hide_when_apps_open.push_back(app.string_val);
    }
    if (!overlay_channel::fits(s)) {
        why = "a setting is out of its range";
        return false;
    }
    out = std::move(s);
    return true;
}

}  // namespace

const char* WindowOverlay::heard(const core::interface::Channel& channel) {
    FromCore said{};
    if (!overlay_channel::decode(channel, said)) return nullptr;
    asked_ = true;
    switch (said) {
        case FromCore::ask:
            seen_.reset();
            sent_.clear();
            return nullptr;
        case FromCore::launched: return window::sound_event::kLaunched;
        case FromCore::shown: return window::sound_event::kOverlayShown;
        case FromCore::hidden: return window::sound_event::kOverlayHidden;
    }
    return nullptr;
}

void WindowOverlay::refresh(const starlark::StarlarkHost& game, const sync::WindowSync* win) {
    if (!asked_) return;
    const std::pair<std::uint64_t, std::uint64_t> now{
        game.live_generation(),
        win != nullptr ? win->record_version(ui_layer_store::kLayerKind, ui_layer_store::kLayerKey) : 0};
    if (seen_ && *seen_ == now) return;
    seen_ = now;
    const auto answer = game.call(kWindowOverlayModule, "settings", "[" + window_layer_json(win) + "]");
    overlay_channel::OverlaySettings settings;
    std::string why = answer.error;
    if (!answer.ok || !read_settings(answer.result_json, settings, why)) {
        if (why != reported_) std::fprintf(stderr, "nexus window: the overlay keeps its last settings: %s\n", why.c_str());
        reported_ = why;
        // Core waits with the hotkey for the first settings: they are the shipped ones, then.
        if (!sent_.empty()) return;
        settings = {};
    } else {
        reported_.clear();
    }
    auto payload = overlay_channel::payload_of(settings);
    if (payload == sent_) return;
    sent_ = payload;
    out_.push_back(overlay_channel::data(overlay_channel::kToCore, std::move(payload)));
}

void WindowOverlay::say(ToCore what) {
    if (asked_) out_.push_back(overlay_channel::data(overlay_channel::kToCore, {static_cast<std::uint8_t>(what)}));
}
void WindowOverlay::hide(bool hand_off) { say(hand_off ? ToCore::hide_hand_off : ToCore::hide); }
void WindowOverlay::show() { say(ToCore::show); }

bool WindowOverlay::lock_key(const starlark::StarlarkHost& game, const sync::WindowSync* win, const std::string& chord) {
    if (!asked_ || chord.empty()) return false;
    const auto answer = game.call(kWindowOverlayModule, "lock_key", "[" + jl::json_escape(chord) + "," + window_layer_json(win) +
                                                                      ",\"" + key_platform_name(kHostKeyPlatform) + "\"]");
    if (!answer.ok || answer.result_json != "true") return false;
    hide();
    return true;
}

}  // namespace nexus::app::engine
