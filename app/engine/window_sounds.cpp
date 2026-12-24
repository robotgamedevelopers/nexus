#include "app/engine/window_sounds.h"

#include "app/starlark/json_lite.h"
#include "core/platform/platform.h"

#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>
#include <utility>

namespace nexus::app::engine {

namespace wa = window_audio;
namespace jl = nexus::starlark::detail;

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

// Writes the newest text it was given to its file, on a thread of its own, started by the first. The last is written
// before it ends.
class WindowSounds::Keeper {
public:
    explicit Keeper(std::string path) : path_(std::move(path)) {}
    ~Keeper() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ending_ = true;
        }
        wake_.notify_all();
        if (thread_.joinable()) thread_.join();
    }
    void write(std::string text) {
        std::lock_guard<std::mutex> lock(mutex_);
        next_ = std::move(text);
        if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
        wake_.notify_all();
    }
    void settle() {
        std::unique_lock<std::mutex> lock(mutex_);
        wake_.wait(lock, [this] { return !next_ && !writing_; });
    }

private:
    void run() {
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;) {
            wake_.wait(lock, [this] { return ending_ || next_.has_value(); });
            if (!next_) return;
            const std::string text = std::move(*next_);
            next_.reset();
            writing_ = true;
            lock.unlock();
            const auto status = core::platform::durable_replace(path_, text.data(), text.size());
            if (!status.ok()) std::fprintf(stderr, "nexus window: sound: %s: %s\n", path_.c_str(), status.what.c_str());
            lock.lock();
            writing_ = false;
            wake_.notify_all();
        }
    }

    const std::string path_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::thread thread_;
    std::optional<std::string> next_;
    bool ending_ = false, writing_ = false;
};

void WindowSounds::settle() {
    if (keeper_) keeper_->settle();
}

WindowSounds::~WindowSounds() = default;

WindowSounds::WindowSounds(wa::UiAudioOpen open, bool threaded, Host host)
    : sounding_(static_cast<bool>(open)), host_(std::move(host)), voice_(std::move(open), threaded) {}

void WindowSounds::keep(const std::string& home, const std::string& server) {
    namespace cp = core::platform;
    home_ = home;
    server_ = server;
    const std::string path = home + "/session-quiet.txt";
    keeper_ = std::make_unique<Keeper>(path);
    std::string defaults, sessions;
    if (!cp::read_file(home + "/quiet.txt", 4096, defaults).ok()) defaults.clear();
    // v1 read these with no bound of its own; a file past 4 MB is not one it wrote.
    if (!cp::read_file(path, 4u * 1024u * 1024u, sessions).ok()) sessions.clear();
    choices_.load(defaults, sessions);
}

std::string WindowSounds::key() const {
    const std::string heard = host_.server ? host_.server() : std::string{};
    return wa::SoundChoices::key(heard.empty() ? server_ : heard, host_.scope ? host_.scope() : std::string{});
}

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
    if (actions.array_val.empty()) return;
    // The last alone: of the cues asked for at once the voice plays the newest.
    const auto& action = actions.array_val.back();
    std::string what, cue;
    if (!action.is_object() || !action.get_string("do", what) || what != "sound" || !action.get_string("cue", cue)) {
        report(std::string(kWindowSoundsModule) + " event: not a sound: " + broker::dump_json(action));
    } else if (!play(cue, error, overlay)) {
        report(error);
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
    if (!keeper_ || conversation.empty()) {
        answer.get_string("no_conversation", refused);
        return refused;
    }
    auto rows = choices_.choose(conversation, wanted);
    voice_.setQuiet(wanted);
    keeper_->write(std::move(rows));
    return std::string{};
}

}  // namespace nexus::app::engine
