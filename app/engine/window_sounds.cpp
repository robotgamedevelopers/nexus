#include "app/engine/window_sounds.h"

#include "app/broker/ui_tool.h"
#include "app/engine/ui_layer_store.h"
#include "app/starlark/json_lite.h"
#include "core/platform/platform.h"

#include <cmath>
#include <cstdio>
#include <utility>

namespace nexus::app::engine {

namespace wa = window_audio;
namespace jl = nexus::starlark::detail;

std::string sound_layer_json(const sync::WindowSync* win) {
    if (win == nullptr) return "{}";
    const auto record = win->get(ui_layer_store::kLayerKind, ui_layer_store::kLayerKey);
    const auto document = record ? ui_layer_store::record_text(*record) : std::nullopt;
    broker::JsonValue layer;
    std::string why;
    if (!document || !broker::parse_json(*document, layer, why)) return "{}";
    const auto* settings = layer.find("settings");
    return settings != nullptr && settings->is_object() ? broker::ui_json(*settings) : "{}";
}

bool read_cue(const broker::JsonValue& cue, wa::Chirp& out, std::string& error) {
    out = wa::Chirp{};
    const auto* parts = cue.is_object() ? cue.find("parts") : nullptr;
    if (parts == nullptr || !parts->is_array()) {
        error = "a cue is an object with a list of parts";
        return false;
    }
    if (parts->array_val.size() > static_cast<std::size_t>(wa::kChirpMostParts)) {
        error = "a cue has at most " + std::to_string(wa::kChirpMostParts) + " parts";
        return false;
    }
    std::vector<wa::Chirp> read;
    for (const auto& item : parts->array_val) {
        wa::Chirp part;
        if (!item.is_object()) {
            error = "a cue's part is an object";
            return false;
        }
        const auto number = [&](const char* name, float& value, double least, double most) {
            const auto* v = item.find(name);
            if (v == nullptr) return true;
            if (v->is_number() && v->as_double() >= least && v->as_double() <= most) {
                value = static_cast<float>(v->as_double());
                return true;
            }
            error = std::string(name) + " is out of its range";
            return false;
        };
        const auto flag = [&](const char* name, bool& value) {
            const auto* v = item.find(name);
            if (v == nullptr) return true;
            if (v->is_bool()) {
                value = v->bool_val;
                return true;
            }
            error = std::string(name) + " is true or false";
            return false;
        };
        if (!number("from_hz", part.startHz, 40, 8000) || !number("to_hz", part.endHz, 40, 8000) ||
            !number("duration_ms", part.durationMs, 5, 1500) || !number("gain", part.gain, 0, 1) ||
            !flag("synth", part.synth) || !number("notes", part.notes, 1, wa::kChirpMostNotes) ||
            !number("attack_ms", part.attackMs, 0, 100) || !number("decay_ms", part.decayMs, 0, 4000) ||
            !number("sweep_ms", part.sweepMs, 0, 1000) || !number("gap_ms", part.gapMs, 0, 1000) ||
            !flag("noise", part.noise)) {
            return false;
        }
        const bool shaped = part.attackMs > 0 || part.decayMs > 0 || part.sweepMs > 0 || part.noise;
        if (part.notes != std::floor(part.notes) || (shaped && part.notes != 1)) {
            error = "notes is a whole number, and 1 for a shaped part";
            return false;
        }
        read.push_back(std::move(part));
    }
    if (read.empty()) return true;
    out = read.front();
    out.then.assign(read.begin() + 1, read.end());
    return true;
}

WindowSounds::WindowSounds(wa::UiAudioOpen open, bool threaded, Host host)
    : sounding_(static_cast<bool>(open)), host_(std::move(host)), voice_(std::move(open), threaded) {}

void WindowSounds::keep(const std::string& home, const std::string& server) {
    namespace cp = core::platform;
    server_ = server;
    choices_path_ = home + "/session-quiet.txt";
    std::string defaults, sessions;
    if (!cp::read_file(home + "/quiet.txt", 4096, defaults).ok()) defaults.clear();
    // v1 read these with no bound of its own; a file past 4 MB is not one it wrote.
    if (!cp::read_file(choices_path_, 4u * 1024u * 1024u, sessions).ok()) sessions.clear();
    choices_.load(defaults, sessions);
}

std::string WindowSounds::key() const { return wa::SoundChoices::key(server_, host_.scope ? host_.scope() : std::string{}); }

bool WindowSounds::quiet() const { return choices_.quiet(key()); }

bool WindowSounds::call(const char* fn, const std::string& args_json, broker::JsonValue& out, std::string& error) const {
    std::string text;
    if (!host_.call(kWindowSoundsModule, fn, args_json, text)) {
        error = std::string(kWindowSoundsModule) + " " + fn + ": " + text;
        return false;
    }
    if (broker::parse_json(text, out, error)) return true;
    error = std::string(kWindowSoundsModule) + " " + fn + ": " + error;
    return false;
}

void WindowSounds::report(const std::string& error) {
    if (error == reported_) return;
    reported_ = error;
    std::fprintf(stderr, "nexus window: sound: %s\n", error.c_str());
}

void WindowSounds::raise(const std::string& event, bool overlay) {
    if (!sounding_ || (!overlay && !host_.draws_content())) return;
    broker::JsonValue actions;
    std::string error;
    if (!call("event", "[" + jl::json_escape(event) + "," + host_.layer_json() + "]", actions, error)) {
        report(error);
        return;
    }
    if (!actions.is_array()) return report(std::string(kWindowSoundsModule) + " event: not a list of actions");
    for (const auto& action : actions.array_val) {
        std::string what, cue;
        if (!action.is_object() || !action.get_string("do", what) || what != "sound" || !action.get_string("cue", cue)) {
            report(std::string(kWindowSoundsModule) + " event: not a sound: " + broker::dump_json(action));
        } else if (!play(cue, error, overlay)) {
            report(error);
        }
    }
}

bool WindowSounds::play(const std::string& cue, std::string& error, bool overlay) {
    if (!sounding_ || (!overlay && !host_.draws_content())) return true;
    voice_.setQuiet(quiet());       // the selected conversation's, before every cue
    broker::JsonValue shape;
    if (!call("cue", "[" + jl::json_escape(cue) + "," + host_.layer_json() + "]", shape, error)) return false;
    std::string why;
    if (shape.is_object() && shape.get_string("error", why)) {
        error = why;
        return false;
    }
    wa::Chirp chirp;
    if (!read_cue(shape, chirp, why)) {
        error = "sounds." + cue + ": " + why;
        return false;
    }
    voice_.play(chirp);
    return true;
}

std::optional<std::string> WindowSounds::command(const std::string& text) {
    if (text.find('/') == std::string::npos || !host_.call) return std::nullopt;
    broker::JsonValue answer;
    std::string error;
    if (!call("quiet_command", "[" + jl::json_escape(text) + "]", answer, error)) {
        report(error);
        return std::nullopt;
    }
    if (!answer.is_object()) return std::nullopt;
    std::string refused;
    if (answer.get_string("refused", refused)) return refused;
    bool wanted = false;
    const auto conversation = key();
    if (!answer.get_bool("quiet", wanted)) return std::nullopt;
    if (choices_path_.empty() || conversation.empty()) {
        answer.get_string("no_conversation", refused);
        return refused;
    }
    const auto rows = choices_.choose(conversation, wanted);
    voice_.setQuiet(wanted);
    // Written here, on the window's loop, as the roster's selection is (app/engine/roster_selection.h): one small file
    // on a command the person types.
    if (const auto status = core::platform::durable_replace(choices_path_, rows.data(), rows.size()); !status.ok()) {
        return status.what;
    }
    return std::string{};
}

}  // namespace nexus::app::engine
