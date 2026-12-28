// The smallest application core can run (`application.{dylib,so,dll}`, installed to lib/nexus and loaded by `core app
// <role>`): it speaks the core/application interface for real, as any application must. Each side says hello with its
// own version, says ready, answers every heartbeat and frame tick from core with a heartbeat of its own, and hands
// over (empty) when asked to drain; the window side shows one blank surface. It ends when core closes the connection.
// It also leaves `app_ran.<role>` under the root, naming its build, for the packaging test.
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>

#include "interface/interface.h"
#include "platform/platform.h"

#if defined(_WIN32)
#define NEXUS_APP_EXPORT __declspec(dllexport)
#else
#define NEXUS_APP_EXPORT __attribute__((visibility("default")))
#endif

namespace {

using namespace nexus::core;

// As core's run_app_host passes it (core/supervisor/cli_main.cpp).
struct RunOptions {
    std::uint32_t struct_size;
    std::uint32_t abi_version;
    std::intptr_t connection_handle;
    std::uint32_t flags;
    std::uint32_t expected_held;
    std::uint64_t heartbeat_timeout_ms;
    char error_buf[512];
};

int fail(RunOptions* options, const platform::Status& s) {
    if (options != nullptr) {
        std::snprintf(options->error_buf, sizeof options->error_buf, "%s", s.what.c_str());
    }
    return 1;
}

void leave_marker(interface::Side side) {
    std::string root, build;
    if (!platform::environment_value("NEXUS_APP_ROOT", root) || !platform::environment_value("NEXUS_APP_BUILD_ID", build)) {
        return;
    }
    const std::string text = build + "\n";
    const char* role = side == interface::Side::server ? "server" : "window";
    (void)platform::durable_replace(root + "/app_ran." + role, text.data(), text.size());
}

int run(interface::Side side, RunOptions* options) {
    if (options == nullptr || options->connection_handle == platform::invalid_handle) {
        return 2;
    }
    leave_marker(side);
    platform::Handle conn(static_cast<platform::native_handle>(options->connection_handle));
    interface::Limits limits;
    limits.io_timeout_ms = 30000;  // core beats every second: thirty seconds of silence is a core that is gone
    interface::Session session(interface::Role::application, limits);
    interface::Hello hello;
    hello.side = side;
    hello.major = interface::kInterfaceMajor;
    hello.min_minor = 0;
    hello.minor = interface::kInterfaceMinor;
    hello.schema_build = interface::schema_build();
    hello.current_state_epoch = 1;
    interface::HelloReply reply;
    platform::Status s = session.client_handshake(conn, hello, &reply);
    if (s.ok() && !reply.accepted) {
        s = platform::Status{platform::Code::invalid, 0, "core refused the hello: " + reply.reason};
    }
    // For core's tests: `stub_open` under the root has the server open slowly, saying so ("slow MS"), or refuse its open
    // for a reason a person mends ("refuse WHY").
    std::string open_as, stub_root;
    if (s.ok() && side == interface::Side::server && platform::environment_value("NEXUS_APP_ROOT", stub_root) &&
        platform::read_file(stub_root + "/stub_open", 256, open_as).ok()) {
        if (open_as.rfind("refuse ", 0) == 0) {
            std::snprintf(options->error_buf, sizeof options->error_buf, "%s", open_as.c_str() + 7);
            return interface::kOpenRefusedExit;
        }
        if (open_as.rfind("slow ", 0) == 0) {
            const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::atoi(open_as.c_str() + 5));
            while (s.ok() && std::chrono::steady_clock::now() < until) {
                interface::Message opening;
                opening.kind = interface::MessageKind::channel;
                opening.channel = {interface::ChannelOp::data, 1, interface::kOpeningChannel, {}, {}};
                s = session.send(conn, opening);
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
            }
        }
    }
    if (s.ok()) {
        interface::Message ready;
        ready.kind = interface::MessageKind::ready;
#if defined(NEXUS_STUB_VARIANT)
        ready.ready = {side, "stub ready (test variant " NEXUS_STUB_VARIANT ")"};  // other bytes: another build
#else
        ready.ready = {side, "stub ready"};
#endif
        s = session.send(conn, ready);
    }
    std::string app_root;
    (void)platform::environment_value("NEXUS_APP_ROOT", app_root);
#if defined(NEXUS_STUB_VARIANT)
    const std::string held_log = app_root.empty() ? std::string() : (app_root + "/held_" NEXUS_STUB_VARIANT ".log");
#else
    const std::string held_log = app_root.empty() ? std::string() : (app_root + "/held_A.log");
    bool held_spawn_sent = false;
#endif
    if (s.ok() && side == interface::Side::window) {
        // One blank surface: shared memory of zeros, behind a handle core keeps (the far end of a pair here).
        platform::Handle near_end, far_end;
        s = platform::local_pair(near_end, far_end);
        interface::Message surface;
        surface.kind = interface::MessageKind::surface;
        surface.surface = {1, 64, 64, 1.0f, interface::SurfaceKind::shm, 256, 1};
        surface.handle = std::move(far_end);
        if (s.ok()) s = session.send(conn, surface);
    }
#if defined(NEXUS_STUB_HANG_AFTER_READY)
    // Built only for core's tests (core_test_hang_module): ready, then hung, its process alive and its connection open.
    while (s.ok()) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
#endif
    std::uint64_t round = 0;
    while (s.ok()) {
        interface::Message in;
        s = session.recv(conn, in);
        if (!s.ok()) {
            break;
        }
        interface::Message out;
        if (in.kind == interface::MessageKind::heartbeat || in.kind == interface::MessageKind::frame_tick) {
            out.kind = interface::MessageKind::heartbeat;
            out.heartbeat = {side, ++round};
            s = session.send(conn, out);
#if !defined(NEXUS_STUB_VARIANT)
            if (s.ok() && !held_spawn_sent && side == interface::Side::server && !app_root.empty()) {
                std::string cmd;
                if (platform::read_file(app_root + "/held_test.cmd", 4096, cmd).ok() && !cmd.empty()) {
                    held_spawn_sent = true;
                    interface::Message req;
                    req.kind = interface::MessageKind::process_request;
                    req.process_request.op = interface::ProcessOp::spawn;
#if defined(_WIN32)
                    // The Windows fixture supplies the absolute path of the test program.
                    req.process_request.executable = cmd;
                    req.process_request.args = {"held_child"};
#else
                    req.process_request.executable = "/bin/sh";
                    req.process_request.args = {"-c", cmd};
#endif
                    req.process_request.held = true;
                    s = session.send(conn, req);
                }
            }
#endif
        } else if (in.kind == interface::MessageKind::channel && in.channel.name == "nexus.runtime.drain") {
            out.kind = interface::MessageKind::handover;
            out.handover = {side, 1, {}};
            s = session.send(conn, out);
        } else if (in.kind == interface::MessageKind::process_notice && !held_log.empty()) {
            const auto& pn = in.process_notice;
            std::ofstream lf(held_log, std::ios::app);
            if (pn.op == interface::ProcessNoticeOp::held || pn.op == interface::ProcessNoticeOp::spawned) {
                lf << "spawned id=" << pn.process_id << " pid=" << pn.os_pid << " handle=" << (in.handle.valid() ? 1 : 0) << "\n";
            } else if (pn.op == interface::ProcessNoticeOp::lent) {
                lf << "lent id=" << pn.process_id << " pid=" << pn.os_pid << " handle=" << (in.handle.valid() ? 1 : 0) << "\n";
                if (in.handle.valid()) {
                    const char wake[] = "go\n";
                    (void)platform::write_all_timeout(in.handle, wake, sizeof(wake) - 1, 1000);
                }
            } else if (pn.op == interface::ProcessNoticeOp::exited) {
                lf << "exited id=" << pn.process_id << " pid=" << pn.os_pid << " code=" << pn.exit_code
                   << " signaled=" << (pn.signaled ? 1 : 0) << "\n";
            } else if (pn.op == interface::ProcessNoticeOp::stopped) {
                lf << "stopped id=" << pn.process_id << " code=" << pn.exit_code << "\n";
            } else if (pn.op == interface::ProcessNoticeOp::failed) {
                lf << "failed id=" << pn.process_id << " err=" << pn.error << "\n";
            }
        }
    }
    (void)conn.release();
#if defined(NEXUS_STUB_SLOW_END_MS)
    // Built only for core's tests: what an engine still has to do once core asked it to end, written down when it is done.
    std::this_thread::sleep_for(std::chrono::milliseconds(NEXUS_STUB_SLOW_END_MS));
    if (side == interface::Side::server && !app_root.empty()) std::ofstream(app_root + "/ended-in-order") << "yes\n";
#endif
    // Core closing the connection is the stub's normal end.
    return s.code == platform::Code::closed ? 0 : fail(options, s);
}

}  // namespace

extern "C" NEXUS_APP_EXPORT int nexus_app_run_server(void* options) {
    return run(interface::Side::server, static_cast<RunOptions*>(options));
}

extern "C" NEXUS_APP_EXPORT int nexus_app_run_window(void* options) {
    return run(interface::Side::window, static_cast<RunOptions*>(options));
}
