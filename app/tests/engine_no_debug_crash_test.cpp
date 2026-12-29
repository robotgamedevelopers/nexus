// Regression test for drivers.md H11:
// Sending a `nexus.debug.crash` channel message to production `nexus-engine server` or
// `nexus-engine window` MUST NOT kill the process (std::_Exit(137)) — both handlers must
// stay alive and keep serving subsequent channel traffic.
#include "interface/interface.h"
#include "platform/platform.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace cp = nexus::core::platform;
namespace ci = nexus::core::interface;
namespace fs = std::filesystem;

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        if (!(cond)) {                                                                      \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
            std::exit(1);                                                                   \
        }                                                                                   \
    } while (0)

namespace {

void check_side_survives_debug_crash(const std::string& mode, ci::Side side, const fs::path& state_dir) {
    cp::Handle core_conn, child_conn;
    CHECK(cp::local_pair(core_conn, child_conn).ok());

    cp::SpawnOptions sopts;
    sopts.argv = {
        NEXUS_NDC_ENGINE_BIN,
        mode,
        "--connection-fd",
        "3",
        "--state-dir",
        state_dir.string(),
    };
    sopts.inherit_environment = false;
    sopts.environment = {
        "PATH=/usr/local/bin:/usr/bin:/bin",
        "NEXUS_ENGINE_STATE_DIR=" + state_dir.string(),
        "NEXUS_SILENT=1",  // no test plays a sound
    };
    sopts.handles = {
        {1, 1},
        {2, 2},
        {3, child_conn.get()},
    };

    cp::Process proc;
    CHECK(cp::Process::spawn(sopts, proc).ok());
    child_conn.reset();

    ci::Session sess(ci::Role::core);
    ci::Hello hello{};
    CHECK(sess.accept_hello(core_conn, hello).ok());
    CHECK(hello.side == side);

    ci::Message rmsg{};
    do {  // the server says that it opens its store before it is ready
        CHECK(sess.recv(core_conn, rmsg).ok());
    } while (rmsg.kind == ci::MessageKind::channel && rmsg.channel.name == ci::kOpeningChannel);
    CHECK(rmsg.kind == ci::MessageKind::ready);

    // Only the window initiates sync, and its end of the server's terminals. Consume its two hellos before testing echo.
    if (side == ci::Side::window) {
        for (const char* channel : {"app.pair.sync.state", "app.pair.sync.term"}) {
            ci::Message sync_hello{};
            CHECK(sess.recv(core_conn, sync_hello).ok());
            CHECK(sync_hello.kind == ci::MessageKind::channel);
            CHECK(sync_hello.channel.name == channel);
            CHECK(!sync_hello.channel.payload.empty());
        }
    }

    // Send the removed `nexus.debug.crash` channel message!
    {
        ci::Message crash_msg;
        crash_msg.kind = ci::MessageKind::channel;
        crash_msg.channel.op = ci::ChannelOp::data;
        crash_msg.channel.id = 99;
        crash_msg.channel.name = "nexus.debug.crash";
        CHECK(sess.send(core_conn, crash_msg).ok());
    }

    // Engine MUST NOT have exited; sending an `echo` channel message right after must get a live reply!
    {
        ci::Message echo_msg;
        echo_msg.kind = ci::MessageKind::channel;
        echo_msg.channel.op = ci::ChannelOp::data;
        echo_msg.channel.id = 100;
        echo_msg.channel.name = "echo";
        const std::string ping = "still-alive-" + mode;
        echo_msg.channel.payload.assign(ping.begin(), ping.end());
        CHECK(sess.send(core_conn, echo_msg).ok());

        ci::Message reply{};
        // The server's greeting on the channel for secrets and sign-ins may come first (app/signin/private_link.h).
        auto rst = sess.recv(core_conn, reply);
        while (rst.ok() && reply.kind == ci::MessageKind::channel && reply.channel.name == "app.pair.sync.private") {
            rst = sess.recv(core_conn, reply);
        }
        if (!rst.ok()) {
            cp::ExitStatus es{};
            (void)proc.wait(es);
            std::fprintf(stderr, "%s died after nexus.debug.crash (recv=%s, exit_code=%d, signaled=%d)\n",
                         mode.c_str(), rst.what.c_str(), es.code, es.signaled ? 1 : 0);
            std::exit(1);
        }
        CHECK(reply.kind == ci::MessageKind::channel);
        CHECK(reply.channel.name == "echo");
        const std::string got(reinterpret_cast<const char*>(reply.channel.payload.data()),
                              reply.channel.payload.size());
        CHECK(got == ping);
    }

    bool ended = false;
    cp::ExitStatus es{};
    CHECK(proc.poll(ended, es).ok());
    CHECK(!ended);

    core_conn.reset();
    (void)proc.kill_group();
    (void)proc.wait(es);
    std::printf("[PASS] nexus-engine %s survived nexus.debug.crash\n", mode.c_str());
}

}  // namespace

int main() {
#if !defined(_WIN32)
    const unsigned long pid = static_cast<unsigned long>(::getpid());
#else
    const unsigned long pid = 0;
#endif
    const fs::path root = fs::temp_directory_path() / ("nexus_no_debug_crash_" + std::to_string(pid));
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "server_state", ec);
    fs::create_directories(root / "window_state", ec);

    check_side_survives_debug_crash("server", ci::Side::server, root / "server_state");
    check_side_survives_debug_crash("window", ci::Side::window, root / "window_state");

    fs::remove_all(root, ec);
    std::printf("[PASS] app_engine_no_debug_crash_test\n");
    return 0;
}
