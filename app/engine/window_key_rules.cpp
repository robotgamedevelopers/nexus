#include "app/engine/window_key_rules.h"

#include "app/engine/ui_layer_store.h"
#include "app/engine/window_host.h"
#include "app/engine/window_keys.h"
#include "app/starlark/json_lite.h"

#include <algorithm>
#include <cstdio>
#include <utility>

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

bool read_list(const jl::JsonObject& object, const char* name, std::vector<std::string>& out) {
    const auto* value = field(object, name);
    const auto* list = value != nullptr ? value->as_array() : nullptr;
    if (list == nullptr) return false;
    out.clear();
    for (const auto& item : *list) {
        if (const auto* chord = item.as_string()) out.push_back(*chord);
    }
    return true;
}

bool read_chords(const starlark::StarlarkHost& game, const std::string& layer, std::vector<std::string>& window,
                 std::vector<std::string>& session, std::string& why) {
    jl::JsonValue value;
    if (!ask(game, "key_chords", "[" + layer + ",\"" + key_platform_name(kHostKeyPlatform) + "\"]", value, why)) {
        return false;
    }
    std::vector<std::string> of_window, of_session;
    const auto* object = value.as_object();
    if (object == nullptr || !read_list(*object, "window", of_window) || !read_list(*object, "session", of_session)) {
        why = "key_chords gave no lists";
        return false;
    }
    window = std::move(of_window);
    session = std::move(of_session);
    return true;
}

bool holds(const std::vector<std::string>& list, const std::string& chord) {
    return std::find(list.begin(), list.end(), chord) != list.end();
}

}  // namespace

void WindowKeyRules::refresh(const starlark::StarlarkHost& game, const sync::WindowSync* win) {
    Seen now{game.live_generation(), std::nullopt};
    if (win != nullptr) {
        if (const auto record = win->get(ui_layer_store::kLayerKind, ui_layer_store::kLayerKey)) now.layer = record->version;
    }
    if (seen_ && *seen_ == now) return;
    seen_ = now;
    std::string layer = window_layer_json(win);
    std::string why;
    known_ = read_chords(game, layer, window_, session_, why);
    if (known_) {
        layer_json_ = std::move(layer);
        return;
    }
    // The last layer the rules could read, then the shipped keys.
    std::string unread;
    known_ = read_chords(game, layer_json_, window_, session_, unread);
    if (!known_ && layer_json_ != "{}") {
        layer_json_ = "{}";
        known_ = read_chords(game, layer_json_, window_, session_, unread);
    }
    if (known_) {
        std::fprintf(stderr, "nexus window: the key rules cannot read the settings layer, the last good keys stand: %s\n",
                     why.c_str());
    }
}

bool WindowKeyRules::window_binds(const starlark::StarlarkHost& game, const sync::WindowSync* win,
                                  const std::string& chord) {
    refresh(game, win);
    return !known_ || holds(window_, chord);
}

SessionKeyAction WindowKeyRules::session_key(const starlark::StarlarkHost& game, const sync::WindowSync* win,
                                             const std::string& chord, bool repeated, bool menu_open, bool modal_open) {
    using Do = SessionKeyAction::Do;
    if (chord.empty()) return {};
    refresh(game, win);
    if (!known_) return {};
    if (!menu_open && !holds(session_, chord)) return {};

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
    const auto* close = field(*action, "close_menu");
    out.close_menu = close != nullptr && *close == jl::JsonValue(true);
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
