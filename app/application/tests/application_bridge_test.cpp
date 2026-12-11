#include "app/application/application_abi.h"
#include "app/application/handover_envelope.h"
#include "app/application/overlay_controller.h"
#include "app/runtime/abi.h"
#include "app/window/window_shell.h"
#include "core/interface/interface.h"
#include "core/platform/platform.h"
#include "core/window/window.h"

#include <chrono>
#if !defined(_WIN32)
#include <unistd.h>
#endif
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace nexus::app::application;
namespace core_iface = nexus::core::interface;
namespace core_plat = nexus::core::platform;
namespace core_win = nexus::core::window;

#define CHECK(expr)                                                                  do {                                                                                 if (!(expr)) {                                                                       std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);             std::abort();                                                                }                                                                            } while (false)

void test_overlay_controller_and_rescue_guard() {
    bool quicksilver_open = false;
    OverlayController ov;
    ov.set_hide_when_apps_open({"com.blacktree.Quicksilver"});
    ov.set_screen_window_source([&]() {
        if (!quicksilver_open) return std::vector<ScreenWindowInfo>{};
        return std::vector<ScreenWindowInfo>{{99u, "com.blacktree.Quicksilver", 20}};
    });
    CHECK(ov.visible());
    CHECK(ov.alpha() > 0.99f);

    // Default macOS Rescue chord: Ctrl+Alt+Shift+Escape (0x29, 27) MUST ALWAYS pass to core!
    core_iface::Input rescue{};
    rescue.kind = core_iface::InputKind::key_down;
    rescue.modifiers = core_iface::mod::control | core_iface::mod::alt | core_iface::mod::shift;
    rescue.key_code = 0x29;
    rescue.key_sym = 27;
    CHECK(ov.route_input(rescue, false) == OverlayInputAction::PassToCoreRescue);
    CHECK(ov.rescue_pass_count() == 1);

    // Escape dismisses open menu/modal first, second Escape hides overlay:
    core_iface::Input esc{};
    esc.kind = core_iface::InputKind::key_down;
    esc.key_sym = 27;
    CHECK(ov.route_input(esc, true) == OverlayInputAction::DismissMenuOrModal);
    CHECK(ov.visible());
    CHECK(ov.route_input(esc, false) == OverlayInputAction::HiddenByUser);
    CHECK(!ov.visible());

    // Hotkey Cmd+` toggles show + cubic-out zoom (0.97 -> 1.0) & opacity fade:
    core_iface::Input hk{};
    hk.kind = core_iface::InputKind::key_down;
    hk.modifiers = core_iface::mod::super;
    hk.key_sym = '`';
    CHECK(ov.route_input(hk, false) == OverlayInputAction::ToggledShow);
    CHECK(ov.visible());
    CHECK(ov.animating());
    const float z0 = ov.zoom();
    ov.step_curve(0.08);
    const float z1 = ov.zoom();
    CHECK(z1 > z0 && ov.alpha() > 0.0f);
    ov.step_curve(0.5);
    CHECK(ov.zoom() > 0.999f && ov.alpha() > 0.999f && !ov.animating());

    // Cmd+Q hides overlay instead of terminating, Cmd+` re-shows:
    core_iface::Input cmd_q{};
    cmd_q.kind = core_iface::InputKind::key_down;
    cmd_q.modifiers = core_iface::mod::super;
    cmd_q.key_sym = 'q';
    CHECK(ov.route_input(cmd_q, false) == OverlayInputAction::HiddenByUser);
    CHECK(!ov.visible());
    CHECK(ov.route_input(hk, false) == OverlayInputAction::ToggledShow);
    ov.step_curve(0.5);
    CHECK(ov.visible());

    // Opening Quicksilver Control-Space borderless panel (layer < 25) steals focus & hides overlay:
    core_iface::Input focus_lost{};
    focus_lost.kind = core_iface::InputKind::focus;
    focus_lost.focused = false;
    quicksilver_open = true;
    CHECK(ov.route_input(focus_lost, false) == OverlayInputAction::HiddenBySwitcherOrLauncher);
    CHECK(!ov.visible());
    CHECK(ov.launcher_hide_count() == 1);

    // Cmd+Tab hides immediately when re-shown:
    CHECK(ov.route_input(hk, false) == OverlayInputAction::ToggledShow);
    core_iface::Input cmd_tab{};
    cmd_tab.kind = core_iface::InputKind::key_down;
    cmd_tab.modifiers = core_iface::mod::super;
    cmd_tab.key_sym = '\t';
    CHECK(ov.route_input(cmd_tab, false) == OverlayInputAction::HiddenBySwitcherOrLauncher);
    CHECK(!ov.visible());
    std::printf("[PASS] overlay_controller_and_rescue_guard\n");
}

void test_handover_envelope_roundtrip() {
    AppWindowBridgeHandover src{};
    src.generation = 7;
    src.views_scroll_y = 148.5f;
    src.views_filter = "state=ready";
    src.views_selected_card = "card-42";
    src.overlay_visible = true;
    src.overlay_keyed = false;
    src.overlay_alpha = 0.85f;
    src.overlay_zoom = 0.985f;
    src.hide_when_apps_open = {"com.blacktree.Quicksilver"};
    nexus::app::window::TranscriptEntry te{};
    te.entry_id = 1;
    te.from_person = true;
    te.text = "keep across swap";
    src.transcripts[1001u].push_back(te);

    auto bytes = encode_bridge_handover(src);
    AppWindowBridgeHandover dst{};
    CHECK(decode_bridge_handover(bytes.data(), bytes.size(), dst));
    CHECK(dst.generation == 7);
    CHECK(dst.views_filter == "state=ready");
    CHECK(dst.views_selected_card == "card-42");
    CHECK(dst.hide_when_apps_open.size() == 1 && dst.hide_when_apps_open[0] == "com.blacktree.Quicksilver");
    CHECK(dst.transcripts[1001u].size() == 1 && dst.transcripts[1001u][0].text == "keep across swap");
    std::printf("[PASS] handover_envelope_roundtrip\n");
}

void test_live_dso_surface_and_swap_handover() {
    core_plat::DynamicLibrary dso;
    CHECK(dso.open(NEXUS_BRIDGE_DSO_PATH, dso).ok());
    void* sym_api = nullptr;
    CHECK(dso.symbol("nexus_application_api_v2", sym_api).ok());
    void* sym_run_win = nullptr;
    CHECK(dso.symbol("nexus_app_run_window", sym_run_win).ok());
    void* sym_manifest = nullptr;
    CHECK(dso.symbol("nexus_app_manifest", sym_manifest).ok());
    (void)sym_api;

    NexusAppManifestFn manifest_fn = nullptr;
    std::memcpy(&manifest_fn, &sym_manifest, sizeof(manifest_fn));
    const NexusAppManifest* m = manifest_fn();
    CHECK(m != nullptr && m->abi_version == NEXUS_APP_ABI_VERSION);

    NexusAppRunFn run_win = nullptr;
    std::memcpy(&run_win, &sym_run_win, sizeof(run_win));

    // Zero-Prax dynamic input check on libnexus_application:
#if defined(__APPLE__)
    const std::string cmd = "otool -L \"" NEXUS_BRIDGE_DSO_PATH "\"";
#else
    const std::string cmd = "ldd \"" NEXUS_BRIDGE_DSO_PATH "\"";
#endif
    FILE* pp = ::popen(cmd.c_str(), "r");
    CHECK(pp != nullptr);
    std::string deps;
    char buf[512];
    while (std::fgets(buf, sizeof(buf), pp) != nullptr) deps += buf;
    CHECK(::pclose(pp) == 0);
    CHECK(deps.find("Prax") == std::string::npos);
    CHECK(deps.find("prax") == std::string::npos);

    // 1. Real Presenter (non-headless -> AppleIOSurface on macOS, shm on Linux) + DSO A window child thread:
    (void)::setenv("NEXUS_APPLICATION_REPO_ROOT", NEXUS_BRIDGE_REPO_ROOT, 1);

    core_win::Presenter presenter;
    core_win::WindowOptions wopts{};
    wopts.headless = false;
    wopts.initial = {640, 400, 1.0f, core_win::SafeAreaInsets{}, false};
    CHECK(presenter.open(wopts).ok());
    CHECK(presenter.activate_initial(1u).ok());

    std::vector<std::uint8_t> drained_handover;
    {
        core_plat::Handle host_h, child_h;
        CHECK(core_plat::local_pair(host_h, child_h).ok());
        NexusAppRunOptions ropts{};
        ropts.struct_size = static_cast<std::uint32_t>(sizeof(ropts));
        ropts.abi_version = NEXUS_APP_ABI_VERSION;
        ropts.connection_handle = static_cast<core_plat::native_handle>(child_h.get());

        int child_rc = -1;
        std::thread child([&]() { child_rc = run_win(&ropts); });

        core_iface::Session sess(core_iface::Role::core);
        core_iface::Hello accepted{};
        CHECK(sess.accept_hello(host_h, accepted).ok());

        bool got_ready = false;
        bool got_surface = false;
        const auto dl = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < dl && (!got_ready || !got_surface)) {
            core_iface::Message msg{};
            bool has = false;
            CHECK(sess.poll_recv(host_h, msg, has).ok());
            if (!has) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            if (msg.kind == core_iface::MessageKind::ready) got_ready = true;
            else if (msg.kind == core_iface::MessageKind::surface) {
                const auto fmt = msg.surface.format == 2 ? core_win::PixelFormat::bgra8 : core_win::PixelFormat::rgba8;
                core_win::SurfaceDesc sd{msg.surface.frame_number, msg.surface.width_px, msg.surface.height_px,
                                         msg.surface.scale, msg.surface.kind, msg.surface.stride, fmt};
                CHECK(presenter.submit_surface(1u, sd, nullptr, std::move(msg.handle)).ok());
                core_iface::FrameTick tick{};
                CHECK(presenter.tick_frame(tick).ok());
                got_surface = true;
            }
        }
        CHECK(got_ready && got_surface);

        std::uint32_t rw = 0, rh = 0;
        std::vector<std::uint8_t> rgba;
        CHECK(presenter.readback_presented(rw, rh, rgba).ok());
        CHECK(rw == 960u && rh == 640u && rgba.size() == 960u * 640u * 4u);

        // Send a 640x400 frame_tick and verify IOSurface/shm resize + live presentation:
        core_iface::Message ft{};
        ft.kind = core_iface::MessageKind::frame_tick;
        ft.frame_tick = {2u, 640u, 400u, 640.0f, 400.0f, 1.0f};
        CHECK(sess.send(host_h, ft).ok());
        bool got_resized = false;
        const auto rdl = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < rdl && !got_resized) {
            core_iface::Message msg{};
            bool has = false;
            CHECK(sess.poll_recv(host_h, msg, has).ok());
            if (!has) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); continue; }
            if (msg.kind == core_iface::MessageKind::surface && msg.surface.width_px == 640u && msg.surface.height_px == 400u) {
                const auto fmt = msg.surface.format == 2 ? core_win::PixelFormat::bgra8 : core_win::PixelFormat::rgba8;
                core_win::SurfaceDesc sd{msg.surface.frame_number, msg.surface.width_px, msg.surface.height_px,
                                         msg.surface.scale, msg.surface.kind, msg.surface.stride, fmt};
                CHECK(presenter.submit_surface(1u, sd, nullptr, std::move(msg.handle)).ok());
                core_iface::FrameTick tick{};
                CHECK(presenter.tick_frame(tick).ok());
                got_resized = true;
            }
        }
        CHECK(got_resized);
        rgba.clear();
        CHECK(presenter.readback_presented(rw, rh, rgba).ok());
        CHECK(rw == 640u && rh == 400u && rgba.size() == 640u * 400u * 4u);
        bool any_non_bg = false;
        for (std::size_t i = 0; i + 3 < rgba.size(); i += 4) {
            if (rgba[i] == 0x58 && rgba[i + 1] == 0xA6 && rgba[i + 2] == 0xFF) {
                any_non_bg = true;
                break;
            }
        }
        CHECK(any_non_bg);

        // Mutate state & drain handover:
        core_iface::Message set_m{};
        set_m.kind = core_iface::MessageKind::channel;
        const std::string st_txt = "filter state=ready card card-99 scroll 210 draft preserve_me";
        set_m.channel = {core_iface::ChannelOp::data, 1u, "cutover.set_state", {}, {st_txt.begin(), st_txt.end()}};
        CHECK(sess.send(host_h, set_m).ok());

        core_iface::Message dr_m{};
        dr_m.kind = core_iface::MessageKind::channel;
        dr_m.channel = {core_iface::ChannelOp::data, 2u, "nexus.runtime.drain", {}, {}};
        CHECK(sess.send(host_h, dr_m).ok());

        const auto ddl = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < ddl && drained_handover.empty()) {
            core_iface::Message msg{};
            bool has = false;
            if (!sess.poll_recv(host_h, msg, has).ok()) break;
            if (!has) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            if (msg.kind == core_iface::MessageKind::handover) {
                drained_handover = std::move(msg.handover.payload);
                break;
            }
        }
        CHECK(!drained_handover.empty());
        host_h.reset();
        child.join();
        CHECK(child_rc == 0);
        (void)child_h.release();
    }

    // 2. Restore handover into candidate instance B and verify preserved filter/card/scroll:
    {
        AppWindowBridgeHandover decoded{};
        CHECK(decode_bridge_handover(drained_handover.data(), drained_handover.size(), decoded));
        CHECK(decoded.views_filter == "state=ready");
        CHECK(decoded.views_selected_card == "card-99");
        CHECK(decoded.views_scroll_y > 209.0f);

        core_plat::Handle host_h, child_h;
        CHECK(core_plat::local_pair(host_h, child_h).ok());
        NexusAppRunOptions ropts{};
        ropts.struct_size = static_cast<std::uint32_t>(sizeof(ropts));
        ropts.abi_version = NEXUS_APP_ABI_VERSION;
        ropts.flags = NEXUS_APP_FLAG_EXPECT_HANDOVER;
        ropts.connection_handle = static_cast<core_plat::native_handle>(child_h.get());

        int child_rc = -1;
        std::thread child([&]() { child_rc = run_win(&ropts); });

        core_iface::Session sess(core_iface::Role::core);
        core_iface::Hello accepted{};
        CHECK(sess.accept_hello(host_h, accepted).ok());

        core_iface::Message ho{};
        ho.kind = core_iface::MessageKind::handover;
        ho.handover = {core_iface::Side::window, 2u, drained_handover};
        CHECK(sess.send(host_h, ho).ok());

        bool got_surface = false;
        const auto ddl = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < ddl && !got_surface) {
            core_iface::Message msg{};
            bool has = false;
            CHECK(sess.poll_recv(host_h, msg, has).ok());
            if (!has) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            if (msg.kind == core_iface::MessageKind::surface) got_surface = true;
        }
        CHECK(got_surface);
        host_h.reset();
        child.join();
        CHECK(child_rc == 0);
        (void)child_h.release();
    }
    presenter.close();
    std::printf("[PASS] live_dso_surface_and_swap_handover\n");
}

} // namespace

void test_bridge_window_session_live_bindings_reload() {
    core_plat::DynamicLibrary dso;
    CHECK(dso.open(NEXUS_BRIDGE_DSO_PATH, dso).ok());
    void* sym_run_win = nullptr;
    CHECK(dso.symbol("nexus_app_run_window", sym_run_win).ok());
    NexusAppRunFn run_win = nullptr;
    std::memcpy(&run_win, &sym_run_win, sizeof(run_win));

    namespace fs = std::filesystem;
    const auto stamp = static_cast<unsigned long long>(
        std::chrono::steady_clock::now().time_since_epoch().count());
#if defined(_WIN32)
    const unsigned long pid = 0ul;
#else
    const unsigned long pid = static_cast<unsigned long>(::getpid());
#endif
    const fs::path tmp_root = fs::temp_directory_path() /
        ("nexus_bridge_live_bindings_reload_test_" + std::to_string(pid) + "_" + std::to_string(stamp));
    struct TempDirEnvGuard {
        fs::path path;
        ~TempDirEnvGuard() {
            (void)::unsetenv("NEXUS_APPLICATION_REPO_ROOT");
            std::error_code rm_ec;
            fs::remove_all(path, rm_ec);
        }
    } tmp_guard{tmp_root};
    std::error_code ec;
    fs::create_directories(tmp_root / "game", ec);
    CHECK(!ec);
    fs::copy(fs::path(NEXUS_BRIDGE_REPO_ROOT) / "game", tmp_root / "game", fs::copy_options::recursive, ec);
    CHECK(!ec);

    const std::string tmp_root_str = tmp_root.string();
    (void)::setenv("NEXUS_APPLICATION_REPO_ROOT", tmp_root_str.c_str(), 1);

    core_win::Presenter presenter;
    core_win::WindowOptions wopts{};
    wopts.headless = false;
    wopts.initial = {640, 400, 1.0f, core_win::SafeAreaInsets{}, false};
    CHECK(presenter.open(wopts).ok());
    CHECK(presenter.activate_initial(1u).ok());

    {
        core_plat::Handle host_h, child_h;
        CHECK(core_plat::local_pair(host_h, child_h).ok());
        NexusAppRunOptions ropts{};
        ropts.struct_size = static_cast<std::uint32_t>(sizeof(ropts));
        ropts.abi_version = NEXUS_APP_ABI_VERSION;
        ropts.connection_handle = static_cast<core_plat::native_handle>(child_h.get());

        int child_rc = -1;
        std::thread child([&]() { child_rc = run_win(&ropts); });

        core_iface::Session sess(core_iface::Role::core);
        core_iface::Hello accepted{};
        CHECK(sess.accept_hello(host_h, accepted).ok());

        bool got_ready = false;
        bool got_surface = false;
        const auto dl = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < dl && (!got_ready || !got_surface)) {
            core_iface::Message msg{};
            bool has = false;
            CHECK(sess.poll_recv(host_h, msg, has).ok());
            if (!has) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            if (msg.kind == core_iface::MessageKind::ready) got_ready = true;
            else if (msg.kind == core_iface::MessageKind::surface) got_surface = true;
        }
        CHECK(got_ready && got_surface);

        auto fetch_window_state = [&](std::uint64_t req_id) {
            core_iface::Message req{};
            req.kind = core_iface::MessageKind::channel;
            req.channel = {core_iface::ChannelOp::data, req_id, "nexus.runtime.snapshot", {}, {}};
            CHECK(sess.send(host_h, req).ok());
            std::vector<std::uint8_t> blob;
            const auto sdl = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (std::chrono::steady_clock::now() < sdl && blob.empty()) {
                core_iface::Message msg{};
                bool has = false;
                CHECK(sess.poll_recv(host_h, msg, has).ok());
                if (!has) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    continue;
                }
                if (msg.kind == core_iface::MessageKind::channel && msg.channel.name == "nexus.runtime.snapshot") {
                    blob = std::move(msg.channel.payload);
                    break;
                }
            }
            CHECK(!blob.empty());
            AppWindowBridgeHandover br{};
            CHECK(decode_bridge_handover(blob.data(), blob.size(), br));
            nexus::app::window::WindowHandoverState wh{};
            CHECK(nexus::app::window::decode_window_handover(br.window_shell_bytes, wh).is_ok());
            return wh;
        };

        const auto st0 = fetch_window_state(10u);
        CHECK(st0.tabs.size() == 1u);
        CHECK(st0.closed_tabs.empty());

        const fs::path bindings_path = tmp_root / "game" / "views" / "bindings.star";
        std::string src;
        {
            std::ifstream in(bindings_path, std::ios::binary);
            CHECK(in.is_open());
            src.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        }
        const std::string close_line = R"(        {"key": "Command+W", "action": "close_tab", "desc": "Close tab", "listed": True},)";
        const std::string find_line = R"(        {"key": "Command+F", "action": "find", "desc": "Find in view", "listed": True},)";
        const std::size_t cpos = src.find(close_line);
        CHECK(cpos != std::string::npos);

        // 1. Remove Command+W -> close_tab live and verify BridgeWindowSession reloads & clears Command+W!
        std::string removed_close = src;
        removed_close.erase(cpos, close_line.size());
        {
            std::ofstream out(bindings_path, std::ios::binary | std::ios::trunc);
            CHECK(out.is_open());
            out.write(removed_close.data(), static_cast<std::streamsize>(removed_close.size()));
            out.flush();
            CHECK(out.good());
        }

        core_iface::Message key_w{};
        key_w.kind = core_iface::MessageKind::input;
        key_w.input.kind = core_iface::InputKind::key_down;
        key_w.input.modifiers = core_iface::mod::super;
        key_w.input.key_sym = 'w';
        CHECK(sess.send(host_h, key_w).ok());

        const auto st1 = fetch_window_state(11u);
        CHECK(st1.tabs.size() == 1u);
        CHECK(st1.closed_tabs.empty());

        // 2. Rebind Command+F -> close_tab live and verify BridgeWindowSession reloads & applies it!
        const std::size_t fpos = removed_close.find(find_line);
        CHECK(fpos != std::string::npos);
        std::string rebound_close = removed_close;
        rebound_close.replace(
            fpos,
            find_line.size(),
            R"(        {"key": "Command+F", "action": "close_tab", "desc": "Close tab", "listed": True},)");
        {
            std::ofstream out(bindings_path, std::ios::binary | std::ios::trunc);
            CHECK(out.is_open());
            out.write(rebound_close.data(), static_cast<std::streamsize>(rebound_close.size()));
            out.flush();
            CHECK(out.good());
        }

        core_iface::Message key_f{};
        key_f.kind = core_iface::MessageKind::input;
        key_f.input.kind = core_iface::InputKind::key_down;
        key_f.input.modifiers = core_iface::mod::super;
        key_f.input.key_sym = 'f';
        CHECK(sess.send(host_h, key_f).ok());

        const auto st2 = fetch_window_state(12u);
        CHECK(st2.tabs.empty());
        CHECK(st2.closed_tabs.size() == 1u);

        host_h.reset();
        child.join();
        CHECK(child_rc == 0);
        (void)child_h.release();
    }
    presenter.close();
    fs::remove_all(tmp_root, ec);
    (void)::setenv("NEXUS_APPLICATION_REPO_ROOT", NEXUS_BRIDGE_REPO_ROOT, 1);
    std::printf("[PASS] bridge_window_session_live_bindings_reload\n");
}

int main() {
    test_overlay_controller_and_rescue_guard();
    test_handover_envelope_roundtrip();
    test_live_dso_surface_and_swap_handover();
    test_bridge_window_session_live_bindings_reload();
    return 0;
}
