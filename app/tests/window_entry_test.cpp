// The window role as core starts it: nexus_app_run_window of engine/engine_entry.cpp itself, which this program compiles
// in, over a connection this test holds core's end of, with the real window module beside it. The entry is the one place
// that gives the window's engine what only this role has; each such thing is asked about here, so that a line lost there
// fails a test.
//
// What the system says of moving pictures is this program's own answer: it defines system_window_comfort, and the
// linker takes the library's (engine/window_comfort.cpp, window_comfort_mac.mm) only where none is defined.
#include "app/engine/window_comfort.h"
#include "app/runtime/abi.h"
#include "core/interface/interface.h"
#include "core/platform/platform.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>

extern "C" int nexus_app_run_window(NexusAppRunOptions* options);

namespace {

namespace ci = nexus::core::interface;
namespace cp = nexus::core::platform;

std::atomic<int> asked{0};

bool expect(bool condition, const char* what) {
    if (!condition) std::fprintf(stderr, "window entry: %s\n", what);
    return condition;
}

// The next message of `kind`; what else the window says meanwhile is passed over.
bool receive(ci::Session& session, const cp::Handle& connection, ci::MessageKind kind, const char* what) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (std::chrono::steady_clock::now() < deadline) {
        ci::Message message{};
        bool got = false;
        if (const auto st = session.poll_recv(connection, message, got); !st.ok()) return expect(false, st.what.c_str());
        if (got && message.kind == kind) return true;
        if (!got) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return expect(false, what);
}

bool frame(ci::Session& session, const cp::Handle& connection, std::uint64_t number) {
    ci::Message tick{};
    tick.kind = ci::MessageKind::frame_tick;
    tick.frame_tick = {number, 320, 200, 320.0f, 200.0f, 1.0f};
    return expect(session.send(connection, tick).ok(), "send a frame tick") &&
           receive(session, connection, ci::MessageKind::surface, "a frame is drawn");
}

}  // namespace

namespace nexus::app::engine {
WindowComfort system_window_comfort() {
    ++asked;
    return {};
}
}  // namespace nexus::app::engine

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::string state = (std::filesystem::current_path() / "state").string();
    (void)::setenv("NEXUS_REPO_ROOT", argv[1], 1);
    (void)::setenv("NEXUS_ENGINE_STATE_DIR", state.c_str(), 1);

    cp::Handle core_end, app_end;
    if (!expect(cp::local_pair(core_end, app_end).ok(), "a connection")) return 1;
    NexusAppRunOptions options{};
    options.struct_size = sizeof(options);
    options.abi_version = NEXUS_APP_ABI_VERSION;
    options.connection_handle = app_end.get();
    std::thread window([&] {
        (void)nexus_app_run_window(&options);
        app_end.reset();
    });

    ci::Session session(ci::Role::core);
    ci::Hello hello{};
    const bool passed = expect(session.accept_hello(core_end, hello).ok(), "the window's hello") &&
                        receive(session, core_end, ci::MessageKind::ready, "the window is ready") &&
                        frame(session, core_end, 1) &&
                        expect(asked.load() >= 1, "the window's entry gives its engine the system's word on moving pictures "
                                                  "(Reduce Motion, saving power), and it is asked");
    core_end.reset();
    window.join();
    if (!passed && options.error_buf[0] != '\0') std::fprintf(stderr, "window entry: %s\n", options.error_buf);
    if (passed) std::puts("window entry: passed");
    return passed ? 0 : 1;
}
