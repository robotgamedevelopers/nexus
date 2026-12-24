#include "app/engine/window_key_rules.h"

#include "app/engine/ui_layer_store.h"
#include "app/engine/window_band.h"
#include "app/engine/window_keys.h"
#include "app/starlark/json_lite.h"

#include <algorithm>
#include <cstdio>

namespace nexus::app::engine {

namespace {

namespace jl = nexus::starlark::detail;

constexpr char kRules[] = "scripts/views/window_rules.star";

bool ask(const starlark::StarlarkHost& game, const char* fn, const std::string& args, jl::JsonValue& out,
         std::string& why) {
    const auto result = game.call(kRules, fn, args);
    if (!result.ok) {
        why = result.error;
        return false;
    }
    return jl::parse_json(result.result_json, out, why);
}

const jl::JsonValue* field(const jl::JsonObject& object, const char* name) {
    const auto it = object.find(name);
    return it == object.end() ? nullptr : &it->second;
}

bool read_chords(const starlark::StarlarkHost& game, const std::string& layer, std::vector<std::string>& out,
                 std::string& why) {
    jl::JsonValue value;
    if (!ask(game, "session_chords", "[" + layer + ",\"" + key_platform_name(kHostKeyPlatform) + "\"]", value, why)) {
        return false;
    }
    const auto* list = value.as_array();
    if (list == nullptr) {
        why = "session_chords gave no list";
        return false;
    }
    out.clear();
    for (const auto& item : *list) {
        if (const auto* chord = item.as_string(); chord != nullptr && !chord->empty()) out.push_back(*chord);
    }
    return true;
}

}  // namespace

SessionKeyAction WindowKeyRules::session_key(const starlark::StarlarkHost& game, const sync::WindowSync* win,
                                             const std::string& chord, bool repeated, bool menu_open, bool modal_open) {
    using Do = SessionKeyAction::Do;
    if (chord.empty()) return {};
    Seen now{game.live_generation(), std::nullopt};
    if (win != nullptr) {
        if (const auto record = win->get(ui_layer_store::kLayerKind, ui_layer_store::kLayerKey)) now.layer = record->version;
    }
    if (!seen_ || !(*seen_ == now)) {
        layer_json_ = window_layer_json(win);
        std::string why;
        if (!read_chords(game, layer_json_, chords_, why)) {
            std::fprintf(stderr, "nexus window: the key rules refused the settings layer, the shipped keys stand: %s\n",
                         why.c_str());
            layer_json_ = "{}";
            if (!read_chords(game, layer_json_, chords_, why)) {
                std::fprintf(stderr, "nexus window: the key rules failed: %s\n", why.c_str());
            }
        }
        seen_ = now;
    }
    if (!menu_open && std::find(chords_.begin(), chords_.end(), chord) == chords_.end()) return {};

    std::string args = "[" + jl::json_escape(chord);
    args += repeated ? ",true" : ",false";
    args += menu_open ? ",true" : ",false";
    args += modal_open ? ",true," : ",false,";
    args += layer_json_ + ",\"" + key_platform_name(kHostKeyPlatform) + "\"]";
    jl::JsonValue value;
    std::string why;
    if (!ask(game, "session_key", args, value, why)) {
        std::fprintf(stderr, "nexus window: the key rules failed on %s: %s\n", chord.c_str(), why.c_str());
        return {};
    }
    const auto* action = value.as_object();
    if (action == nullptr) return {};
    const auto* what = field(*action, "do");
    const auto* said = what != nullptr ? what->as_string() : nullptr;
    const std::string name = said != nullptr ? *said : std::string();
    SessionKeyAction out;
    if (name == "step_session" || name == "menu_step") {
        const auto* by = field(*action, "by");
        const auto* wrap = field(*action, "wrap");
        out.what = Do::Step;
        out.by = by != nullptr && *by == jl::JsonValue(std::int64_t{-1}) ? -1 : 1;
        out.wrap = wrap == nullptr || *wrap != jl::JsonValue(false);
    } else if (name == "menu_pick") {
        out.what = Do::Pick;
    } else if (name == "menu_close") {
        out.what = Do::Close;
    } else if (name == "stop") {
        out.what = Do::Stop;
    } else {
        out.what = Do::Taken;
    }
    return out;
}

}  // namespace nexus::app::engine
