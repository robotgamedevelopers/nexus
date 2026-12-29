// Two versions of one test application. Like the engine, the server retires
// on drain. Log the exact state handed in to each new process, including
// the old version coming back. No UI or vendor is required.
#include "interface/interface.h"
#include "platform/platform.h"
#include <chrono>
#include <fstream>
#include <thread>

#if defined(_WIN32)
#define DAY_EXPORT __declspec(dllexport)
#else
#define DAY_EXPORT __attribute__((visibility("default")))
#endif

namespace {
using namespace nexus::core;

// Same ABI as core/cmake/application_stub.cpp.
struct RunOptions {
    std::uint32_t struct_size;
    std::uint32_t abi_version;
    std::intptr_t connection_handle;
    std::uint32_t flags;
    std::uint32_t expected_held;
    std::uint64_t heartbeat_timeout_ms;
    char error_buf[512];
};

int day(bool server, RunOptions* options) {
    std::string root, build, scenario;
    if (!platform::environment_value("NEXUS_APP_ROOT", root) ||
        !platform::environment_value("NEXUS_APP_BUILD_ID", build)) return 2;
    (void)platform::read_file(root + "/day-" + build, 64, scenario);
    if (!server) {
        if (scenario == "nohello") return 1;
        if (scenario == "slow") std::this_thread::sleep_for(std::chrono::milliseconds(2600));
        if (scenario == "normal") std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    platform::Handle conn(static_cast<platform::native_handle>(options->connection_handle));
    interface::Session session(interface::Role::application);
    const auto side = server ? interface::Side::server : interface::Side::window;
    interface::Hello hello;
    hello.side = side;
    hello.major = interface::kInterfaceMajor;
    hello.minor = interface::kInterfaceMinor;
    hello.schema_build = interface::schema_build();
    hello.current_state_epoch = 1;
    if (!session.client_handshake(conn, hello).ok()) return 1;
    const std::string role = server ? "server" : "window";
    if (options->flags & 1u) {
        interface::Message in;
        if (!session.recv(conn, in).ok() || in.kind != interface::MessageKind::handover) return 3;
        const auto& bytes = in.handover.payload;
        std::ofstream(root + "/" NEXUS_STUB_VARIANT "-" + role) << std::string(bytes.begin(), bytes.end());
    }
    interface::Message ready;
    ready.kind = interface::MessageKind::ready;
    ready.ready = {side, server ? "nexus-engine-server-ready" : "nexus-engine-window-ready"};
    if (!session.send(conn, ready).ok()) return 1;
    if (!server) {
        platform::Handle near_end, far_end;
        if (!platform::local_pair(near_end, far_end).ok()) return 1;
        interface::Message surface;
        surface.kind = interface::MessageKind::surface;
        surface.surface = {1, 64, 64, 1.0f, interface::SurfaceKind::shm, 256, 1};
        surface.handle = std::move(far_end);
        if (!session.send(conn, surface).ok()) return 1;
    }
    std::uint64_t round = 0;
    for (;;) {
        interface::Message in, out;
        if (!session.recv(conn, in).ok()) return 0;
        if (in.kind == interface::MessageKind::heartbeat || in.kind == interface::MessageKind::frame_tick) {
            std::string signal;
            if (!server && scenario == "dies" && platform::read_file(root + "/end-day-window", 64, signal).ok())
                return 7;
            out.kind = interface::MessageKind::heartbeat;
            out.heartbeat = {side, ++round};
        } else if (in.kind == interface::MessageKind::channel && in.channel.name == "nexus.runtime.drain") {
            out.kind = interface::MessageKind::handover;
            const std::string bytes = server ? "cursor" : "half-written";
            out.handover = {side, 1, {bytes.begin(), bytes.end()}};
            return session.send(conn, out).ok() ? 0 : 1;
        } else {
            continue;
        }
        if (!session.send(conn, out).ok()) return 0;
    }
}
}  // namespace

extern "C" DAY_EXPORT int nexus_app_run_server(void* options) {
    return day(true, static_cast<RunOptions*>(options));
}
extern "C" DAY_EXPORT int nexus_app_run_window(void* options) {
    return day(false, static_cast<RunOptions*>(options));
}
