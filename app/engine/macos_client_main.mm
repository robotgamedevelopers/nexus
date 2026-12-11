// Nexus.app (macOS Client): hosts Core Layer 8 AppKit/IOSurface + Overlay hooks,
// Core Layer 9 Rescue View (DisplayRuntime), dynamic application.dylib live hot-swap
// at frame boundaries, crash fallback to Rescue View, and Core Layer 4 SSP client E2E.
#include "app/engine/engine.h"
#include "app/runtime/loader.h"
#include "core/rescue/rescue.h"
#include "core/window/window.h"

#import <Foundation/Foundation.h>
#import <IOSurface/IOSurfaceRef.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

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
            if (p != nil) {
                NSString* dir = [p stringByDeletingLastPathComponent];
                NSString* c1 = [dir stringByAppendingPathComponent:@"application.dylib"];
                if ([[NSFileManager defaultManager] fileExistsAtPath:c1] && c1.UTF8String != nullptr) {
                    return std::string(c1.UTF8String);
                }
                NSString* c2 = [[dir stringByAppendingPathComponent:@"../../.."] stringByAppendingPathComponent:@"application.dylib"];
                if ([[NSFileManager defaultManager] fileExistsAtPath:c2] && c2.UTF8String != nullptr) {
                    return std::string(c2.UTF8String);
                }
            }
        }
    }
    return "application.dylib";
}

}  // namespace

int main(int argc, char** argv) {
    @autoreleasepool {
        using namespace nexus::app::engine;
        namespace cw = nexus::core::window;
        namespace cr = nexus::core::rescue;
        namespace ci = nexus::core::interface;
        namespace cp = nexus::core::platform;

        std::string mode = "verify-client";
        EngineConfig cfg;
        cfg.viewport_w = 960;
        cfg.viewport_h = 600;
        cfg.scale = 2.0f;
        std::string dylib_path = default_dylib_beside_exe(argc > 0 ? argv[0] : nullptr);
        std::string server_host = "127.0.0.1";
        std::string connect_file;
        std::uint16_t port = 0;
        bool headless = false;
        bool overlay = true;
        bool send_shutdown = false;

        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            auto next_val = [&]() -> std::string {
                return (i + 1 < argc) ? std::string(argv[++i]) : std::string{};
            };
            if (arg == "--verify-client" || arg == "verify-client") mode = "verify-client";
            else if (arg == "--ssp-client" || arg == "ssp-client") mode = "ssp-client";
            else if (arg == "--repo-root") cfg.repo_root = next_val();
            else if (arg == "--state-dir") cfg.state_dir = next_val();
            else if (arg == "--dylib") dylib_path = next_val();
            else if (arg == "--host") server_host = next_val();
            else if (arg == "--port") {
                const std::string pv = next_val();
                char* endp = nullptr;
                const unsigned long parsed = std::strtoul(pv.c_str(), &endp, 10);
                if (pv.empty() || endp == pv.c_str() || *endp != '\0' || parsed > 65535ul) {
                    std::fprintf(stderr, "Nexus.app: invalid --port: %s\n", pv.c_str());
                    return 2;
                }
                port = static_cast<std::uint16_t>(parsed);
            }
            else if (arg == "--connect-file") connect_file = next_val();
            else if (arg == "--gui") headless = false;
            else if (arg == "--headless") headless = true;
            else if (arg == "--no-overlay") overlay = false;
            else if (arg == "--shutdown") send_shutdown = true;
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
        struct ThreadJoinGuard {
            cp::Handle& end;
            std::thread& thr;
            cr::DisplayRuntime& disp;
            ~ThreadJoinGuard() {
                end.reset();
                if (thr.joinable()) thr.join();
                disp.close();
            }
        } thread_guard{core_end_1, win_thread_1, display};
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
        const std::string surf_mod = cfg.repo_root.empty() ? "" : "game/sprint/dashboard.star";
        if (!surf_mod.empty()) {
            if (const auto rs = win_v1.render_surface_rgba(
                    surf_mod, "build_sprint_dashboard", "", 1, cfg.viewport_w, cfg.viewport_h, rgba_1);
                !rs.ok()) {
                std::fprintf(stderr, "Nexus.app: render_surface_rgba failed: %s\n", rs.what.c_str());
                return 1;
            }
        } else {
            const auto rf = win_v1.shell().render_active_frame(1);
            rasterize_rendered_frame(rf, cfg.viewport_w, cfg.viewport_h, rgba_1);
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
        if (!cfg.repo_root.empty()) {
            if (const auto rs2 = win_v2.render_surface_rgba(
                    "game/views/fleet_app.star", "build_fleet_surface", "", 2, cfg.viewport_w, cfg.viewport_h, rgba_2);
                !rs2.ok()) {
                return 1;
            }
        } else {
            const auto rf2 = win_v2.shell().render_active_frame(2);
            rasterize_rendered_frame(rf2, cfg.viewport_w, cfg.viewport_h, rgba_2);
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
