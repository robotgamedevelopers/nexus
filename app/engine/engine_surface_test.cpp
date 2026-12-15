#include "app/engine/engine.h"
#include "core/window/window.h"

#include <chrono>
#include <cstdio>
#include <cstdint>
#include <thread>
#include <utility>
#include <vector>

namespace {
namespace ci = nexus::core::interface;
namespace cp = nexus::core::platform;
namespace cw = nexus::core::window;
namespace ae = nexus::app::engine;
using namespace std::chrono_literals;

bool expect(bool condition, const char* description) {
    if (!condition) std::fprintf(stderr, "engine surface: %s\n", description);
    return condition;
}

bool receive(ci::Session& session, const cp::Handle& connection, ci::Message& message) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (std::chrono::steady_clock::now() < deadline) {
        bool has_message = false;
        const auto status = session.poll_recv(connection, message, has_message);
        if (!expect(status.ok(), status.what.c_str())) return false;
        if (has_message) return true;
        std::this_thread::sleep_for(1ms);
    }
    return expect(false, "timed out waiting for app");
}

bool present_tick(ci::Session& session, const cp::Handle& connection, cw::Presenter& presenter,
                  ae::UnifiedWindowEngine& reference, std::uint64_t sequence,
                  std::uint32_t width, std::uint32_t height, float scale) {
    const cw::WindowGeometry geometry{width, height, scale, {}, true};
    if (!expect(presenter.set_geometry(geometry).ok(), "set presenter geometry")) return false;
    ci::Message tick{};
    tick.kind = ci::MessageKind::frame_tick;
    tick.frame_tick = {sequence, width, height, width / scale, height / scale, scale};

    ci::Message message{};
    if (!expect(session.send(connection, tick).ok(), "send frame tick") ||
        !receive(session, connection, message) ||
        !expect(message.kind == ci::MessageKind::surface, "receive surface before heartbeat")) return false;

    const auto& frame = message.surface;
#if defined(__APPLE__)
    constexpr auto kind = ci::SurfaceKind::iosurface;
#else
    constexpr auto kind = ci::SurfaceKind::shm;
#endif
    if (!expect(frame.frame_number == sequence && frame.width_px == width && frame.height_px == height &&
                frame.scale == scale && frame.kind == kind && frame.stride >= width * 4u && frame.format == 2u,
                "check frame metadata")) return false;
    const cw::SurfaceDesc desc{frame.frame_number, frame.width_px, frame.height_px,
                               frame.scale, frame.kind, frame.stride, cw::PixelFormat::bgra8};
    const auto submitted = presenter.submit_surface(1, desc, nullptr, std::move(message.handle));
    ci::FrameTick presenter_tick{};
    if (!expect(submitted.ok(), submitted.what.c_str()) ||
        !expect(presenter.tick_frame(presenter_tick).ok(), "present imported surface")) return false;

    std::uint32_t actual_width = 0;
    std::uint32_t actual_height = 0;
    std::vector<std::uint8_t> actual;
    std::vector<std::uint8_t> expected;
    if (!expect(presenter.readback_presented(actual_width, actual_height, actual).ok(), "read presented pixels") ||
        !expect(reference.render_surface_rgba("game/sprint/dashboard.star", "build_sprint_dashboard",
                                              "", sequence, width, height, expected, scale).ok(), "render reference") ||
        !expect(actual_width == width && actual_height == height && actual == expected,
                "match presented RGBA pixels to rendered frame")) return false;

    return receive(session, connection, message) &&
           expect(message.kind == ci::MessageKind::heartbeat && message.heartbeat.round == sequence,
                  "acknowledge frame tick");
}
}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    ae::EngineConfig config;
    config.repo_root = argv[1];
    config.frame_time_override = [](std::uint64_t frame) {
        return ae::AnimationClock::Clock::time_point{} + 17ms * static_cast<std::int64_t>(frame);
    };
    // Match the real window's connecting state without feeding it a server snapshot.
    nexus::app::sync::MemoryChannelPair reference_link;
    ae::UnifiedWindowEngine reference(config);

    cw::Presenter presenter;
    cw::WindowOptions options{};
    options.headless = false;
    options.initial = {320, 200, 1.0f, {}, true};
    if (!expect(reference.open(&reference_link.window_side()).ok(), "open reference renderer") ||
        !expect(presenter.open(options).ok(), "open native surface presenter") ||
        !expect(presenter.activate_initial(1).ok(), "activate presenter stream")) return 1;

    cp::Handle core_end;
    cp::Handle app_end;
    if (!expect(cp::local_pair(core_end, app_end).ok(), "open local IPC pair")) return 1;
    NexusAppRunOptions app_options{};
    app_options.struct_size = sizeof(app_options);
    app_options.abi_version = NEXUS_APP_ABI_VERSION;
    app_options.connection_handle = app_end.get();
    std::thread app([&] {
        (void)ae::run_unified_l6_side(ci::Side::window, &app_options, config);
        app_end.reset();
    });

    ci::Session session(ci::Role::core);
    ci::Hello hello{};
    ci::Message ready{};
    const bool passed = expect(session.accept_hello(core_end, hello).ok(), "negotiate L6 interface") &&
        receive(session, core_end, ready) && expect(ready.kind == ci::MessageKind::ready, "wait for app readiness") &&
        receive(session, core_end, ready) &&
        expect(ready.kind == ci::MessageKind::channel && ready.channel.name == "app.pair.sync.state" &&
               !ready.channel.payload.empty(), "receive the window sync hello") &&
        present_tick(session, core_end, presenter, reference, 1, 320, 200, 1.0f) &&
        present_tick(session, core_end, presenter, reference, 2, 640, 400, 2.0f) &&
        present_tick(session, core_end, presenter, reference, 3, 640, 400, 1.0f) &&
        present_tick(session, core_end, presenter, reference, 4, 481, 300, 2.0f);
    core_end.reset();
    app.join();
    if (!passed && app_options.error_buf[0] != '\0') std::fprintf(stderr, "%s\n", app_options.error_buf);
    return passed ? 0 : 1;
}
