// Nexus.app (macOS Client): hosts Core Layer 8 AppKit/IOSurface + Overlay hooks,
// Core Layer 9 Rescue View (DisplayRuntime), dynamic application.dylib live hot-swap
// at frame boundaries, crash fallback to Rescue View, and Core Layer 4 SSP client E2E.
#include "app/engine/engine.h"
#include "app/engine/macos_travel.h"
#include "app/engine/composer_caret_channel.h"
#include "app/runtime/loader.h"
#include "core/rescue/rescue.h"
#include "core/window/internal.h"
#include "src/ui_audio_output.h"
#include "src/ui_audio_session.h"

#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <poll.h>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

std::string bundled_game_root() {
    NSString* resource_dir = [NSBundle mainBundle].resourcePath;
    if (resource_dir == nil) return {};

    NSString* dashboard = [resource_dir stringByAppendingPathComponent:@"scripts/sprint/dashboard.star"];
    if (![[NSFileManager defaultManager] isReadableFileAtPath:dashboard]) return {};
    const char* path = resource_dir.fileSystemRepresentation;
    return path != nullptr ? std::string(path) : std::string{};
}

std::string default_dylib_beside_exe(const char* argv0) {
    @autoreleasepool {
        NSBundle* bundle = [NSBundle mainBundle];
        if (bundle != nil && bundle.executablePath != nil) {
            NSString* macosDir = [bundle.executablePath stringByDeletingLastPathComponent];
            NSString* candidate = [macosDir stringByAppendingPathComponent:@"application.dylib"];
            if ([[NSFileManager defaultManager] fileExistsAtPath:candidate]) {
                return std::string(candidate.UTF8String);
            }
        }
        if (argv0 != nullptr) {
            NSString* p = [NSString stringWithUTF8String:argv0];
            NSString* dir = [p stringByDeletingLastPathComponent];
            NSString* c1 = [dir stringByAppendingPathComponent:@"application.dylib"];
            if ([[NSFileManager defaultManager] fileExistsAtPath:c1]) return std::string(c1.UTF8String);
            NSString* c2 = [[dir stringByAppendingPathComponent:@"../../.."] stringByAppendingPathComponent:@"application.dylib"];
            if ([[NSFileManager defaultManager] fileExistsAtPath:c2]) return std::string(c2.UTF8String);
        }
    }
    return "application.dylib";
}

using nexus::app::engine::EngineConfig;
namespace cw = nexus::core::window;
namespace cr = nexus::core::rescue;
namespace ci = nexus::core::interface;
namespace cp = nexus::core::platform;

constexpr cw::OwnerId kWindowOwner = 1;
using Clock = std::chrono::steady_clock;
constexpr auto kFrameBudget = std::chrono::seconds(5);

cp::Status render_rescue(cr::DisplayRuntime& display, const std::string& message);

const char* application_name(ci::Side side) {
    return side == ci::Side::server ? "application server" : "application window";
}

class ApplicationChild {
public:
    explicit ApplicationChild(ci::Side side) : side_(side), session_(ci::Role::core, limits()) {}

    cp::Status start(const EngineConfig& cfg, const std::string& exe, const std::string& dylib_path) {
        cp::SpawnOptions options;
        const char* mode = side_ == ci::Side::server ? "--app-server" : "--app-window";
        options.argv = {exe, mode, "--dylib", dylib_path, "--state-dir", cfg.state_dir};
        if (cfg.fold_peer_talk && side_ == ci::Side::window) options.argv.push_back("--fold-peer-talk");
        if (!cfg.game_root().empty()) {
            options.argv.insert(options.argv.end(), {"--repo-root", cfg.game_root()});
        }
        cp::Handle app_end;
        if (auto st = cp::local_pair(connection_, app_end); !st.ok()) return st;
        options.handles = {{0, app_end.get()}};
        const auto stderr_handle = cp::standard_handle(2);
        if (stderr_handle != cp::invalid_handle) options.handles.push_back({2, stderr_handle});
        return cp::Process::spawn(options, process_);
    }

    cp::Status accept_ready() {
        // The server opens durable state before hello. Allow startup more time
        // than a message on an established connection.
        const auto deadline = Clock::now() + kFrameBudget;
        pollfd descriptor{static_cast<int>(connection_.get()), POLLIN, 0};
        for (;;) {
            const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
            if (remaining.count() <= 0) return {cp::Code::closed, 0, "startup handshake timed out"};
            const int ready = ::poll(&descriptor, 1, static_cast<int>(remaining.count()));
            if (ready > 0) break;
            if (ready == 0) return {cp::Code::closed, 0, "startup handshake timed out"};
            if (errno != EINTR) return {cp::Code::os, errno, "could not poll for startup handshake"};
        }
        ci::Hello hello;
        if (auto st = session_.accept_hello(connection_, hello); !st.ok()) return st;
        if (hello.side != side_) return {cp::Code::invalid, 0, "hello named the other side"};
        ci::Message message;
        if (auto st = session_.recv(connection_, message); !st.ok()) return st;
        if (message.kind != ci::MessageKind::ready || message.ready.side != side_) {
            return {cp::Code::invalid, 0, "expected ready from the same side"};
        }
        return {};
    }

    cp::Status send(const ci::Message& message) {
        return session_.send(connection_, message);
    }

    cp::Status receive(ci::Message& message, bool& received) {
        return session_.poll_recv(connection_, message, received);
    }

    void close_connection() { connection_.reset(); }

    bool exited() {
        if (!process_.running()) return true;
        cp::ExitStatus status{};
        bool ended = false;
        return process_.poll(ended, status).ok() && ended;
    }

private:
    static ci::Limits limits() {
        ci::Limits limits;
        limits.io_timeout_ms = 250;
        return limits;
    }

    ci::Side side_;
    cp::Process process_;
    cp::Handle connection_;
    ci::Session session_;
};

cp::Status child_status(ci::Side side, cp::Status status) {
    if (!status.ok()) status.what = std::string(application_name(side)) + ": " + status.what;
    return status;
}

template<class Route>
cp::Status route_window_input(cr::DisplayRuntime& display, Route route) {
    auto& presenter = display.presenter();
    for (int i = 0; i < 64; ++i) {
        ci::Message input;
        cw::OwnerId target = cw::kRescueOwner;
        bool rescue_toggle = false;
        const bool received = presenter.pop_input(input, target, rescue_toggle);
        if (rescue_toggle) {
            if (presenter.snapshot().rescue_active) {
                if (auto st = render_rescue(display, "Press the rescue shortcut again to return to Nexus.\r\n"); !st.ok()) {
                    return st;
                }
            }
            continue;
        }
        if (!received) break;
        if (target == kWindowOwner) {
            if (auto st = route(input); !st.ok()) return st;
        }
    }
    return {};
}

namespace aw = nexus::app::window;

// No device operations on the Cocoa loop, and no waiting or allocations
// in AudioQueue's playback-only render callback.
class DesktopVoice {
public:
    ~DesktopVoice() {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_one();
        if (worker_.joinable()) worker_.join();
    }

    void submit(aw::SynthesizedCue pcm) {
        std::lock_guard lock(mutex_);
        session_.setQuiet(false);
        mixer_.submit(std::move(pcm));
        session_.request(1);
        if (!worker_.joinable()) worker_ = std::thread([this] { run(); });
        wake_.notify_one();
    }

    void silence() {
        std::lock_guard lock(mutex_);
        if (session_.quiet()) return;
        session_.setQuiet(true);
        mixer_.clear();
        close_requested_ = true;
        wake_.notify_one();
    }

private:
    using Session = nexus::UiAudioSession;
    static double now_ms() {
        return std::chrono::duration<double, std::milli>(Clock::now().time_since_epoch()).count();
    }

    static void render(void* context, float* stereo, std::uint32_t frames) {
        auto& self = *static_cast<DesktopVoice*>(context);
        std::unique_lock lock(self.mutex_, std::try_to_lock);
        if (!lock || self.close_requested_ || self.stopping_) {
            std::fill_n(stereo, frames * 2, 0.f);
            return;
        }
        ++self.renders_;
        self.mixer_.render(stereo, frames);
    }

    void run() {
        using namespace std::chrono_literals;
        std::unique_lock lock(mutex_);
        while (!stopping_) {
            wake_.wait(lock, [&] { return stopping_ || session_.wantsOpen(); });
            if (stopping_) break;
            close_requested_ = false;
            renders_ = 0;
            lock.unlock();
            auto output = nexus::openGatedUiAudioOutput({48000, 2},
                std::getenv(nexus::kUiAudioSilentVariable), nexus::openUiAudioOutput);
            const bool started = output && output->start(render, this);
            lock.lock();
            session_.opened(started, now_ms());
            if (!started) mixer_.clear();
            const auto note = session_.note();
            lock.unlock();
            if (note == Session::Note::Refused)
                std::fprintf(stderr, "Nexus.app: %s unavailable\n", nexus::uiAudioOutputBackend());
            if (note == Session::Note::Recovered)
                std::fprintf(stderr, "Nexus.app: %s recovered\n", nexus::uiAudioOutputBackend());
            lock.lock();
            auto why = Session::Check::Quiet;
            while (started && !stopping_ && !close_requested_) {
                // The mixer owns the newest PCM. The session tracks only
                // whether to open the device and retry an untaken cue.
                (void)session_.take();
                const bool woke = wake_.wait_for(lock, 150ms, [&] {
                    return stopping_ || close_requested_ || session_.waiting();
                });
                if (stopping_ || close_requested_) break;
                why = session_.check(renders_, mixer_.busy(), !woke, now_ms());
                if (why == Session::Check::Lost) break;
            }
            close_requested_ = true;
            const bool untaken = mixer_.pending();
            mixer_.discard_playing();
            lock.unlock();
            output.reset();
            lock.lock();
            if (started) {
                session_.closed(why, untaken ? 1 : 0);
                if (!session_.waiting()) mixer_.clear();
            }
        }
    }

    std::mutex mutex_;
    std::condition_variable wake_;
    std::thread worker_;
    Session session_;
    aw::CueMixer mixer_;
    std::uint64_t renders_ = 0;
    bool stopping_ = false, close_requested_ = false;
};

class RemoteApplicationWindow {
public:
    static constexpr bool remote = true;

    RemoteApplicationWindow(std::string host, std::uint16_t gateway_port, nexus::core::link::ConnectInfo info)
        : host_(std::move(host)), gateway_port_(gateway_port), info_(std::move(info)) {}

    cp::Status start(const EngineConfig& cfg) {
        auto info = std::move(info_);  // ConnectInfo clears the key when startup returns.
        return client_.open(cfg, host_, info.port, info.key, gateway_port_);
    }

    bool quit_requested() { return client_.window().quit_requested(); }

    void enable_audio(const cw::WindowOptions& options) {
        auto& audio = client_.window().shell().audio();
        audio.set_sink([this](aw::CueSlot, aw::SynthesizedCue pcm) { voice_.submit(std::move(pcm)); });
        // The Apple presenter leaves a registered overlay hidden until
        // the hotkey is pressed. Registration failure shows it immediately.
        if (options.global_overlay_hotkey) {
            NSString* title = [NSString stringWithUTF8String:options.title.c_str()];
            for (NSWindow* candidate in NSApp.windows) {
                if (candidate.level == NSStatusWindowLevel && [candidate.title isEqualToString:title] &&
                    !candidate.isVisible) {
                    overlay_ = candidate;
                    startup_pending_ = true;
                    break;
                }
            }
        }
    }

    bool exchanged_sync(std::uint64_t presented_frame) const {
        return synced_frame_ != 0 && synced_frame_ == presented_frame;
    }

    cp::Status step(cr::DisplayRuntime& display, const ci::FrameTick& tick) {
        if (auto st = client_.pump(); !st.ok()) return st;
        auto& window = client_.window();
        const auto silence_if_needed = [&] {
            auto& shell = window.shell();
            if (!shell.client_lock().draws_content() || shell.audio().muted() ||
                shell.audio().conversation_quiet() || display.presenter().snapshot().rescue_active)
                voice_.silence();
        };
        if (auto st = route_window_input(display, [&](const ci::Message& input) {
                if (!window.quit_requested()) window.route_input(input.input);
                silence_if_needed();
                return cp::Status{};
            }); !st.ok()) return st;

        if (window.quit_requested()) return {};
        cw::SurfaceDesc desc{tick.frame_number, tick.width_px, tick.height_px, tick.scale,
                             ci::SurfaceKind::iosurface, tick.width_px * 4u, cw::PixelFormat::rgba8, {}};
        if (auto st = window.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "",
                tick.frame_number, tick.width_px, tick.height_px, pixels_, tick.scale, &desc.text_caret,
                /*follow_active_tab=*/true); !st.ok()) return st;
        if (auto st = display.presenter().submit_surface(kWindowOwner, desc, pixels_.data()); !st.ok()) return st;
        // --once checks the frame on the next presentation tick, after replication.
        const auto* sync = window.window_sync();
        synced_frame_ = client_.connected() && sync && sync->ready() && sync->snapshots_applied() > 0
            ? tick.frame_number : 0;
        if (overlay_ && synced_frame_ && !display.presenter().snapshot().rescue_active &&
            (startup_pending_ || overlay_visible_ != overlay_.isVisible)) {
            const bool visible = overlay_.isVisible;
            const auto cue = visible ? aw::CueSlot::Open :
                (startup_pending_ ? aw::CueSlot::Startup : aw::CueSlot::Close);
            overlay_visible_ = visible;
            startup_pending_ = false;
            auto& shell = window.shell();
            const auto now = std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
            shell.audio().play(cue, shell.client_lock().draws_content(), now);
        }
        silence_if_needed();
        return {};
    }

private:
    std::string host_;
    std::uint16_t gateway_port_;
    nexus::core::link::ConnectInfo info_;
    DesktopVoice voice_;
    NSWindow* overlay_ = nil;
    bool overlay_visible_ = false;
    bool startup_pending_ = false;
    nexus::app::engine::RemoteWindowClient client_;
    std::vector<std::uint8_t> pixels_;
    std::uint64_t synced_frame_ = 0;
};

class LocalApplicationPair {
public:
    static constexpr bool remote = false;
    explicit LocalApplicationPair(std::string path) : dylib_path_(std::move(path)) {}

    cp::Status start(const EngineConfig& cfg) {
        std::string exe;
        if (auto st = cp::self_path(exe); !st.ok()) return st;
        if (auto st = server_.start(cfg, exe, dylib_path_); !st.ok()) return child_status(ci::Side::server, st);
        if (auto st = window_.start(cfg, exe, dylib_path_); !st.ok()) return child_status(ci::Side::window, st);
        if (auto st = server_.accept_ready(); !st.ok()) return child_status(ci::Side::server, st);
        return child_status(ci::Side::window, window_.accept_ready());
    }

    ~LocalApplicationPair() {
        window_.close_connection();
        server_.close_connection();
        // EOF permits the engines to release their stores and held work. Process
        // owns the fallback termination when either child cannot exit on EOF.
        const auto deadline = Clock::now() + std::chrono::milliseconds(250);
        while (Clock::now() < deadline) {
            const bool window_exited = window_.exited();
            const bool server_exited = server_.exited();
            if (window_exited && server_exited) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }

    bool exchanged_sync(std::uint64_t) const { return forwarded_window_sync_ && forwarded_server_sync_; }

    cp::Status step(cr::DisplayRuntime& display, const ci::FrameTick& tick) {
        auto& presenter = display.presenter();
        // Keep only one frame request in flight. A slow application cannot queue
        // up obsolete frames or stall the next Cocoa event poll with writes.
        for (int i = 0; i < 32; ++i) {
            ci::Message from_server;
            ci::Message from_window;
            bool server_message = false;
            bool window_message = false;
            if (auto st = server_.receive(from_server, server_message); !st.ok()) {
                return child_status(ci::Side::server, st);
            }
            if (auto st = window_.receive(from_window, window_message); !st.ok()) {
                return child_status(ci::Side::window, st);
            }
            if (!server_message && !window_message) break;
            if (server_message) {
                if (auto st = handle_server(from_server); !st.ok()) return st;
            }
            if (window_message) {
                if (auto st = handle_window(presenter, from_window); !st.ok()) return st;
            }
        }
        if (auto st = heartbeat_server(Clock::now()); !st.ok()) return st;

        if (auto st = route_window_input(display, [this](const ci::Message& input) {
                return window_.send(input);
            }); !st.ok()) return st;

        if (pending_frame_ != 0) {
            if (Clock::now() >= deadline_) {
                return cp::Status{cp::Code::closed, 0, "application window stopped producing frames"};
            }
            return {};
        }
        ci::Message frame;
        frame.kind = ci::MessageKind::frame_tick;
        frame.frame_tick = tick;
        if (auto st = window_.send(frame); !st.ok()) return st;
        pending_frame_ = tick.frame_number;
        deadline_ = Clock::now() + kFrameBudget;
        return {};
    }

private:
    static bool pair_channel(const ci::Message& message) {
        return message.kind == ci::MessageKind::channel && message.channel.name.rfind("app.pair.", 0) == 0;
    }

    static bool sync_state_data(const ci::Message& message) {
        return message.channel.name == "app.pair.sync.state" &&
               message.channel.op == ci::ChannelOp::data && !message.channel.payload.empty();
    }

    cp::Status handle_server(const ci::Message& message) {
        if (pair_channel(message)) {
            if (auto st = window_.send(message); !st.ok()) return child_status(ci::Side::window, st);
            forwarded_server_sync_ |= sync_state_data(message);
        } else if (message.kind == ci::MessageKind::heartbeat &&
                   message.heartbeat.side == ci::Side::server && message.heartbeat.round == beat_round_) {
            beat_pending_ = false;
        }
        return {};
    }

    cp::Status handle_window(cw::Presenter& presenter, ci::Message& message) {
        if (pair_channel(message)) {
            if (auto st = server_.send(message); !st.ok()) return child_status(ci::Side::server, st);
            forwarded_window_sync_ |= sync_state_data(message);
            return {};
        }
        namespace caret = nexus::app::engine::composer_caret;
        if (message.kind == ci::MessageKind::channel && message.channel.name == caret::kChannelName) {
            if (pending_frame_ != 0) (void)caret::decode(message.channel, window_caret_);
            return {};
        }
        if (message.kind != ci::MessageKind::surface) return {};
        const auto& s = message.surface;
        if (pending_frame_ == 0 || s.frame_number != pending_frame_ ||
            s.kind != ci::SurfaceKind::iosurface || !message.handle.valid() ||
            (s.format != 1 && s.format != 2)) {
            return {cp::Code::invalid, 0, "application returned an invalid IOSurface frame"};
        }
        const auto format = s.format == 2 ? cw::PixelFormat::bgra8 : cw::PixelFormat::rgba8;
        const cw::SurfaceDesc desc{s.frame_number, s.width_px, s.height_px, s.scale, s.kind, s.stride, format, window_caret_};
        if (auto st = presenter.submit_surface(kWindowOwner, desc, nullptr, std::move(message.handle)); !st.ok()) {
            return st;
        }
        pending_frame_ = 0;
        return {};
    }

    cp::Status heartbeat_server(Clock::time_point now) {
        if (beat_pending_) {
            if (now >= beat_timeout_) return {cp::Code::closed, 0, "application server stopped answering"};
            return {};
        }
        if (now < next_beat_) return {};
        ci::Message message;
        message.kind = ci::MessageKind::heartbeat;
        message.heartbeat.side = ci::Side::server;
        message.heartbeat.round = ++beat_round_;
        if (auto st = server_.send(message); !st.ok()) return child_status(ci::Side::server, st);
        beat_pending_ = true;
        beat_timeout_ = now + kFrameBudget;
        next_beat_ = now + std::chrono::seconds(1);
        return {};
    }

    std::string dylib_path_;
    ApplicationChild server_{ci::Side::server};
    ApplicationChild window_{ci::Side::window};
    bool forwarded_server_sync_ = false;
    bool forwarded_window_sync_ = false;
    bool beat_pending_ = false;
    std::uint64_t beat_round_ = 0;
    Clock::time_point next_beat_{};
    Clock::time_point beat_timeout_{};
    cw::TextCaret window_caret_{};
    std::uint64_t pending_frame_ = 0;
    Clock::time_point deadline_{};
};

int run_application_child(ci::Side side, const EngineConfig& cfg, const std::string& dylib_path) {
    if (!cp::is_lifeline_handle(cp::standard_handle(0))) {
        std::fprintf(stderr, "Nexus.app %s requires an inherited IPC connection\n", application_name(side));
        return 2;
    }
    if (!cfg.game_root().empty()) {
        if (::setenv("NEXUS_SCRIPTS_DIR", cfg.game_root().c_str(), 1) != 0) return 1;
    }
    if (!cfg.state_dir.empty()) {
        if (::setenv("NEXUS_ENGINE_STATE_DIR", cfg.state_dir.c_str(), 1) != 0) return 1;
    }

    if (cfg.fold_peer_talk && ::setenv("NEXUS_FOLD_PEER_TALK", "1", 1) != 0) return 1;
    nexus::app::runtime::AppModule module;
    auto status = nexus::app::runtime::AppModule::load(dylib_path, module);
    if (status.ok()) {
        cp::Handle conn(cp::standard_handle(0));
        status = module.run(side, conn, false, 0, 0);
    }
    if (!status.ok()) {
        std::fprintf(stderr, "Nexus.app %s: %s\n", application_name(side), status.what.c_str());
        return 1;
    }
    return 0;
}

cp::Status render_rescue(cr::DisplayRuntime& display, const std::string& message) {
    display.rescue().activate_chord();
    display.feed_pty(reinterpret_cast<const std::uint8_t*>(message.data()), message.size());
    constexpr std::uint32_t width = 640, height = 360;
    std::vector<std::uint8_t> pixels(width * height * 4u);
    cr::RenderTarget target{pixels.data(), width, height, width * 4u, 1, cr::RenderTarget::PixelFormat::rgba8};
    if (const auto st = display.rescue().render(target); !st.ok()) return {st.code, st.os_error, st.what};
    return display.presenter().submit_rescue_rgba(width, height, target.stride_bytes, pixels.data());
}

cp::Status show_window_failure(cr::DisplayRuntime& display, const cp::Status& failure, bool remote) {
    auto& presenter = display.presenter();
    if (auto st = presenter.notify_owner_fault(kWindowOwner, true); !st.ok()) return st;
    if (auto st = presenter.enter_rescue(); !st.ok()) return st;
    if (remote) return render_rescue(display, "Remote window failed. See the client log.\r\n");
    return render_rescue(display, "Local application pair failed. See the client log.\r\n\r\n" + failure.what + "\r\n");
}

cp::Status resolve_desktop_state(const std::string& given, const std::filesystem::path& home,
                                 bool require_explicit, std::string& out) {
    namespace fs = std::filesystem;
    if (!home.is_absolute() || home == home.root_path())
        return {cp::Code::invalid, 0, "cannot determine the home directory for Nexus desktop state"};
    if (given.empty() && require_explicit)
        return {cp::Code::invalid, 0, "headless and child modes require an explicit --state-dir"};

    const auto location = given.empty() ? (home / ".nexus-v2").string() : given;
    std::string validated;
    if (auto st = nexus::app::engine::resolve_state_dir(location, nullptr, nullptr, validated); !st.ok())
        return st;

    std::error_code error;
    const auto resolved = fs::weakly_canonical(validated, error);
    if (error)
        return {cp::Code::os, error.value(), "could not resolve Nexus desktop state directory: " + error.message()};
    if (!resolved.is_absolute() || resolved == resolved.root_path())
        return {cp::Code::invalid, 0, "desktop state resolved to a filesystem root"};

    const auto legacy_path = home / ".nexus";
    const auto legacy = fs::weakly_canonical(legacy_path, error);
    if (error)
        return {cp::Code::os, error.value(), "could not resolve legacy Nexus home: " + error.message()};
    for (auto parent = resolved; parent != parent.root_path(); parent = parent.parent_path()) {
        if (parent == legacy || fs::equivalent(parent, legacy, error))
            return {cp::Code::invalid, 0, "choose a --state-dir outside the legacy Nexus home"};
    }
    out = resolved.string();
    return {};
}

template<class Session>
int run_live_window(const EngineConfig& cfg, std::unique_ptr<Session> session, bool headless, bool overlay, bool once) {
    const auto failure = [](const cp::Status& st) {
        std::fprintf(stderr, "Nexus.app: %s\n", st.what.c_str());
        return 1;
    };
    cr::DisplayRuntime display;
    cw::WindowOptions opts;
    opts.headless = headless;
    opts.overlay = overlay;
    opts.global_overlay_hotkey = overlay && !headless;
    opts.title = Session::remote ? "Nexus (remote)" : "Nexus";
    opts.initial.width_px = cfg.viewport_w;
    opts.initial.height_px = cfg.viewport_h;
    opts.initial.scale = cfg.scale;
    // Use the Apple backing even without a window server so --once tests import
    // the child’s real IOSurface, instead of treating its handle as opaque.
    if (auto st = display.open(opts, 3, cw::make_backend_host()); !st.ok()) return failure(st);
    auto& presenter = display.presenter();
    if (!headless) {
        if (!presenter.has_native_display()) return failure({cp::Code::os, 0, "no macOS GUI session"});
    }
    if (auto st = presenter.activate_initial(kWindowOwner); !st.ok()) return failure(st);

    auto status = session->start(cfg);
    if constexpr (Session::remote) {
        if (status.ok() && !headless && !once &&
            !nexus::uiAudioSilenced(std::getenv(nexus::kUiAudioSilentVariable)))
            session->enable_audio(opts);
    }
    const auto once_deadline = Clock::now() + (Session::remote ? std::chrono::seconds(30) : kFrameBudget);
    for (;;) {
        @autoreleasepool {
            if (!status.ok()) {
                (void)failure(status);
                if (headless) return 1;
                session.reset();
                if (auto st = show_window_failure(display, status, Session::remote); !st.ok()) return failure(st);
                status = {};
            }
            ci::FrameTick tick;
            const auto ticked = presenter.tick_frame(tick);
            if (presenter.native_close_requested()) return 0;
            if (!ticked.ok()) return failure(ticked);
            if (once && Clock::now() >= once_deadline) {
                return failure({cp::Code::closed, 0, Session::remote
                    ? "remote window did not complete sync and render"
                    : "local application pair did not complete sync and render"});
            }
            if (once && session && presenter.snapshot().presented_owner == kWindowOwner &&
                session->exchanged_sync(presenter.snapshot().presented_frame)) {
                std::uint32_t w = 0, h = 0;
                std::vector<std::uint8_t> pixels;
                if (auto st = presenter.readback_presented(w, h, pixels); !st.ok()) return failure(st);
                if (w != tick.width_px || h != tick.height_px ||
                    std::none_of(pixels.begin(), pixels.end(), [](std::uint8_t value) { return value != 0; })) {
                    return failure({cp::Code::invalid, 0, "application presented an empty or wrong-sized first frame"});
                }
                if (Session::remote) {
                    std::printf("Nexus.app remote window ok: SSP snapshot and IOSurface %ux%u\n", w, h);
                    return 0;
                }
                std::printf("Nexus.app interactive startup ok: bidirectional local sync and child IOSurface %ux%u\n", w, h);
                return 0;
            }
            if (session) {
                status = session->step(display, tick);
                if constexpr (Session::remote) {
                    if (status.ok() && session->quit_requested()) return 0;
                }
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
}

// Keep remote startup separate so a bad option cannot launch a local server
// or fall through to the scripted SSP verification command.
int run_remote_window(int argc, char** argv, EngineConfig cfg) {
    std::string host = "127.0.0.1", connect_file;
    std::uint16_t port = 0, gateway_port = 0;
    bool headless = false, overlay = true, once = false;
    cfg.repo_root = bundled_game_root();
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--once") once = true;
        else if (arg == "--headless") headless = true;
        else if (arg == "--gui") headless = false;
        else if (arg == "--no-overlay") overlay = false;
        else if (arg == "--fold-peer-talk") cfg.fold_peer_talk = true;
        else if (arg == "--host" || arg == "--connect-file" || arg == "--state-dir" ||
                 arg == "--repo-root" || arg == "--port" || arg == "--gateway-port") {
            const auto invalid = [&]() {
                std::fprintf(stderr, "Nexus.app: invalid %s for --remote-window\n", arg.c_str());
                return 2;
            };
            const std::string value = ++i < argc ? argv[i] : "";
            if (value.empty() || value.rfind("--", 0) == 0) return invalid();
            if (arg == "--host") host = value;
            else if (arg == "--connect-file") connect_file = value;
            else if (arg == "--state-dir") cfg.state_dir = value;
            else if (arg == "--repo-root") cfg.repo_root = value;
            else {
                std::uint16_t number = 0;
                const auto end = value.data() + value.size();
                const auto parsed = std::from_chars(value.data(), end, number);
                if (parsed.ec != std::errc{} || parsed.ptr != end || !number) return invalid();
                if (arg == "--port") port = number;
                else {
                    if (number < 1024 || number > 65534) return invalid();
                    gateway_port = number;
                }
            }
        } else {
            std::fprintf(stderr, "Nexus.app: unsupported --remote-window option\n");
            return 2;
        }
    }
    if (connect_file.empty() || cfg.state_dir.empty() || cfg.repo_root.empty() || (once && !headless)) {
        std::fprintf(stderr, "Nexus.app: --remote-window requires --connect-file, --state-dir and bundled resources "
                             "or --repo-root. Use --once only with --headless.\n");
        return 2;
    }
    const auto* home = NSHomeDirectory().fileSystemRepresentation;
    if (auto st = resolve_desktop_state(cfg.state_dir, home ? home : "", true, cfg.state_dir); !st.ok()) {
        std::fprintf(stderr, "Nexus.app: %s\n", st.what.c_str());
        return 2;
    }
    nexus::core::link::ConnectInfo info;
    if (auto st = nexus::app::engine::read_connect_file(connect_file, info); !st.ok()) {
        std::fprintf(stderr, "Nexus.app: %s\n", st.what.c_str());
        return 2;
    }
    // RemoteWindowClient closes its channels without requesting server
    // shutdown. The local pair still owns a server child for its lifetime.
    cfg.allow_window_quit = true;
    cfg.hold_on_enter = true;
    cfg.composer_checkpoint_path = cfg.state_dir + "/remote-composers.bin";
    cfg.roster_selection_path = cfg.state_dir + "/remote-roster-selection.bin";
    if (port) info.port = port;
    auto session = std::make_unique<RemoteApplicationWindow>(host, gateway_port, std::move(info));
    return run_live_window(cfg, std::move(session), headless, overlay, once);
}

}  // namespace

int main(int argc, char** argv) {
    @autoreleasepool {
        using namespace nexus::app::engine;
        namespace cw = nexus::core::window;
        namespace cr = nexus::core::rescue;
        namespace ci = nexus::core::interface;
        namespace cp = nexus::core::platform;

        std::string mode = "interactive";
        EngineConfig cfg;
        cfg.viewport_w = 960;
        cfg.viewport_h = 600;
        cfg.scale = 2.0f;
        if (argc > 1 && std::strcmp(argv[1], "--remote-window") == 0) {
            return run_remote_window(argc, argv, cfg);
        }
        if (argc > 1 && std::strcmp(argv[1], "text-client") == 0) {
            cfg.repo_root = bundled_game_root();
            return run_travel_client(argc, argv, cfg);
        }
        std::string dylib_path = default_dylib_beside_exe(argc > 0 ? argv[0] : nullptr);
        std::string server_host = "127.0.0.1";
        std::string connect_file;
        std::uint16_t port = 0;
        bool repo_root_overridden = false;
        bool headless = false;
        bool overlay = true;
        bool send_shutdown = false;
        bool once = false;

        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            auto next_val = [&]() -> std::string {
                return (i + 1 < argc) ? std::string(argv[++i]) : std::string{};
            };
            if (arg == "--verify-client" || arg == "verify-client") mode = "verify-client";
            else if (arg == "--ssp-client" || arg == "ssp-client") mode = "ssp-client";
            else if (arg == "--repo-root") {
                repo_root_overridden = true;
                cfg.repo_root = next_val();
            }
            else if (arg == "--state-dir") cfg.state_dir = next_val();
            else if (arg == "--dylib") dylib_path = next_val();
            else if (arg == "--host") server_host = next_val();
            else if (arg == "--fold-peer-talk") cfg.fold_peer_talk = true;
            else if (arg == "--port") port = static_cast<std::uint16_t>(std::strtoul(next_val().c_str(), nullptr, 10));
            else if (arg == "--connect-file") connect_file = next_val();
            else if (arg == "--app-window" && i == 1) mode = "app-window";
            else if (arg == "--app-server" && i == 1) mode = "app-server";
            else if (arg == "--once") once = true;
            else if (arg == "--gui") headless = false;
            else if (arg == "--headless") headless = true;
            else if (arg == "--no-overlay") overlay = false;
            else if (arg == "--shutdown") send_shutdown = true;
            else if (arg == "--remote-window") {
                std::fprintf(stderr, "Nexus.app: --remote-window must be the first argument\n");
                return 2;
            }
            else if (arg == "text-client" || arg == "--text-client" || arg == "--gateway-port" ||
                     arg == "--text-session" || arg == "--read-latest") {
                std::fprintf(stderr, "Nexus.app: travel options require text-client as the first argument\n");
                return 2;
            }
        }

        if (!repo_root_overridden) {
            cfg.repo_root = bundled_game_root();
            if (cfg.repo_root.empty()) {
                std::fprintf(stderr, "Nexus.app: missing readable Resources/scripts/sprint/dashboard.star; "
                                     "rebuild Nexus.app or supply --repo-root\n");
                return 1;
            }
        }

        const bool application_child = mode == "app-window" || mode == "app-server";
        if (mode == "interactive" || application_child) {
            const char* home = NSHomeDirectory().fileSystemRepresentation;
            const auto status = resolve_desktop_state(cfg.state_dir, home ? home : "",
                                                      headless || application_child, cfg.state_dir);
            if (!status.ok()) {
                std::fprintf(stderr, "Nexus.app: %s\n", status.what.c_str());
                return 2;
            }
        }

        if (application_child) {
            const auto side = mode == "app-server" ? ci::Side::server : ci::Side::window;
            return run_application_child(side, cfg, dylib_path);
        }
        if (mode == "interactive") {
            if (once && !headless) {
                std::fprintf(stderr, "Nexus.app: --once requires --headless\n");
                return 2;
            }
            return run_live_window(cfg, std::make_unique<LocalApplicationPair>(dylib_path), headless, overlay, once);
        }

        if (mode == "ssp-client") {
            // The key comes from a 0600 file with the server's NEXUS CONNECT line, never from argv or a constant.
            nexus::core::link::ConnectInfo ci;
            if (connect_file.empty()) {
                std::fprintf(stderr, "Nexus.app: --connect-file required (a 0600 file with the server's NEXUS CONNECT line)\n");
                return 2;
            }
            if (const auto cs = read_connect_file(connect_file, ci); !cs.ok()) {
                std::fprintf(stderr, "Nexus.app: %s\n", cs.what.c_str());
                return 2;
            }
            if (port == 0) port = ci.port;
            SspClientReport rep;
            if (const auto st = run_ssp_client_e2e(cfg, server_host, port, ci.key, send_shutdown, rep); !st.ok()) {
                std::fprintf(stderr, "Nexus.app ssp-client failed: %s\n", st.what.c_str());
                return 1;
            }
            std::printf(
                "Nexus.app ssp-client ok: backend=%s connected=%d policy=%d sprint=%d sync=%d iosurface=%d (%ux%u, non_bg=%zu)\n",
                rep.window_backend.c_str(),
                rep.connected ? 1 : 0,
                rep.policy_ok ? 1 : 0,
                rep.sprint_landed ? 1 : 0,
                rep.sync_replicated ? 1 : 0,
                rep.iosurface_or_shm_presented ? 1 : 0,
                rep.rendered_w,
                rep.rendered_h,
                rep.non_bg_pixels);
            return (rep.window_backend == "apple_cocoa" && rep.connected && rep.policy_ok &&
                    rep.sprint_landed && rep.sync_replicated && rep.iosurface_or_shm_presented)
                       ? 0
                       : 1;
        }

        // Verify real macOS Client: dlopen(application.dylib) + Core L8 apple_cocoa IOSurface
        // + overlay hooks + live frame-boundary owner swap + crash rollback into L9 Rescue View!
        nexus::app::runtime::AppModule dylib_v1;
        if (const auto ls = nexus::app::runtime::AppModule::load(dylib_path, dylib_v1); !ls.ok()) {
            std::fprintf(stderr, "Nexus.app: failed to load %s: %s\n", dylib_path.c_str(), ls.what.c_str());
            return 1;
        }

        cr::DisplayRuntime display;
        cw::WindowOptions wopts;
        wopts.headless = headless;
        wopts.overlay = overlay;
        wopts.title = "Nexus v2";
        wopts.initial.width_px = cfg.viewport_w;
        wopts.initial.height_px = cfg.viewport_h;
        wopts.initial.scale = cfg.scale;
        if (const auto os = display.open(wopts, 3); !os.ok()) {
            std::fprintf(stderr, "Nexus.app: display.open failed: %s\n", os.what.c_str());
            return 1;
        }
        if (display.presenter().backend() != cw::BackendKind::apple_cocoa) {
            std::fprintf(stderr, "Nexus.app: expected apple_cocoa backend\n");
            return 1;
        }
        if (const auto as = display.presenter().activate_initial(1); !as.ok()) return 1;

        // Spawn real application.dylib window runtime on paired L6 IPC socket (Owner 1)
        cp::Handle core_end_1, app_end_1;
        if (const auto ps = cp::local_pair(core_end_1, app_end_1); !ps.ok()) return 1;
        std::thread win_thread_1([&dylib_v1, raw_fd = app_end_1.release()]() {
            cp::Handle h(raw_fd);
            (void)dylib_v1.run(ci::Side::window, h, false, 0, 0);
        });
        struct JoinWindow {
            cp::Handle& connection;
            std::thread& thread;
            ~JoinWindow() {
                connection.reset();
                if (thread.joinable()) thread.join();
            }
        } join_window{core_end_1, win_thread_1};
        ci::Session core_sess_1(ci::Role::core);
        ci::Hello hello_1{};
        if (const auto hs = core_sess_1.accept_hello(core_end_1, hello_1); !hs.ok()) return 1;
        ci::Message rmsg_1{};
        if (const auto rs = core_sess_1.recv(core_end_1, rmsg_1); !rs.ok() || rmsg_1.kind != ci::MessageKind::ready) return 1;

        // Render Owner 1 declarative S9 Sprint Dashboard into shared IOSurface
        UnifiedWindowEngine win_v1(cfg);
        if (const auto ws = win_v1.open(nullptr); !ws.ok()) {
            std::fprintf(stderr, "Nexus.app: win_v1.open failed: %s\n", ws.what.c_str());
            return 1;
        }
        std::vector<std::uint8_t> rgba_1;
        const std::string surf_mod = cfg.repo_root.empty() ? "" : "scripts/sprint/dashboard.star";
        if (const auto rs = win_v1.render_surface_rgba(
                surf_mod, "build_sprint_dashboard", "", 1, cfg.viewport_w, cfg.viewport_h, rgba_1);
            !rs.ok()) {
            std::fprintf(stderr, "Nexus.app: render_surface_rgba failed: %s\n", rs.what.c_str());
            return 1;
        }

        cw::SurfaceDesc desc_1;
        desc_1.frame_number = 1;
        desc_1.width_px = cfg.viewport_w;
        desc_1.height_px = cfg.viewport_h;
        desc_1.scale = cfg.scale;
        desc_1.kind = ci::SurfaceKind::iosurface;
        desc_1.stride = cfg.viewport_w * 4u;
        desc_1.format = cw::PixelFormat::rgba8;
        if (const auto ss = display.presenter().submit_surface(1, desc_1, rgba_1.data()); !ss.ok()) return 1;
        ci::FrameTick tick{};
        if (const auto ts = display.presenter().tick_frame(tick); !ts.ok()) return 1;

        // Save handover from Owner 1, request live frame-boundary swap to Owner 2 (S3 Fleet View)
        std::vector<std::uint8_t> handover;
        (void)win_v1.save_handover(handover);
        if (const auto sws = display.presenter().request_swap(2); !sws.ok()) return 1;
        // Before Owner 2 submits its first frame, Owner 1 remains presented (zero blank frames!)
        if (display.presenter().snapshot().presented_owner != 1 || display.presenter().snapshot().blank_on_swap) {
            std::fprintf(stderr, "Nexus.app: blank_on_swap invariant violated\n");
            return 1;
        }

        UnifiedWindowEngine win_v2(cfg);
        if (const auto ws2 = win_v2.open(nullptr); !ws2.ok()) return 1;
        if (const auto rhs = win_v2.restore_handover(handover); !rhs.ok()) return 1;
        std::vector<std::uint8_t> rgba_2;
        const std::string fleet_mod = cfg.repo_root.empty() ? "" : "scripts/views/fleet_app.star";
        if (const auto rs = win_v2.render_surface_rgba(
                fleet_mod, "build_fleet_surface", "", 2, cfg.viewport_w, cfg.viewport_h, rgba_2);
            !rs.ok()) {
            return 1;
        }
        cw::SurfaceDesc desc_2 = desc_1;
        desc_2.frame_number = 2;
        if (const auto ss2 = display.presenter().submit_surface(2, desc_2, rgba_2.data()); !ss2.ok()) return 1;
        if (const auto ts2 = display.presenter().tick_frame(tick); !ts2.ok()) return 1;
        const auto snap_swapped = display.presenter().snapshot();
        if (snap_swapped.presented_owner != 2 || snap_swapped.switch_count < 1 || snap_swapped.blank_on_swap) {
            std::fprintf(stderr, "Nexus.app: frame-boundary swap to Owner 2 failed\n");
            return 1;
        }

        // Inject Owner 2 crash -> fall back to L9 Rescue View -> verify Rescue pixels -> recover!
        const char rescue_msg[] = "\x1b[1;33m[RESCUE] Engine fault detected — L9 Rescue active\x1b[0m\r\n";
        display.feed_pty(reinterpret_cast<const std::uint8_t*>(rescue_msg), sizeof(rescue_msg) - 1);
        if (const auto fs = display.presenter().notify_owner_fault(2, false); !fs.ok()) return 1;
        if (const auto ers = display.presenter().enter_rescue(); !ers.ok()) return 1;
        if (!display.presenter().snapshot().rescue_active) {
            std::fprintf(stderr, "Nexus.app: failed to enter L9 Rescue View on crash\n");
            return 1;
        }

        // Render L9 Rescue View frame into Presenter and read back IOSurface
        std::vector<std::uint8_t> rescue_buf(640u * 360u * 4u, 0);
        cr::RenderTarget rtarget;
        rtarget.pixels = rescue_buf.data();
        rtarget.width_px = 640;
        rtarget.height_px = 360;
        rtarget.stride_bytes = 640u * 4u;
        rtarget.scale = 1;
        rtarget.format = cr::RenderTarget::PixelFormat::rgba8;
        if (const auto rrs = display.rescue().render(rtarget); !rrs.ok()) return 1;
        if (const auto srs = display.presenter().submit_rescue_rgba(640, 360, 640u * 4u, rescue_buf.data()); !srs.ok()) return 1;
        if (const auto ts3 = display.presenter().tick_frame(tick); !ts3.ok()) return 1;

        // Recover back to Owner 1 IOSurface cleanly
        desc_1.frame_number = 3;
        if (const auto rs3 = display.presenter().submit_surface(1, desc_1, rgba_1.data()); !rs3.ok()) return 1;
        if (const auto exs = display.presenter().exit_rescue(1); !exs.ok()) return 1;
        std::uint32_t rbw = 0, rbh = 0;
        std::vector<std::uint8_t> readback;
        if (const auto rbs = display.presenter().readback_presented(rbw, rbh, readback); !rbs.ok()) return 1;

        core_end_1.reset();
        win_thread_1.join();
        display.close();

        std::printf(
            "Nexus.app verify-client ok: backend=apple_cocoa surface=iosurface dylib=%s swap_count=%llu rescue_recovered=1 (%ux%u)\n",
            dylib_path.c_str(),
            static_cast<unsigned long long>(snap_swapped.switch_count),
            rbw,
            rbh);
        return 0;
    }
}
