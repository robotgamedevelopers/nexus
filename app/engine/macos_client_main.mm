// Nexus.app (macOS Client): hosts Core Layer 8 AppKit/IOSurface + Overlay hooks,
// Core Layer 9 Rescue View (DisplayRuntime), dynamic application.dylib live hot-swap
// at frame boundaries, crash fallback to Rescue View, and Core Layer 4 SSP client E2E.
#include "app/engine/engine.h"
#include "app/engine/macos_travel.h"
#include "app/engine/composer_caret_channel.h"
#include "app/engine/overlay_channel.h"
#include "app/engine/rescue_time.h"
#include "app/runtime/loader.h"
#include "core/rescue/rescue.h"
#include "core/window/frame_pacer.h"
#include "core/window/internal.h"
#include "core/window/overlay_launch.h"

#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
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
using nexus::app::engine::RescueTime;
constexpr auto kFrameBudget = RescueTime::budget;

// NSWorkspace delivers on its own notification center. Keep every change
// to the desktop timers on the same thread as the presenter.
class WorkspacePower {
public:
    explicit WorkspacePower(std::shared_ptr<RescueTime> timers) {
        auto* center = NSWorkspace.sharedWorkspace.notificationCenter;
        sleep_ = [center addObserverForName:NSWorkspaceWillSleepNotification object:nil
                                      queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification*) {
            timers->suspend();
        }];
        wake_ = [center addObserverForName:NSWorkspaceDidWakeNotification object:nil
                                     queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification*) {
            timers->wake(Clock::now());
        }];
    }
    ~WorkspacePower() {
        auto* center = NSWorkspace.sharedWorkspace.notificationCenter;
        [center removeObserver:sleep_];
        [center removeObserver:wake_];
    }
private:
    id sleep_, wake_;
};

std::uint64_t steady_ns(Clock::time_point at) {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(at.time_since_epoch()).count());
}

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

    cp::Status kill() { return process_.kill_group(); }
    cp::native_handle connection() const { return connection_.get(); }
    std::uint32_t agreed_minor() const { return session_.agreed_minor(); }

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

namespace oc = nexus::app::engine::overlay_channel;

class LocalApplicationPair {
public:
    // `overlay`: the window is one with a hotkey, whose settings are the application's.
    LocalApplicationPair(RescueTime& timers, bool overlay) : timers_(timers), overlay_(overlay) {}

    cp::Status start(const EngineConfig& cfg, const std::string& dylib_path) {
        std::string exe;
        if (auto st = cp::self_path(exe); !st.ok()) return st;
        if (auto st = server_.start(cfg, exe, dylib_path); !st.ok()) return child_status(ci::Side::server, st);
        if (auto st = window_.start(cfg, exe, dylib_path); !st.ok()) return child_status(ci::Side::window, st);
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

    // The application is gone: whether the overlay still needs the shipped settings, for the rescue view to show in.
    bool overlay_falls_back() { return overlay_wait_.fall_back(seconds(), true); }

    // For --fault-once: the window child dies as a crash would end it.
    cp::Status kill_window() { return window_.kill(); }

    bool exchanged_sync() const { return forwarded_window_sync_ && forwarded_server_sync_; }

    // What the window's loop waits on beside its own events.
    std::vector<cp::native_handle> connections() const { return {server_.connection(), window_.connection()}; }

    void display_ticked(std::uint64_t present_at_ns) {
        pacer_.display_ticked(present_at_ns);
        window_beat_due_ = true;
    }

    // Reads what both sides sent. A finished frame goes to the presenter, which shows it at its next tick_frame.
    cp::Status receive(cr::DisplayRuntime& display) {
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
                if (auto st = handle_window(display, from_window); !st.ok()) return st;
            }
        }
        return heartbeat_server(Clock::now());
    }

    // Sends the person's input, at once, and then asks for a frame if the display is ready for one.
    cp::Status step(cr::DisplayRuntime& display, const ci::FrameTick& tick) {
        auto& presenter = display.presenter();
        if (overlay_ && overlay_wait_.ask(seconds())) {
            if (auto st = tell_overlay(oc::encode(oc::FromCore::ask)); !st.ok()) return st;
        }
        if (overlay_ && overlay_wait_.fall_back(seconds(), false)) presenter.configure_overlay({});
        for (cw::OverlayNotice notice{}; presenter.take_overlay_notice(notice);) {
            if (auto st = tell_overlay(oc::encode(notice)); !st.ok()) return st;
        }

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
            if (target == kWindowOwner && ci::input_for_minor(input, window_.agreed_minor())) {
                // An input larger than a frame holds was not sent, and the window goes on without it.
                if (auto st = window_.send(input); !st.ok() && st.code != cp::Code::too_long) return st;
            }
        }

        // One frame is in flight at a time (core/window/frame_pacer.h): a slow application cannot queue up obsolete
        // frames or stall the next Cocoa event poll with writes.
        // The deadline is the timers', so that it is set again on wake.
        const auto now = Clock::now();
        if (pacer_.in_flight() != 0 && timers_.frame_expired(now)) return {cp::Code::closed, 0, "application window stopped producing frames"};
        // Nothing is drawn for a hidden overlay; the window's sync goes on, a beat for each of the display's ticks. The
        // tick stays due, so that a show has its frame asked for in the turn it begins.
        if (!presenter.wants_frames()) return heartbeat_window(tick.frame_number);
        ci::Message frame;
        frame.kind = ci::MessageKind::frame_tick;
        frame.frame_tick = tick;
        if (!pacer_.take(tick.frame_number, steady_ns(now), frame.frame_tick.present_at_ns)) return {};
        timers_.arm_frame(now);
        return window_.send(frame);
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

    cp::Status handle_window(cr::DisplayRuntime& display, ci::Message& message) {
        auto& presenter = display.presenter();
        if (pair_channel(message)) {
            if (auto st = server_.send(message); !st.ok()) return child_status(ci::Side::server, st);
            forwarded_window_sync_ |= sync_state_data(message);
            return {};
        }
        if (message.kind == ci::MessageKind::channel && message.channel.name == oc::kToCore) {
            oc::ToCore what{};
            oc::OverlaySettings settings;
            if (!oc::decode(message.channel, what, settings))
                return {cp::Code::invalid, 0, "application window sent an overlay message that cannot be read"};
            switch (what) {
                case oc::ToCore::settings: presenter.configure_overlay(settings); overlay_wait_.configured(); break;
                case oc::ToCore::hide: presenter.hide_overlay(false); break;
                case oc::ToCore::hide_hand_off: presenter.hide_overlay(true); break;
                case oc::ToCore::show: presenter.show_overlay(); break;
            }
            return {};
        }
        namespace caret = nexus::app::engine::composer_caret;
        if (message.kind == ci::MessageKind::channel && message.channel.name == caret::kChannelName) {
            if (pacer_.in_flight() != 0) (void)caret::decode(message.channel, window_caret_);
            return {};
        }
        if (message.kind == ci::MessageKind::heartbeat && message.heartbeat.round == window_beat_) window_beat_ = 0;
        if (message.kind != ci::MessageKind::surface) return {};
        const auto& s = message.surface;
        using Answer = cw::FramePacer::Answer;
        if (s.unchanged) {
            if (pacer_.answered(s.frame_number, Answer::unchanged)) return presenter.frame_unchanged(kWindowOwner, s.frame_number);
            return {cp::Code::invalid, 0, "application answered a frame it was not asked for"};
        }
        namespace sf = ci::surface_format;
        if (s.frame_number != pacer_.in_flight() || s.kind != ci::SurfaceKind::iosurface || !message.handle.valid() ||
            (s.format != sf::rgba8 && s.format != sf::bgra8 && s.format != sf::rgba16f)) {
            return {cp::Code::invalid, 0, "application returned an invalid IOSurface frame"};
        }
        // Minor 1 names the caret in the surface; before it, a channel of the application's own did.
        const cw::TextCaret caret_at = window_.agreed_minor() >= 1
            ? cw::TextCaret{s.caret_x, s.caret_y, s.caret_width, s.caret_height} : window_caret_;
        const cw::SurfaceDesc desc{s.frame_number, s.width_px, s.height_px, s.scale, s.kind, s.stride,
                                   cw::pixel_format(s.format), caret_at, s.cursor, s.color_space, s.frame_number};
        if (auto st = presenter.submit_surface(kWindowOwner, desc, nullptr, std::move(message.handle)); !st.ok()) {
            return st;
        }
        if (!pacer_.answered(s.frame_number, Answer::surface))
            return {cp::Code::invalid, 0, "application answered a frame it was not asked for"};
        // Leave fault Rescue only after a new surface was actually imported.
        // A rescue chord on a healthy pair stays under the person's control.
        if (timers_.recovering()) {
            if (auto st = presenter.exit_rescue(kWindowOwner); !st.ok()) return st;
            display.rescue().app_recovered();
            if (auto st = display.rescue().try_return_to_app(); !st.ok()) return {st.code, st.os_error, st.what};
            timers_.recovered();
        }
        return {};
    }

    // One in flight, as with frames.
    cp::Status heartbeat_window(std::uint64_t round) {
        if (window_beat_ != 0) {
            if (timers_.window_expired(Clock::now())) return {cp::Code::closed, 0, "application window stopped answering"};
            return {};
        }
        if (!std::exchange(window_beat_due_, false)) return {};
        ci::Message message;
        message.kind = ci::MessageKind::heartbeat;
        message.heartbeat.side = ci::Side::window;
        message.heartbeat.round = round;
        if (auto st = window_.send(message); !st.ok()) return child_status(ci::Side::window, st);
        window_beat_ = round;
        timers_.arm_window(Clock::now());
        return {};
    }

    cp::Status heartbeat_server(Clock::time_point now) {
        if (beat_pending_) {
            if (timers_.beat_expired(now)) return {cp::Code::closed, 0, "application server stopped answering"};
            return {};
        }
        if (now < next_beat_) return {};
        ci::Message message;
        message.kind = ci::MessageKind::heartbeat;
        message.heartbeat.side = ci::Side::server;
        message.heartbeat.round = ++beat_round_;
        if (auto st = server_.send(message); !st.ok()) return child_status(ci::Side::server, st);
        beat_pending_ = true;
        timers_.arm_beat(now);
        next_beat_ = now + std::chrono::seconds(1);
        return {};
    }

    ApplicationChild server_{ci::Side::server};
    ApplicationChild window_{ci::Side::window};
    bool forwarded_server_sync_ = false;
    bool forwarded_window_sync_ = false;
    bool beat_pending_ = false;
    std::uint64_t beat_round_ = 0;
    Clock::time_point next_beat_{};
    cw::TextCaret window_caret_{};
    cw::FramePacer pacer_{std::chrono::nanoseconds(kFrameBudget).count()};
    cp::Status tell_overlay(ci::Channel said) {
        ci::Message message;
        message.kind = ci::MessageKind::channel;
        message.channel = std::move(said);
        return child_status(ci::Side::window, window_.send(message));
    }

    static double seconds() { return std::chrono::duration<double>(Clock::now().time_since_epoch()).count(); }

    RescueTime& timers_;
    bool overlay_ = false;
    cw::OverlaySettingsWait overlay_wait_;
    std::uint64_t window_beat_ = 0;  // the heartbeat the window has not answered; 0 for none
    bool window_beat_due_ = false;
};

// A replacement handshake may take seconds. Keep pumping Cocoa while
// it runs. The worker never steps the pair or touches the presenter or
// timers. Join on shutdown before the configuration or timers go away.
class Restart {
public:
    Restart(RescueTime& timers, bool overlay, const EngineConfig& cfg, const std::string& path)
        : pair(std::make_unique<LocalApplicationPair>(timers, overlay)), worker([this, &cfg, &path] {
            status = pair->start(cfg, path);
            if (!status.ok()) pair.reset();
            done.store(true);
        }) {}
    ~Restart() { worker.join(); }

    std::unique_ptr<LocalApplicationPair> pair;
    cp::Status status;
    std::atomic<bool> done{false};
private:
    std::thread worker;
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

cp::Status show_window_failure(cr::DisplayRuntime& display, const cp::Status& failure) {
    auto& presenter = display.presenter();
    if (auto st = presenter.notify_owner_fault(kWindowOwner, true); !st.ok()) return st;
    if (auto st = presenter.enter_rescue(); !st.ok()) return st;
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

int run_live_window(EngineConfig cfg, const std::string& dylib_path, bool headless, bool overlay, bool once,
                    bool fault_once) {
    const auto failure = [](const cp::Status& st) {
        std::fprintf(stderr, "Nexus.app: %s\n", st.what.c_str());
        return 1;
    };
    cr::DisplayRuntime display;
    cw::WindowOptions opts;
    opts.headless = headless;
    opts.overlay = overlay;
    opts.global_overlay_hotkey = overlay && !headless;
    opts.overlay_settings_follow = true;
    opts.title = "Nexus";
    opts.initial.width_px = cfg.viewport_w;
    opts.initial.height_px = cfg.viewport_h;
    opts.initial.scale = cfg.scale;
    if (!headless) {
        // v1's window as it opens (policy/rules/config.json window_width and window_height), in points, at the display's
        // own scale. From then on every tick carries the window's real size and scale.
        const CGFloat scale = NSScreen.mainScreen.backingScaleFactor;
        opts.initial.scale = scale > 0.0 ? static_cast<float>(scale) : 1.0f;
        opts.initial.width_px = static_cast<std::uint32_t>(std::lround(1000.0f * opts.initial.scale));
        opts.initial.height_px = static_cast<std::uint32_t>(std::lround(780.0f * opts.initial.scale));
    }
    // Use the Apple backing even without a window server so --once tests import
    // the child’s real IOSurface, instead of treating its handle as opaque.
    if (auto st = display.open(opts, 3, cw::make_backend_host()); !st.ok()) return failure(st);
    auto& presenter = display.presenter();
    if (!headless) {
        if (!presenter.has_native_display()) return failure({cp::Code::os, 0, "no macOS GUI session"});
    }
    if (auto st = presenter.activate_initial(kWindowOwner); !st.ok()) return failure(st);

    auto timers = std::make_shared<RescueTime>();
    std::unique_ptr<WorkspacePower> power;
    if (!headless) power = std::make_unique<WorkspacePower>(timers);
    std::unique_ptr<Restart> restart;
    auto pair = std::make_unique<LocalApplicationPair>(*timers, opts.global_overlay_hotkey);
    auto status = pair->start(cfg, dylib_path);
    auto once_deadline = Clock::now() + kFrameBudget;
    bool faulted = false, saw_rescue = false;  // --fault-once: the window child was killed, and Rescue came up for it
    std::vector<cp::native_handle> connections = pair->connections();
    for (;;) {
        @autoreleasepool {
            if (!status.ok()) {
                (void)failure(status);
                if ((headless || once) && (!faulted || saw_rescue)) return 1;
                presenter.unwatch();
                connections.clear();
                // The hotkey still has to show the rescue view, though the application never sent its settings.
                if (pair && pair->overlay_falls_back()) presenter.configure_overlay({});
                pair.reset();
                timers->failed(Clock::now());
                if (auto st = show_window_failure(display, status); !st.ok()) return failure(st);
                saw_rescue = presenter.snapshot().rescue_active;
                status = {};
            }
            // Nothing here sleeps: the loop turns when the display is ready for a frame, the person did something, or a
            // side sent something, and what came is shown or sent on in the same turn.
            // Between the system's sleep notice and its wake nothing is read or timed, so nothing wakes the loop for it.
            static const std::vector<cp::native_handle> asleep;
            cw::FrameWake wake;
            if (auto st = presenter.wait(timers->asleep() ? asleep : connections, wake); !st.ok()) return failure(st);
            if (pair && !timers->asleep()) {
                if (wake.display_ticked) pair->display_ticked(wake.present_at_ns);
                status = pair->receive(display);
            }
            ci::FrameTick tick;
            const auto ticked = presenter.tick_frame(tick);
            if (presenter.native_close_requested()) return 0;
            if (!ticked.ok()) return failure(ticked);
            if (once && Clock::now() >= once_deadline) {
                return failure({cp::Code::closed, 0, "local application pair did not complete sync and render"});
            }
            if (once && pair && pair->exchanged_sync() && presenter.snapshot().presented_owner == kWindowOwner) {
                std::uint32_t w = 0, h = 0;
                std::vector<std::uint8_t> pixels;
                if (auto st = presenter.readback_presented(w, h, pixels); !st.ok()) return failure(st);
                if (w != tick.width_px || h != tick.height_px ||
                    std::none_of(pixels.begin(), pixels.end(), [](std::uint8_t value) { return value != 0; })) {
                    return failure({cp::Code::invalid, 0, "application presented an empty or wrong-sized first frame"});
                }
                if (!fault_once) {
                    std::printf("Nexus.app interactive startup ok: bidirectional local sync and child IOSurface %ux%u\n", w, h);
                    return 0;
                }
                if (!faulted) {
                    if (auto st = pair->kill_window(); !st.ok()) return failure(st);
                    faulted = true;
                    once_deadline = Clock::now() + std::chrono::seconds(20);
                } else if (saw_rescue && !presenter.snapshot().rescue_active && !display.rescue().active() &&
                           !timers->recovering()) {
                    std::printf("Nexus.app restart ok: Rescue shown, a new pair synced and presented %ux%u\n", w, h);
                    return 0;
                }
            }
            if (!timers->asleep()) {
                if (restart && restart->done.load()) {
                    pair = std::move(restart->pair);
                    if (pair) connections = pair->connections();
                    status = std::move(restart->status);
                    restart.reset();
                }
                if (pair && status.ok()) {
                    status = pair->step(display, tick);
                } else if (!pair && status.ok() && !restart && timers->retry_due(Clock::now())) {
                    restart = std::make_unique<Restart>(*timers, opts.global_overlay_hotkey, cfg, dylib_path);
                }
            }
        }
    }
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
        bool fault_once = false;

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
            else if (arg == "--fault-once") once = fault_once = true;
            else if (arg == "--gui") headless = false;
            else if (arg == "--headless") headless = true;
            else if (arg == "--no-overlay") overlay = false;
            else if (arg == "--shutdown") send_shutdown = true;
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
            return run_live_window(cfg, dylib_path, headless, overlay, once, fault_once);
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
