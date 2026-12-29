#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "boot/boot.h"
#include "held/held.h"
#include "rescue/rescue.h"
#include "rescue/terminal.h"
#include "supervisor/daemon.h"
#include "supervisor/peer.h"
#include "supervisor/supervisor.h"

namespace {
using namespace nexus::core;

struct NexusAppRunOptsRaw {
    std::uint32_t struct_size = sizeof(NexusAppRunOptsRaw);
    std::uint32_t abi_version = 1u;
    std::intptr_t connection_handle = 0;
    std::uint32_t flags = 0;
    std::uint32_t expected_held = 0;
    std::uint64_t heartbeat_timeout_ms = 0;
    char error_buf[512]{};
};

void set_env_var(const char* k, const std::string& v) {
#if defined(_WIN32)
    (void)_putenv_s(k, v.c_str());
#else
    (void)::setenv(k, v.c_str(), 1);
#endif
}

// `core app server|window ROOT BUILD_ID`: one side of an application, the child of `core run`. Its standard input is
// its connection to core; it says IFACE on its standard output, then the application speaks the interface.
int run_app_host(int argc, char** argv) {
    const char* role = argv[2];
    const std::string root = argv[3], build_id = argv[4];
    const bool server = std::strcmp(role, "server") == 0;
    if (!server && std::strcmp(role, "window") != 0) {
        std::fprintf(stderr, "nexus core app: role must be server or window\n");
        return 2;
    }
    supervisor::FileRecordStore store(root);
    if (auto s = store.verify_placed_package(build_id, supervisor::default_verifier()); !s.ok()) {
        std::fprintf(stderr, "nexus core app: verification failed (%s)\n", s.what.c_str());
        return 1;
    }
    const std::string app_dir = store.app_dir(build_id);
    const std::string lib_path = app_dir + "/" + supervisor::application_library_name();
    platform::DynamicLibrary lib;
    if (auto s = platform::DynamicLibrary::open(lib_path, lib); !s.ok()) {
        std::fprintf(stderr, "nexus core app: %s\n", s.what.c_str());
        return 1;
    }
    void* sym = nullptr;
    if (auto s = lib.symbol(server ? "nexus_app_run_server" : "nexus_app_run_window", sym); !s.ok()) {
        std::fprintf(stderr, "nexus core app: not an interface application (%s)\n", s.what.c_str());
        return 1;
    }
    set_env_var("NEXUS_APP_ROOT", root);
    set_env_var("NEXUS_APP_DIR", app_dir);
    set_env_var("NEXUS_APP_BUILD_ID", build_id);
    NexusAppRunOptsRaw opts{};
    opts.connection_handle = static_cast<std::intptr_t>(platform::standard_handle(0));
    for (int i = 5; i < argc; ++i) {
        if (std::strcmp(argv[i], "--expect-handover") == 0) {
            opts.flags |= 1u;
        }
    }
    if (std::fputs("IFACE\n", stdout) == EOF || std::fflush(stdout) == EOF) return 1;
    using AbiFn = int (*)(NexusAppRunOptsRaw*);
    AbiFn fn = nullptr;
    static_assert(sizeof fn == sizeof sym, "fn ptr");
    std::memcpy(&fn, &sym, sizeof fn);
    const int rc = fn(&opts);
    if (rc != 0 && opts.error_buf[0] != '\0') {
        std::fprintf(stderr, "nexus core app %s: %s\n", role, opts.error_buf);
    }
    if (rc == interface::kOpenRefusedExit) {
        std::string why = opts.error_buf[0] != '\0' ? opts.error_buf : "it did not say why";
        for (char& c : why) if (c == '\n' || c == '\r') c = ' ';
        std::fprintf(stdout, "REFUSED %s\n", why.c_str());
        std::fflush(stdout);
    }
    // A detached paste reader may still be in this library after the window returns.
    lib.keep_loaded();
    return rc;
}

// A fault of the core itself (no root, a second daemon on the root, no display at all) ends it with 1; anything an
// application or the record does never does: it shows rescue and stays up (daemon.h).
int core_fault(const platform::Status& s) {
    std::fprintf(stderr, "nexus core run: %s\n", s.what.c_str());
    return 1;
}

int run_daemon(int argc, char** argv) {
    const std::string root = argv[2], id = argv[3];
    std::string hl_env;
    bool headless = platform::environment_value("NEXUS_CORE_HEADLESS", hl_env) && hl_env == "1";
    bool once = false;
    for (int i = 4; i < argc; ++i) {
        if (std::strcmp(argv[i], "--headless") == 0) {
            headless = true;
        } else if (std::strcmp(argv[i], "--once") == 0) {
            once = true;
        } else {
            std::fprintf(stderr, "nexus core run: unknown option '%s'\n", argv[i]);
            return 2;
        }
    }
    if (auto s = platform::durable_make_directory(root); !s.ok()) {
        return core_fault(s);
    }
    platform::Lock sup_lock;
    if (auto ls = supervisor::acquire_supervisor_lock(root, sup_lock, 500); !ls.ok()) {
        return core_fault(ls);
    }
    supervisor::FileRecordStore store(root);
    if (auto s = store.init_survival(); !s.ok()) {
        std::fprintf(stderr, "nexus core run: survival storage: %s\n", s.what.c_str());
    }
    supervisor::RecordHeldTable held_table(root);
    held::Manager held_mgr;
    if (auto s = held_mgr.open(&held_table); !s.ok()) {
        std::fprintf(stderr, "nexus core run: held processes: %s\n", s.what.c_str());
    }
    rescue::DisplayRuntime runtime;
    window::WindowOptions wopts{};
    wopts.headless = headless;
    wopts.rescue_width_px = 640;
    wopts.rescue_height_px = 400;
    if (auto s = runtime.open(wopts, 3); !s.ok()) {
        if (headless) {
            return core_fault(s);
        }
        // No window on this machine: the core runs headless, still reachable over its control channel and ssh.
        std::fprintf(stderr, "nexus core run: no window (%s); running headless\n", s.what.c_str());
        wopts.headless = headless = true;
        if (auto hs = runtime.open(wopts, 3); !hs.ok()) {
            return core_fault(hs);
        }
    }
    // The root's config (record/record.h, Config): a bad one is reported and the defaults run.
    record::Config config;
    if (auto s = record::load_config(root, config); !s.ok()) {
        std::fprintf(stderr, "nexus core run: config: %s; using the defaults\n", s.what.c_str());
        config = record::Config{};
    }
    supervisor::ManagerHeldHost held_host(held_mgr);
    supervisor::ProcessPeer peer(root, runtime.presenter(), boot::system_clock(),
                                 std::max<std::int64_t>(50, config.heartbeat_timeout_ms / 5));
    peer.set_held(held_mgr, held_host);
    held_host.set_pair_lender([&](supervisor::PairId pair, held::HeldId id) { return peer.lend_held_to(pair, id); });
    supervisor::Options sopts{};
    sopts.headless = headless;
    sopts.probation_ms = config.probation_ms;
    sopts.heartbeat_timeout_ms = config.heartbeat_timeout_ms;
    // The peer beats every side, so an idle last_good that hangs is noticed too.
    sopts.monitor_idle_heartbeats = true;
    supervisor::Supervisor sup(root, store, held_host, peer, boot::system_clock(), sopts);
    supervisor::DaemonOptions dopts;
    dopts.root = root;
    dopts.core_id = id;
    rescue::ShellTerminal shell(root, id);
    supervisor::Daemon daemon(dopts, sup, peer, runtime, boot::system_clock(), stderr, nullptr, &shell);
    daemon.start();
    supervisor::ControlChannel control;
    if (auto s = control.open(root); !s.ok()) {
        std::fprintf(stderr, "nexus core run: no control channel (%s); recovery writes require stopping the daemon\n", s.what.c_str());
    }
    const platform::native_handle in_raw = platform::standard_handle(0);
    const bool has_lifeline = platform::is_lifeline_handle(in_raw);
    platform::Handle lifeline(has_lifeline ? in_raw : platform::invalid_handle);
    for (;;) {
        // The launcher's end of the lifeline closing is the one way out: the launcher is gone.
        if (has_lifeline) {
            char ch = 0;
            std::size_t got = 0;
            const auto rs = platform::read_some_timeout(lifeline, &ch, 1, 16, got);
            if ((rs.ok() && got == 0) || rs.code == platform::Code::closed) {
                break;
            }
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
        daemon.step();
        control.serve(daemon);
        if (once && daemon.marked()) {
            break;
        }
    }
    (void)lifeline.release();
    peer.end_all();
    runtime.close();
    (void)held_mgr.shutdown();
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
#if !defined(_WIN32)
    // A dead reader of the status or diagnostic pipe must not end the supervisor.
    // Process::spawn restores default signal dispositions in children before exec.
    if (std::signal(SIGPIPE, SIG_IGN) == SIG_ERR) return 1;
#endif
    if (argc >= 4 && std::strcmp(argv[1], "run") == 0) return run_daemon(argc, argv);
    if (argc >= 5 && std::strcmp(argv[1], "app") == 0) return run_app_host(argc, argv);
    return nexus::core::supervisor::cli_main(argc, argv);
}
