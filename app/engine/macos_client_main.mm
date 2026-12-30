// Nexus.app (macOS Client): hosts Core Layer 8 AppKit/IOSurface + Overlay hooks,
// Core Layer 9 Rescue View (DisplayRuntime), dynamic application.dylib live hot-swap
// at frame boundaries, crash fallback to Rescue View, and Core Layer 4 SSP client E2E.
#include "app/engine/application_pair.h"
#include "app/engine/engine.h"
#include "app/engine/login_item.h"
#include "app/engine/macos_travel.h"
#include "app/engine/server_path.h"
#include "app/engine/shell_setup.h"
#include "app/engine/system_notices.h"
#include "app/engine/walled_runner.h"
#include "app/runtime/loader.h"
#include "app/window_audio/ui_audio_output.h"
#include "core/rescue/rescue.h"
#include "core/window/internal.h"

#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#import <Security/Security.h>

#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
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
namespace ae = nexus::app::engine;
namespace cw = nexus::core::window;
namespace cr = nexus::core::rescue;
namespace ci = nexus::core::interface;
namespace cp = nexus::core::platform;

constexpr auto kOnceBudget = std::chrono::seconds(20);
// The app's own menu, which shows only where nexus is no overlay.
constexpr char kQuitLabel[] = "Quit Nexus";

const char* application_name(ci::Side side) {
    return side == ci::Side::server ? "application server" : "application window";
}

// Which build runs: the hash of the app's signature, which seals the program, its modules, the scripts and the source. The
// installer knows a build by the same one, and `codesign -dv Nexus.app` prints it as CDHash. Empty: not signed.
std::string signed_build() {
    std::string out;
    SecCodeRef self = nullptr;
    CFDictionaryRef facts = nullptr;
    if (SecCodeCopySelf(kSecCSDefaultFlags, &self) == errSecSuccess &&
        SecCodeCopySigningInformation(self, kSecCSDefaultFlags, &facts) == errSecSuccess) {
        const auto hash = static_cast<CFDataRef>(CFDictionaryGetValue(facts, kSecCodeInfoUnique));
        for (CFIndex i = 0; hash != nullptr && i < CFDataGetLength(hash); ++i) {
            char two[3];
            std::snprintf(two, sizeof two, "%02x", CFDataGetBytePtr(hash)[i]);
            out += two;
        }
    }
    if (facts != nullptr) CFRelease(facts);
    if (self != nullptr) CFRelease(self);
    return out;
}

int run_application_child(ci::Side side, const EngineConfig& cfg, const std::string& dylib_path, bool expect_handover) {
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

    if (side == ci::Side::server) {
        // As core names them for a build of its own (core/supervisor/cli_main.cpp): nexus_version, nexus_source and the
        // rough edges a build has mended go by these.
        const std::string build = signed_build(), dir = bundled_game_root();
        if (::setenv("NEXUS_APP_BUILD_ID", build.c_str(), 1) != 0 || ::setenv("NEXUS_APP_DIR", dir.c_str(), 1) != 0) return 1;
        std::fprintf(stderr, "nexus-server: build %s\n", build.empty() ? "unknown: the app is not signed" : build.c_str());
    }

    if (cfg.fold_peer_talk && ::setenv("NEXUS_FOLD_PEER_TALK", "1", 1) != 0) return 1;
    nexus::app::runtime::AppModule module;
    auto status = nexus::app::runtime::AppModule::load(dylib_path, module);
    if (status.ok()) {
        cp::Handle conn(cp::standard_handle(0));
        status = module.run(side, conn, expect_handover, 0, 0);
    }
    if (!status.ok()) {
        std::fprintf(stderr, "Nexus.app %s: %s\n", application_name(side), status.what.c_str());
        return 1;
    }
    return 0;
}

// To whoever started it: the log or the terminal, and, opened by a person (launchd is then the parent, and there is no
// terminal), a notice on the screen, which needs no permission and waits for nobody.
void tell(const std::string& what) {
    std::fprintf(stderr, "Nexus.app: %s\n", what.c_str());
    if (::getppid() != 1 || ::isatty(STDERR_FILENO)) return;
    @autoreleasepool {
        NSString* text = [NSString stringWithUTF8String:what.c_str()];
        (void)CFUserNotificationDisplayNotice(0, kCFUserNotificationStopAlertLevel, nullptr, nullptr, nullptr,
                                              CFSTR("nexus was not opened"), (__bridge CFStringRef)(text ? text : @""), nullptr);
    }
}

// Opened by Finder or launchd, no shell came before nexus: the person's login shell is asked for its PATH, once, before the
// window and the server are started, which have it from this process. v1's server had it from the shell that set it up. A
// shell that hangs is left after three seconds, and what it prints is not heard: nexus then goes on with server_path's.
void take_shell_path() {
    constexpr int kAskMs = 3000;
    const auto of = [](const char* name, const char* known) {
        const char* value = std::getenv(name);
        return std::string(value != nullptr && *value != '\0' ? value : known != nullptr ? known : "");
    };
    const passwd* me = ::getpwuid(::getuid());
    const auto home = of("HOME", me ? me->pw_dir : nullptr);
    const std::atomic<bool> never{false};
    const auto said = ae::login_shell_path(of("SHELL", me ? me->pw_shell : nullptr), home, of("USER", me ? me->pw_name : nullptr),
                                           never, kAskMs, /*login=*/true);
    if (said.empty()) std::fprintf(stderr, "Nexus.app: the login shell gave no PATH, or took over %d seconds: until nexus is started again "
                                           "programs are looked for in %s\n", kAskMs / 1000, std::getenv("PATH"));
    else (void)::setenv("PATH", ae::server_path(said, home).c_str(), 1);
}

// The default state directory is the installed nexus's alone. A copy to try, or a build, opened by a double-click would
// otherwise be on the person's real state and copy real logins into it.
bool is_installed(const std::filesystem::path& home) {
    NSString* bundle = [NSBundle mainBundle].bundlePath;
    if (bundle == nil) return false;
    for (const auto& folder : {home / "Applications", std::filesystem::path("/Applications")}) {
        std::error_code error;  // the same file: a disk that knows nexus.app as Nexus.app is right
        if (std::filesystem::equivalent(folder / "Nexus.app", bundle.fileSystemRepresentation, error) && !error) return true;
    }
    return false;
}

cp::Status resolve_desktop_state(const std::string& given, const std::filesystem::path& home,
                                 bool require_explicit, std::string& out) {
    namespace fs = std::filesystem;
    if (!home.is_absolute() || home == home.root_path())
        return {cp::Code::invalid, 0, "cannot determine the home directory for Nexus desktop state"};
    if (given.empty() && require_explicit)
        return {cp::Code::invalid, 0, "headless and child modes require an explicit --state-dir"};
    if (given.empty() && !is_installed(home))
        return {cp::Code::invalid, 0, "this copy of nexus is not the installed one (Nexus.app in Applications), so it "
                                      "opens nothing by itself: name its state with --state-dir"};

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

// One nexus on a state directory, as v1's window had one on its home (v1.0.80 src/client_home.cpp claimClientHome): two
// would be two servers for one store. Held to the end; the system lets it go however this process ends.
struct StateClaim {
    cp::Listener opened;  // <state>/client.sock: a second open connects, and is told kShown once the window is shown
    cp::Lock lock;        // the listener's own lock, where the path is too long for a socket
};
constexpr char kShown = 's';
constexpr char kNoWindow = 'n';  // it was started headless: there is none to show
// One that quits says nothing and is waited for, longer than its children are given to end; then nexus opens here.
constexpr auto kClaimBudget = std::chrono::seconds(25);
constexpr int kAnswerMs = 500;

// launchd, and `kill`, ask with this one: nexus quits as from its menu, also when it is only starting.
volatile std::sig_atomic_t asked_to_end = 0;

// ok: this process has it, or, where it only looks (`take` false), nobody has. busy: another has, and `answer` is what it said,
// 0 for nothing.
cp::Status claim_state(const std::string& state_dir, bool take, StateClaim& claim, char& answer) {
    answer = 0;
    std::error_code error;
    std::filesystem::create_directories(std::filesystem::path(state_dir).parent_path(), error);
    if (::mkdir(state_dir.c_str(), 0700) != 0 && errno != EEXIST)
        return {cp::Code::os, errno, "could not make " + state_dir + ": " + std::strerror(errno)};
    const std::string name = state_dir + "/client.sock";
    const auto until = std::chrono::steady_clock::now() + kClaimBudget;
    for (;;) {
        cp::Handle first;
        cp::Status status;
        if (take) {
            status = cp::Listener::listen(name, claim.opened);
            if (status.code == cp::Code::too_long) status = cp::Lock::try_acquire(name + ".lock", claim.lock);
        } else if (cp::connect_local(name, first).ok()) {
            status = {cp::Code::busy, 0, "it has " + name};
        }
        if (status.code != cp::Code::busy || asked_to_end) return status;
        std::size_t got = 0;
        if ((first.valid() || cp::connect_local(name, first).ok()) &&
            cp::read_some_timeout(first, &answer, 1, kAnswerMs, got).ok() && got == 1) return status;
        if (std::chrono::steady_clock::now() >= until) return status;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

// The login item runs this very program, and again after a crash. v1's, or one for another copy, is not that.
bool login_item_is_this(const std::filesystem::path& home) {
    const auto file = home / "Library/LaunchAgents" / (std::string(ae::kLoginItem) + ".plist");
    NSString* path = [NSString stringWithUTF8String:file.c_str()];
    NSDictionary* item = path == nil ? nil : [NSDictionary dictionaryWithContentsOfFile:path];
    NSDictionary* again = item[@"KeepAlive"];
    NSArray* words = item[@"ProgramArguments"];
    NSString* self = [NSBundle mainBundle].executablePath;
    if (self == nil || ![again isKindOfClass:NSDictionary.class] || ![again[@"SuccessfulExit"] isEqual:@NO] ||
        ![words isKindOfClass:NSArray.class] || words.count != 1 || ![words[0] isKindOfClass:NSString.class]) return false;
    std::error_code error;
    return std::filesystem::equivalent([words[0] fileSystemRepresentation], self.fileSystemRepresentation, error) && !error;
}

// False: launchd does not have it (it is turned off, or was not loaded since the login), or did not answer.
bool launchd_opens_it() {
    constexpr int kAskMs = 10000;
    ae::WalledPreparedSpawn run;
    run.unwalled = true;
    run.argv = {"/bin/launchctl", "kickstart", "gui/" + std::to_string(::getuid()) + "/" + ae::kLoginItem};
    run.base_environment = {"PATH=/usr/bin:/bin:/usr/sbin:/sbin"};
    run.working_directory = "/";
    const auto start = std::chrono::steady_clock::now();
    ae::WalledBackendCallbacks with;
    with.now_ms = [start] {
        return 1ULL + static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - start).count());
    };
    const std::atomic<bool> never{false};
    ae::WalledBackendOutcome out;
    const auto status = ae::make_os_walled_process_backend()->execute(run, {}, kAskMs, never, with, out);
    return status.ok() && out.launched && !out.timed_out && !out.signaled && out.exit_code == 0;
}

int run_live_window(EngineConfig cfg, const std::string& dylib_path, bool headless, bool overlay, bool once,
                    bool fault_once, cp::Listener& opened) {
    const auto failure = [](const cp::Status& st) {
        std::fprintf(stderr, "Nexus.app: %s\n", st.what.c_str());
        return 1;
    };
    // None on the machine a test or a silent run is on, as v1's (src/main.cpp). Before the display opens, which ends the
    // app's launch: a click that started nexus is told then.
    const bool notifies = !headless && !once &&
                          !nexus::app::window_audio::uiAudioSilenced(std::getenv(nexus::app::window_audio::kUiAudioSilentVariable));
    if (notifies) ae::system_notices_start();
    cr::DisplayRuntime display;
    cw::WindowOptions opts;
    opts.headless = headless;
    opts.overlay = overlay;
    opts.global_overlay_hotkey = overlay && !headless;
    opts.overlay_settings_follow = true;
    opts.title = "Nexus";
    opts.quit_label = kQuitLabel;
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
    // the child's real IOSurface, instead of treating its handle as opaque.
    if (auto st = display.open(opts, 3, cw::make_backend_host()); !st.ok()) return failure(st);
    auto& presenter = display.presenter();
    if (!headless) {
        if (!presenter.has_native_display()) return failure({cp::Code::os, 0, "no macOS GUI session"});
    }

    std::string exe;
    if (auto st = cp::self_path(exe); !st.ok()) return failure(st);
    ae::ApplicationPair::Options options;
    options.overlay = opts.global_overlay_hotkey;
    options.command = [&](ci::Side side, bool handover) {
        std::vector<std::string> argv = {exe, side == ci::Side::server ? "--app-server" : "--app-window", "--dylib",
                                         dylib_path, "--state-dir", cfg.state_dir};
        if (cfg.fold_peer_talk && side == ci::Side::window) argv.push_back("--fold-peer-talk");
        if (!cfg.game_root().empty()) argv.insert(argv.end(), {"--repo-root", cfg.game_root()});
        if (handover) argv.push_back(ae::kHandoverArgument);
        return argv;
    };
    ae::ApplicationPair pair(std::move(options), display);
    pair.before_close = [&presenter] { presenter.unwatch(); };
    pair.native_window = [&presenter](bool there) { presenter.set_there(there); };
    if (notifies) pair.notice = [](const ae::notice_channel::Notice& notice) { ae::show_system_notice(notice); };
    presenter.on_terminate([&pair] { pair.quit_and_wait(); });
    pair.begin();
    // The window itself cannot go on: the children still end in order, with what they hold saved.
    const auto give_up = [&](const cp::Status& st) {
        pair.quit_and_wait();
        return failure(st);
    };

    std::int64_t server_before = 0;
    bool faulted = false, saw_rescue = false;   // --fault-once: the window was killed, and the rescue view came up for it
    const auto once_deadline = std::chrono::steady_clock::now() + kOnceBudget;
    for (;;) {
        @autoreleasepool {
            // Nothing here sleeps: the loop turns when the display is ready for a frame, the person did something, or a
            // side sent something, and what came is shown or sent on in the same turn.
            cw::FrameWake wake;
            if (auto st = presenter.wait(pair.connections(), wake); !st.ok()) return give_up(st);
            if (wake.display_ticked) pair.display_ticked(wake.present_at_ns);
            if (auto st = pair.receive(); !st.ok()) return give_up(st);
            if (asked_to_end || presenter.take_quit_asked()) pair.quit();
            if (pair.done()) return 0;
            ci::FrameTick tick;
            if (auto st = presenter.tick_frame(tick); !st.ok()) return give_up(st);
            // The window's close button ends the window, as /quit does: the server and every AI go on.
            if (presenter.native_close_requested()) pair.quit_window();
            if (presenter.take_reopened()) pair.open_window();
            for (const auto session : ae::take_notice_clicks()) pair.notice_clicked(session);
            for (;;) {
                cp::Handle second;
                bool came = false;
                // Not ok: not listening, where the path was too long for a socket.
                if (!opened.accept_ready(second, came).ok() || !came) break;
                if (pair.quitting()) continue;
                if (!headless) {
                    pair.open_window();
                    if (!pair.window_ready()) continue;  // not yet: it asks again
                    if (!overlay) [NSApp activateIgnoringOtherApps:YES];
                }
                (void)cp::write_all_timeout(second, headless ? &kNoWindow : &kShown, 1, kAnswerMs);
            }
            if (once) {
                saw_rescue |= presenter.snapshot().rescue_active;
                if (!faulted && !pair.last_failure().empty()) return give_up({cp::Code::closed, 0, pair.last_failure()});
                if (std::chrono::steady_clock::now() >= once_deadline)
                    return give_up({cp::Code::closed, 0, "local application pair did not complete sync and render"});
                if (pair.exchanged_sync() && presenter.snapshot().presented_owner == pair.window_owner()) {
                    std::uint32_t w = 0, h = 0;
                    std::vector<std::uint8_t> pixels;
                    if (auto st = presenter.readback_presented(w, h, pixels); !st.ok()) return failure(st);
                    if (w != tick.width_px || h != tick.height_px ||
                        std::none_of(pixels.begin(), pixels.end(), [](std::uint8_t value) { return value != 0; })) {
                        return failure({cp::Code::invalid, 0, "application presented an empty or wrong-sized first frame"});
                    }
                    if (fault_once && !faulted) {
                        auto* window = pair.process_for_test(ae::AppKeeper::Child::window);
                        server_before = pair.process_for_test(ae::AppKeeper::Child::server)->pid();
                        if (auto st = window->kill_group(); !st.ok()) return give_up(st);
                        faulted = true;
                    } else if (!fault_once || (saw_rescue && !presenter.snapshot().rescue_active && !display.rescue().active())) {
                        const auto* server = pair.process_for_test(ae::AppKeeper::Child::server);
                        if (fault_once && (server == nullptr || server->pid() != server_before))
                            return give_up({cp::Code::invalid, 0, "the server did not outlive its window"});
                        pair.quit_and_wait();
                        if (fault_once) {
                            std::printf("Nexus.app restart ok: Rescue shown, a new window presented %ux%u, the same server\n", w, h);
                            return 0;
                        }
                        std::printf("Nexus.app interactive startup ok: bidirectional local sync and child IOSurface %ux%u\n", w, h);
                        return 0;
                    }
                }
            }
            if (auto st = pair.step(tick); !st.ok()) return give_up(st);
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    // The launcher and application children can log through inherited pipes. A closed reader
    // must leave them free to finish shutdown. Process::spawn resets signals for programs they start.
    if (std::signal(SIGPIPE, SIG_IGN) == SIG_ERR) return 1;
    @autoreleasepool {
        using namespace nexus::app::engine;
        namespace cw = nexus::core::window;
        namespace cr = nexus::core::rescue;
        namespace ci = nexus::core::interface;
        namespace cp = nexus::core::platform;

        // Its children are not the login item.
        const bool by_item = opened_by_login_item(std::getenv("XPC_SERVICE_NAME"));
        if (by_item) (void)::unsetenv("XPC_SERVICE_NAME");
        const bool no_shell_path = bare_path(std::getenv("PATH") ? std::getenv("PATH") : "");
        {
            const char* given = std::getenv("PATH");
            const char* home = std::getenv("HOME");
            // Here, once, for the window and the server: both are started from this process.
            if (::setenv("PATH", server_path(given ? given : "", home ? home : "").c_str(), 1) != 0) return 1;
        }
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
        bool expect_handover = false;
        bool fault_once = false;

        bool value_missing = false;
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            auto next_val = [&]() -> std::string {
                if (i + 1 < argc) return argv[++i];
                value_missing = true;
                return {};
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
            else if (arg == ae::kHandoverArgument) expect_handover = true;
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
            } else {
                // Never opened as if it had not been said: a login item or a supervisor with words of another program's
                // would have a second nexus on the default state directory.
                tell("\"" + arg + "\" is no argument of nexus");
                return refused_exit(2, by_item);
            }
            if (value_missing) {
                std::fprintf(stderr, "Nexus.app: %s needs a value\n", arg.c_str());
                return 2;
            }
        }

        if (!repo_root_overridden) {
            cfg.repo_root = bundled_game_root();
            if (cfg.repo_root.empty()) {
                std::fprintf(stderr, "Nexus.app: missing readable Resources/scripts/sprint/dashboard.star; "
                                     "rebuild Nexus.app or supply --repo-root\n");
                return refused_exit(1, by_item);
            }
        }

        const bool application_child = mode == "app-window" || mode == "app-server";
        bool hands_over = false;
        if (mode == "interactive" || application_child) {
            const char* home = NSHomeDirectory().fileSystemRepresentation;
            // By a person, on his own state: launchd is asked to open it, which opens it again after a crash.
            hands_over = !by_item && !headless && !application_child && cfg.state_dir.empty() && home != nullptr &&
                         login_item_is_this(home);
            const auto status = resolve_desktop_state(cfg.state_dir, home ? home : "",
                                                      headless || application_child, cfg.state_dir);
            if (!status.ok()) {
                tell(status.what);
                return refused_exit(2, by_item);
            }
        }

        if (application_child) {
            const auto side = mode == "app-server" ? ci::Side::server : ci::Side::window;
            return run_application_child(side, cfg, dylib_path, expect_handover);
        }
        if (mode == "interactive") {
            if (once && !headless) {
                std::fprintf(stderr, "Nexus.app: --once requires --headless\n");
                return 2;
            }
            std::signal(SIGTERM, [](int) { asked_to_end = 1; });
            StateClaim claim;
            char answer = 0;
            auto status = claim_state(cfg.state_dir, !hands_over, claim, answer);
            if (hands_over && status.ok() && !asked_to_end) {
                if (launchd_opens_it()) return 0;
                status = claim_state(cfg.state_dir, true, claim, answer);
            }
            if (asked_to_end) return 0;
            if (answer == kShown) {
                std::fprintf(stderr, "Nexus.app: nexus is open already on %s, and its window is shown\n",
                             cfg.state_dir.c_str());
                return 0;
            } else if (status.code == cp::Code::busy) {
                // `what` names the process that has it.
                tell(answer == kNoWindow ? "nexus runs already on " + cfg.state_dir + ", started without a window: " + status.what
                                         : "nexus is open already on " + cfg.state_dir + " and does not answer: " + status.what);
                return answer == kNoWindow ? 0 : refused_exit(1, by_item);
            } else if (!status.ok()) {
                tell(status.what);
                return refused_exit(1, by_item);
            }
            if (no_shell_path) take_shell_path();
            if (asked_to_end) return 0;
            return run_live_window(cfg, dylib_path, headless, overlay, once, fault_once, claim.opened);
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
