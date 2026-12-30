// Deterministic unit tests for WalledProcessRunner (Row 1.4 PR A2).
// Uses manual AsyncJobCoordinator + fake WalledProcessBackend + fake clock:
// ZERO real OS processes, ZERO real clocks, ZERO sockets, ZERO sleeps.
#include "app/engine/walled_runner.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <cerrno>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace nexus::app;
using namespace nexus::app::engine;
using nexus::core::platform::Code;
using nexus::core::platform::Status;

namespace {

#define CHECK_TRUE(cond)                                                                          \
    do {                                                                                          \
        if (!(cond)) {                                                                            \
            std::fprintf(stderr, "CHECK_TRUE failed at %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            std::abort();                                                                         \
        }                                                                                         \
    } while (0)

struct ScopedTempDir {
    fs::path path;
    ScopedTempDir() {
        static std::atomic<std::uint64_t> seq{0};
        const auto n = seq.fetch_add(1) + 1;
        path = fs::temp_directory_path() /
               ("nx_walled_unit_" + std::to_string(nexus::core::platform::current_process_id()) + "_" +
                std::to_string(n));
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
#if !defined(_WIN32)
        (void)::chmod(path.c_str(), 0700);
#endif
    }
    ~ScopedTempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

class FakeSeatWallBuilder final : public SeatWallBuilder {
public:
    mutable int calls = 0;
    mutable SeatWallRequest last_req;
    mutable int next_preserve_fd_to_append = -1;
    std::vector<std::string> siblings;
    mutable int sibling_asks = 0;

    std::vector<std::string> sibling_homes_of(std::string_view) const override {
        ++sibling_asks;
        return siblings;
    }

    std::vector<std::string> written;
    mutable int written_asks = 0;
    std::vector<std::string> written_dirs_of(std::string_view) const override {
        ++written_asks;
        return written;
    }

    Status wrap_seat_argv(const SeatWallRequest& req,
                          std::vector<std::string>& argv,
                          std::vector<std::string>& environment,
                          std::vector<int>& preserve_fds) const override {
        ++calls;
        last_req = req;
        if (next_preserve_fd_to_append >= 3) {
            preserve_fds.push_back(next_preserve_fd_to_append);
            next_preserve_fd_to_append = -1;
        }
        std::vector<std::string> wrapped = {"/usr/bin/fake-wall", "--seat", req.seat_name, "--"};
        for (const std::string& a : argv) wrapped.push_back(a);
        argv = std::move(wrapped);
        environment.push_back("TMPDIR=/fake/tmp/" + req.seat_name);
        return Status{};
    }
};

class FakeProcessBackend final : public WalledProcessBackend {
public:
    struct Script {
        int exit_code = 0;
        bool signaled = false;
        bool hold_until_cancelled = false;
        std::vector<std::pair<WalledStreamKind, std::string>> chunks;
    };

    Script next_script;
    int execute_calls = 0;
    std::uint64_t last_deadline_ms = 0;
    int live_cancel_fires = 0;
    WalledPreparedSpawn last_prepared;
    std::map<std::string, std::string> last_injected_secret_Snapshot;
    bool secrets_cleared_right_after_spawn = false;
    int check_fd_closed_during_run = -1;
    bool preserve_fd_closed_during_run = false;

    Status execute(const WalledPreparedSpawn& prepared,
                   const std::vector<std::pair<std::string, vault::SecretBytes>>& injected_secrets,
                   std::uint64_t deadline_ms,
                   const std::atomic<bool>& cancel_requested,
                   const WalledBackendCallbacks& callbacks,
                   WalledBackendOutcome& out) override {
        last_deadline_ms = deadline_ms;
        ++execute_calls;
        last_prepared = prepared;
        last_injected_secret_Snapshot.clear();
        for (const auto& [k, v] : injected_secrets) {
            last_injected_secret_Snapshot[k] = std::string(v.view_utf8());
        }
        // Simulate Process::spawn returning: notify on_spawned BEFORE emitting output or waiting!
        if (callbacks.on_spawned) callbacks.on_spawned();
        secrets_cleared_right_after_spawn = injected_secrets.empty();
#if !defined(_WIN32)
        if (check_fd_closed_during_run >= 3) {
            preserve_fd_closed_during_run = (::fcntl(check_fd_closed_during_run, F_GETFD) == -1 && errno == EBADF);
            check_fd_closed_during_run = -1;
        }
#endif

        bool killed = false;
        if (callbacks.register_live_cancel) {
            if (!callbacks.register_live_cancel([this, &killed]() {
                    ++live_cancel_fires;
                    killed = true;
                })) {
                ++live_cancel_fires;
                killed = true;
            }
        }

        out.launched = true;
        for (const auto& [kind, bytes] : next_script.chunks) {
            if (callbacks.on_raw_chunk) callbacks.on_raw_chunk(kind, bytes);
        }

        if (killed || cancel_requested.load() || next_script.hold_until_cancelled) {
            out.cancelled = true;
            out.signaled = true;
            out.exit_code = 9;
        } else {
            out.signaled = next_script.signaled;
            out.exit_code = next_script.exit_code;
        }
        if (callbacks.clear_live_cancel) callbacks.clear_live_cancel();
        return Status{};
    }
};

void write_regular_file(const fs::path& p, const std::string& content, int mode_octal) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    {
        std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
        ofs << content;
    }
#if !defined(_WIN32)
    (void)::chmod(p.c_str(), static_cast<mode_t>(mode_octal));
#else
    (void)mode_octal;
#endif
}

// Names `secrets` on `req` and fetches their values only when the run starts; `fetches` counts the fetches.
void name_secrets(WalledRunRequest& req, std::vector<std::pair<std::string, std::string>> secrets,
                  int* fetches = nullptr) {
    for (const auto& [name, value] : secrets) req.secret_names.push_back(name);
    req.fetch_secrets = [secrets = std::move(secrets),
                         fetches](std::vector<std::pair<std::string, vault::SecretBytes>>& out) -> Status {
        if (fetches != nullptr) ++*fetches;
        for (const auto& [name, value] : secrets) out.push_back({name, vault::SecretBytes(std::string_view(value))});
        return Status{};
    };
}

void test_seat_workspace_confinement_and_modes() {
    ScopedTempDir tmp;
    const fs::path state_dir = tmp.path / "state";
    const fs::path home_emma = tmp.path / "home_emma";
    const fs::path docs_emma = home_emma / "Documents";
    const fs::path ssh_emma = home_emma / ".ssh";
    const fs::path core_emma = home_emma / ".nexus" / "core";
    const fs::path work_emma = state_dir / "work" / "emma";
    const fs::path work_emma_sub = work_emma / "subdir";
    const fs::path work_emma_keepout = work_emma / "keep_out_dir";
    const fs::path mem_emma = state_dir / "ais" / "emma" / "memory";
    const fs::path shared_ro = tmp.path / "shared_ro";
    const fs::path work_other = state_dir / "work" / "other_ai";
    const fs::path work_rowan = state_dir / "work" / "rowan";

    for (const fs::path& d : {docs_emma, ssh_emma, core_emma, work_emma_sub, work_emma_keepout,
                              mem_emma, shared_ro, work_other, work_rowan}) {
        std::error_code ec;
        fs::create_directories(d, ec);
    }

    AsyncJobCoordinator coord(/*manual_executor=*/true);
    const AsyncConnectionTag conn = coord.open_connection(1);

    FakeSeatWallBuilder wall_builder;
    auto backend = std::make_shared<FakeProcessBackend>();
    std::uint64_t fake_now = 1000;

    WalledRunnerConfig cfg;
    cfg.state_dir = state_dir.string();
    cfg.wall_builder = &wall_builder;
    cfg.backend = backend;
    cfg.clock_ms = [&]() { return fake_now; };
    const fs::path work_emma_deny_write = work_emma / "readonly_sub";
    {
        std::error_code ec;
        fs::create_directories(work_emma_deny_write, ec);
    }
    const fs::path ivy_home = shared_ro.parent_path() / "ivy-home";
    fs::create_directories(ivy_home);
    cfg.seat_lookup = [&](std::string_view caller, AsyncConnectionTag tag) -> std::optional<WalledSeatConfig> {
        if (caller == "emma") {
            if (tag.connection_id == 999) return std::nullopt; // unbound multi-session simulation
            WalledSeatConfig sc;
            sc.seat_name = "emma";
            sc.session_id = "sess-conn-" + std::to_string(tag.connection_id);
            sc.is_admin = false;
            sc.account_home = home_emma.string();
            sc.rw_roots = {work_emma.string(), mem_emma.string()};
            sc.ro_roots = {shared_ro.string()};
            sc.keep_out = {work_emma_keepout.string()};
            sc.deny_write = {work_emma_deny_write.string()};
            sc.net_tcp = {"443", "8443"};
            return sc;
        }
        if (caller == "rowan") {
            WalledSeatConfig sc;
            sc.seat_name = "rowan";
            sc.session_id = "sess-rowan";
            sc.is_admin = true;
            sc.rw_roots = {work_rowan.string()};
            return sc;
        }
        if (caller == "ivy") {  // her work directory is in a kept-out place
            WalledSeatConfig sc;
            sc.seat_name = "ivy";
            sc.session_id = "sess-ivy";
            sc.rw_roots = {ivy_home.string()};
            sc.keep_out = {shared_ro.parent_path().string()};
            return sc;
        }
        return std::nullopt;
    };

    WalledProcessRunner runner(coord, cfg);

    // 1. Valid non-admin SeatWorkspace run uses SeatWallBuilder.
    {
        backend->next_script = {};
        backend->next_script.chunks = {{WalledStreamKind::Stdout, "hello walled\n"}};
        WalledRunRequest req;
        req.caller_ai = "emma";
        req.conn = conn;
        req.tool_name = "project_shell";
        req.mode = WalledRunMode::SeatWorkspace;
        req.argv = {"/bin/echo", "hello"};

        std::optional<WalledRunResult> got;
        Status st = runner.submit(std::move(req), [&](WalledRunResult r) { got = std::move(r); });
        CHECK_TRUE(st.ok());
        CHECK_TRUE(wall_builder.calls == 1);  // checked at submit, its plan released at once
        CHECK_TRUE(wall_builder.last_req.seat_name == "emma");
#if !defined(_WIN32)
        // Runs start on many workers at once: none of them writes the one answer getpwuid gives a whole process.
        const uid_t another = ::geteuid() == 0 ? 1 : 0;
        const struct passwd* asked = ::getpwuid(another);
        CHECK_TRUE(asked != nullptr && asked->pw_uid == another);
#endif
        CHECK_TRUE(coord.run_next_manual_work());
#if !defined(_WIN32)
        CHECK_TRUE(asked != nullptr && asked->pw_uid == another);
#endif
        CHECK_TRUE(wall_builder.calls == 2);  // built again when the run started
        CHECK_TRUE(coord.drain_completions() == 1);
        CHECK_TRUE(got.has_value() && got->ok && got->stdout_text == "hello walled\n");
        CHECK_TRUE(!backend->last_prepared.unwalled);
        CHECK_TRUE(backend->last_prepared.argv[0] == "/usr/bin/fake-wall");
    }

#if !defined(_WIN32)
    // 1b. Parent wall-plan preserve_fd is closed immediately at spawn (while child is still streaming).
    {
        int pfds[2] = {-1, -1};
        CHECK_TRUE(::pipe(pfds) == 0);
        ::close(pfds[0]);
        CHECK_TRUE(pfds[1] >= 3);
        backend->check_fd_closed_during_run = pfds[1];
        backend->preserve_fd_closed_during_run = false;

        WalledRunRequest req;
        req.caller_ai = "emma";
        req.conn = conn;
        req.tool_name = "project_shell";
        req.mode = WalledRunMode::SeatWorkspace;
        req.argv = {"/bin/echo", "fd-release"};

        std::optional<WalledRunResult> got;
        CHECK_TRUE(runner.submit(std::move(req), [&](WalledRunResult r) { got = std::move(r); }).ok());
        // The plan built when the run starts carries the descriptor.
        wall_builder.next_preserve_fd_to_append = pfds[1];
        CHECK_TRUE(coord.run_next_manual_work());
        CHECK_TRUE(backend->preserve_fd_closed_during_run);
        CHECK_TRUE(coord.drain_completions() == 1);
        CHECK_TRUE(got.has_value() && got->ok);
    }
#endif

    // 2. Valid narrowing inside rw_roots succeeds.
    {
        WalledRunRequest req;
        req.caller_ai = "emma";
        req.conn = conn;
        req.tool_name = "project_shell";
        req.mode = WalledRunMode::SeatWorkspace;
        req.argv = {"/bin/echo", "narrow"};
        req.working_directory = work_emma_sub.string();
        req.narrow_rw_paths = {work_emma_sub.string()};

        std::optional<WalledRunResult> got;
        Status st = runner.submit(std::move(req), [&](WalledRunResult r) { got = std::move(r); });
        CHECK_TRUE(st.ok());
        CHECK_TRUE(wall_builder.last_req.rw_paths.size() == 1);
        // Item 1: keep_out, deny_write, and account_home are preserved even when rw_paths narrowed; default net_tcp is empty!
        CHECK_TRUE(wall_builder.last_req.keep_out == std::vector<std::string>{work_emma_keepout.string()});
        CHECK_TRUE(wall_builder.last_req.deny_write == std::vector<std::string>{work_emma_deny_write.string()});
        CHECK_TRUE(wall_builder.last_req.account_home == home_emma.string());
        CHECK_TRUE(wall_builder.last_req.net_tcp.empty());
        CHECK_TRUE(coord.run_next_manual_work());
        CHECK_TRUE(coord.drain_completions() == 1);
        CHECK_TRUE(got.has_value() && got->ok);

        // Narrowing rw_paths into deny_write is REFUSED; inherit_session_net_tcp=true inherits session net_tcp ports only;
        // session_id on AsyncJobCoordinator comes strictly from server-side connection lookup!
        WalledRunRequest dw_req;
        dw_req.caller_ai = "emma";
        dw_req.conn = conn;
        dw_req.mode = WalledRunMode::SeatWorkspace;
        dw_req.argv = {"/bin/echo", "bad-dw"};
        dw_req.narrow_rw_paths = {work_emma_deny_write.string()};
        CHECK_TRUE(!runner.submit(std::move(dw_req), [](WalledRunResult) {}).ok());

        WalledRunRequest net_req;
        net_req.caller_ai = "emma";
        net_req.conn = conn;
        net_req.mode = WalledRunMode::SeatWorkspace;
        net_req.argv = {"/bin/echo", "net"};
        net_req.inherit_session_net_tcp = true;
        net_req.untrusted_env = {"TERM=xterm-256color"};
        std::uint64_t net_jid = 0;
        CHECK_TRUE(runner.submit(std::move(net_req), [](WalledRunResult) {}, &net_jid).ok());
        CHECK_TRUE((wall_builder.last_req.net_tcp == std::vector<std::string>{"443", "8443"}));
        const auto net_snap = coord.snapshot_job(net_jid);
        CHECK_TRUE(net_snap.has_value() && net_snap->session_id == "sess-conn-1");
        CHECK_TRUE(coord.run_next_manual_work());
        (void)coord.drain_completions();

        // Unbound multi-tab connection (id 999) is REFUSED!
        const AsyncConnectionTag unbound_conn = coord.open_connection(999);
        WalledRunRequest unbound_req;
        unbound_req.caller_ai = "emma";
        unbound_req.conn = unbound_conn;
        unbound_req.mode = WalledRunMode::SeatWorkspace;
        unbound_req.argv = {"/bin/echo", "x"};
        CHECK_TRUE(!runner.submit(std::move(unbound_req), [](WalledRunResult) {}).ok());

        // Disallowed untrusted_env keys (PATH, PYTHONPATH, GIT_CONFIG_GLOBAL, NODE_OPTIONS) are REFUSED even in SeatWorkspace!
        for (const char* bad_env : {"PATH=/evil", "HOME=/evil", "PYTHONPATH=/evil", "GIT_CONFIG_GLOBAL=/evil", "NODE_OPTIONS=--require=/evil"}) {
            WalledRunRequest ereq;
            ereq.caller_ai = "emma";
            ereq.conn = conn;
            ereq.mode = WalledRunMode::SeatWorkspace;
            ereq.argv = {"/bin/echo", "x"};
            ereq.untrusted_env = {bad_env};
            CHECK_TRUE(!runner.submit(std::move(ereq), [](WalledRunResult) {}).ok());
        }
    }

    // 2b. A kept-out place that holds the seat's own directory is a mistake in ais.json: none of its runs starts.
    {
        const auto run = [&] {
            WalledRunRequest r;
            r.caller_ai = "ivy";
            r.conn = conn;
            r.mode = WalledRunMode::SeatWorkspace;
            r.argv = {"/bin/echo", "home"};
            return runner.submit(std::move(r), [](WalledRunResult) {});
        };
        const int calls = wall_builder.calls;
        const auto own = run();
        CHECK_TRUE(!own.ok() && own.what.find("The AI does not start: limit_keeps_out") == 0);
        CHECK_TRUE(own.what.find(ivy_home.string()) != std::string::npos);
        CHECK_TRUE(wall_builder.calls == calls);
    }

    // 3. Widening attempts (~/Documents, sibling seat work dir, ~/.ssh, ~/.nexus/core, keep_out) are ALL REFUSED!
    for (const fs::path& forbidden : {docs_emma, work_other, ssh_emma, core_emma, work_emma_keepout, state_dir / "vault"}) {
        WalledRunRequest req_cwd;
        req_cwd.caller_ai = "emma";
        req_cwd.conn = conn;
        req_cwd.mode = WalledRunMode::SeatWorkspace;
        req_cwd.argv = {"/bin/echo", "escape"};
        req_cwd.working_directory = forbidden.string();
        CHECK_TRUE(!runner.submit(std::move(req_cwd), [](WalledRunResult) {}).ok());

        WalledRunRequest req_rw;
        req_rw.caller_ai = "emma";
        req_rw.conn = conn;
        req_rw.mode = WalledRunMode::SeatWorkspace;
        req_rw.argv = {"/bin/echo", "escape"};
        req_rw.narrow_rw_paths = {forbidden.string()};
        CHECK_TRUE(!runner.submit(std::move(req_rw), [](WalledRunResult) {}).ok());
    }

#if !defined(_WIN32)
    // 4. Symlink inside workspace escaping to ~/Documents (both leaf and intermediate) is REFUSED!
    {
        const fs::path evil_link = work_emma / "evil_docs";
        std::error_code ec;
        fs::create_directories(docs_emma / "nested", ec);
        CHECK_TRUE(::symlink(docs_emma.c_str(), evil_link.c_str()) == 0);

        WalledRunRequest req_leaf;
        req_leaf.caller_ai = "emma";
        req_leaf.conn = conn;
        req_leaf.mode = WalledRunMode::SeatWorkspace;
        req_leaf.argv = {"/bin/echo", "sym"};
        req_leaf.working_directory = evil_link.string();
        CHECK_TRUE(!runner.submit(std::move(req_leaf), [](WalledRunResult) {}).ok());

        WalledRunRequest req_nested;
        req_nested.caller_ai = "emma";
        req_nested.conn = conn;
        req_nested.mode = WalledRunMode::SeatWorkspace;
        req_nested.argv = {"/bin/echo", "sym"};
        req_nested.working_directory = (evil_link / "nested").string();
        CHECK_TRUE(!runner.submit(std::move(req_nested), [](WalledRunResult) {}).ok());
    }
#endif

    // 5. Unknown seat, "server" seat, and non-admin AdminUnwalled are REFUSED!
    {
        WalledRunRequest unk;
        unk.caller_ai = "ghost";
        unk.conn = conn;
        unk.argv = {"/bin/echo", "x"};
        CHECK_TRUE(!runner.submit(std::move(unk), [](WalledRunResult) {}).ok());

        WalledRunRequest srv;
        srv.caller_ai = "server";
        srv.conn = conn;
        srv.argv = {"/bin/echo", "x"};
        CHECK_TRUE(!runner.submit(std::move(srv), [](WalledRunResult) {}).ok());

        WalledRunRequest non_admin_unwalled;
        non_admin_unwalled.caller_ai = "emma";
        non_admin_unwalled.conn = conn;
        non_admin_unwalled.mode = WalledRunMode::AdminUnwalled;
        non_admin_unwalled.argv = {"/bin/echo", "x"};
        CHECK_TRUE(!runner.submit(std::move(non_admin_unwalled), [](WalledRunResult) {}).ok());
    }

    // 6. Missing wall_builder fails closed for non-admin SeatWorkspace.
    {
        WalledRunnerConfig no_wall_cfg = cfg;
        no_wall_cfg.wall_builder = nullptr;
        WalledProcessRunner no_wall_runner(coord, no_wall_cfg);
        WalledRunRequest req;
        req.caller_ai = "emma";
        req.conn = conn;
        req.mode = WalledRunMode::SeatWorkspace;
        req.argv = {"/bin/echo", "x"};
        CHECK_TRUE(!no_wall_runner.submit(std::move(req), [](WalledRunResult) {}).ok());
    }

    // 7. Admin seat runs unwalled in both SeatWorkspace and AdminUnwalled modes.
    for (WalledRunMode m : {WalledRunMode::SeatWorkspace, WalledRunMode::AdminUnwalled}) {
        const int prev_wall_calls = wall_builder.calls;
        WalledRunRequest req;
        req.caller_ai = "rowan";
        req.conn = conn;
        req.mode = m;
        req.argv = {work_rowan.string() + "/tool", "--ok"};
        std::optional<WalledRunResult> got;
        CHECK_TRUE(runner.submit(std::move(req), [&](WalledRunResult r) { got = std::move(r); }).ok());
        CHECK_TRUE(wall_builder.calls == prev_wall_calls);
        CHECK_TRUE(coord.run_next_manual_work());
        CHECK_TRUE(coord.drain_completions() == 1);
        CHECK_TRUE(got.has_value() && got->ok && backend->last_prepared.unwalled);
    }
}

void test_pinned_helper_trust() {
    ScopedTempDir tmp;
    const fs::path bin_dir = tmp.path / "pinned_bin";
    std::error_code ec;
    fs::create_directories(bin_dir, ec);
#if !defined(_WIN32)
    CHECK_TRUE(::chmod(bin_dir.c_str(), 0755) == 0);
#endif
    const fs::path good_helper = bin_dir / "nova-cairn";
    write_regular_file(good_helper, "#!/bin/sh\nexit 0\n", 0755);

    AsyncJobCoordinator coord(/*manual_executor=*/true);
    const AsyncConnectionTag conn = coord.open_connection(2);
    auto backend = std::make_shared<FakeProcessBackend>();

    const fs::path work_emma = tmp.path / "state" / "work" / "emma";
    const fs::path work_rowan = tmp.path / "state" / "work" / "rowan";
    fs::create_directories(work_emma, ec);
    fs::create_directories(work_rowan, ec);
    FakeSeatWallBuilder wall_builder;

    WalledRunnerConfig cfg;
    cfg.state_dir = (tmp.path / "state").string();
    cfg.pinned_helper_dir = bin_dir.string();
    cfg.wall_builder = &wall_builder;
    cfg.backend = backend;
    cfg.seat_lookup = [&](std::string_view caller, AsyncConnectionTag) -> std::optional<WalledSeatConfig> {
        if (caller == "emma") {
            WalledSeatConfig sc;
            sc.seat_name = "emma";
            sc.session_id = "sess-pht-emma";
            sc.is_admin = false;
            sc.rw_roots = {work_emma.string()};
            return sc;
        }
        if (caller == "rowan") {
            WalledSeatConfig sc;
            sc.seat_name = "rowan";
            sc.session_id = "sess-pht-rowan";
            sc.is_admin = true;
            sc.rw_roots = {work_rowan.string()};
            return sc;
        }
        return std::nullopt;
    };
    WalledProcessRunner runner(coord, cfg);

    // 1. Non-admin PinnedHelper runs INSIDE caller seat wall with resolved_helper_dir added to ro_paths;
    //    admin PinnedHelper runs unwalled; unknown seat & untrusted_env are REFUSED!
    {
        WalledRunRequest req;
        req.caller_ai = "emma";
        req.conn = conn;
        req.tool_name = "nexus_cairn";
        req.mode = WalledRunMode::PinnedHelper;
        req.helper_name = "nova-cairn";
        req.argv = {"index", "--json"};
        std::optional<WalledRunResult> got;
        CHECK_TRUE(runner.submit(std::move(req), [&](WalledRunResult r) { got = std::move(r); }).ok());
        CHECK_TRUE(wall_builder.calls == 1);
        CHECK_TRUE(!wall_builder.last_req.ro_paths.empty());
        CHECK_TRUE(coord.run_next_manual_work());
        CHECK_TRUE(coord.drain_completions() == 1);
        CHECK_TRUE(got.has_value() && got->ok);
        CHECK_TRUE(!backend->last_prepared.unwalled);
        CHECK_TRUE(backend->last_prepared.argv[0] == "/usr/bin/fake-wall");

        WalledRunRequest admin_req;
        admin_req.caller_ai = "rowan";
        admin_req.conn = conn;
        admin_req.tool_name = "nexus_cairn";
        admin_req.mode = WalledRunMode::PinnedHelper;
        admin_req.helper_name = "nova-cairn";
        admin_req.argv = {"index", "--json"};
        std::optional<WalledRunResult> admin_got;
        CHECK_TRUE(runner.submit(std::move(admin_req), [&](WalledRunResult r) { admin_got = std::move(r); }).ok());
        CHECK_TRUE(wall_builder.calls == 2);  // the walled run's two builds (submit, start); admin builds none
        CHECK_TRUE(coord.run_next_manual_work());
        CHECK_TRUE(coord.drain_completions() == 1);
        CHECK_TRUE(admin_got.has_value() && admin_got->ok);
        CHECK_TRUE(backend->last_prepared.unwalled);
        CHECK_TRUE(backend->last_prepared.argv.size() == 3);
        CHECK_TRUE(backend->last_prepared.argv[1] == "index");

        WalledRunRequest ghost_req;
        ghost_req.caller_ai = "ghost";
        ghost_req.conn = conn;
        ghost_req.mode = WalledRunMode::PinnedHelper;
        ghost_req.helper_name = "nova-cairn";
        CHECK_TRUE(!runner.submit(std::move(ghost_req), [](WalledRunResult) {}).ok());

        WalledRunRequest env_req;
        env_req.caller_ai = "emma";
        env_req.conn = conn;
        env_req.mode = WalledRunMode::PinnedHelper;
        env_req.helper_name = "nova-cairn";
        env_req.untrusted_env = {"TERM=xterm"};
        CHECK_TRUE(!runner.submit(std::move(env_req), [](WalledRunResult) {}).ok());
    }

    // 2. Traversal, slashes, and bare PATH names absent from pinned_dir are REFUSED.
    for (const char* bad_name : {"", ".", "..", "../nova-cairn", "sub/nova-cairn", "/bin/sh", "echo"}) {
        WalledRunRequest req;
        req.caller_ai = "emma";
        req.conn = conn;
        req.mode = WalledRunMode::PinnedHelper;
        req.helper_name = bad_name;
        CHECK_TRUE(!runner.submit(std::move(req), [](WalledRunResult) {}).ok());
    }

#if !defined(_WIN32)
    // 3. Symlink helper, group-writable helper, world-writable helper, and non-executable helper are REFUSED.
    const fs::path sym_helper = bin_dir / "nova-sym";
    CHECK_TRUE(::symlink(good_helper.c_str(), sym_helper.c_str()) == 0);
    const fs::path grp_helper = bin_dir / "nova-grp";
    write_regular_file(grp_helper, "#!/bin/sh\n", 0775);
    const fs::path wrld_helper = bin_dir / "nova-wrld";
    write_regular_file(wrld_helper, "#!/bin/sh\n", 0777);
    const fs::path noexec_helper = bin_dir / "nova-noexec";
    write_regular_file(noexec_helper, "plain\n", 0644);

    for (const char* untrusted : {"nova-sym", "nova-grp", "nova-wrld", "nova-noexec"}) {
        WalledRunRequest req;
        req.caller_ai = "emma";
        req.conn = conn;
        req.mode = WalledRunMode::PinnedHelper;
        req.helper_name = untrusted;
        CHECK_TRUE(!runner.submit(std::move(req), [](WalledRunResult) {}).ok());
    }

    // 3b. A helper that is not in the pinned directory is taken from the login's own, read anew at each run (an update there
    //     needs no restart); nova-fleet from there first, unless the directory was named. One in neither is said by name.
    {
        const fs::path login = tmp.path / "login" / ".local" / "bin";
        fs::create_directories(login, ec);
        write_regular_file(login / "nova-roadmap", "#!/bin/sh\nexit 0\n", 0755);
        write_regular_file(login / "nova-cairn", "#!/bin/sh\nexit 1\n", 0755);
        WalledRunnerConfig two = cfg;
        two.login_helper_dir = login.string();
        WalledProcessRunner both(coord, two);
        const auto runs = [&](const char* helper) {
            WalledRunRequest req;
            req.caller_ai = "rowan";
            req.conn = conn;
            req.mode = WalledRunMode::PinnedHelper;
            req.helper_name = helper;
            std::optional<WalledRunResult> got;
            const auto st = both.submit(std::move(req), [&](WalledRunResult r) { got = std::move(r); });
            if (!st.ok()) return st.what;
            CHECK_TRUE(coord.run_next_manual_work());
            CHECK_TRUE(coord.drain_completions() == 1);
            CHECK_TRUE(got.has_value());
            return got->ok ? backend->last_prepared.argv[0] : got->error;
        };
        CHECK_TRUE(both.helper_dir_of("nova-cairn") == both.pinned_helper_dir());
        CHECK_TRUE(fs::path(runs("nova-roadmap")).parent_path().filename() == "bin");
        write_regular_file(login / "nova-roadmap", "#!/bin/sh\nexit 0 # newer\n", 0755);
        CHECK_TRUE(fs::path(runs("nova-roadmap")).filename() == "nova-roadmap");
        WalledRunnerConfig beside = cfg;
        beside.pinned_helper_dir.clear();
        beside.login_helper_dir = login.string();
        write_regular_file(login / "nova-fleet", "#!/bin/sh\nexit 0\n", 0755);
        WalledProcessRunner unnamed(coord, beside);
        CHECK_TRUE(unnamed.helper_dir_of("nova-fleet") == login.string());
        const std::string none = runs("nova-nowhere");
        CHECK_TRUE(none.find("no nova-nowhere on this machine") != std::string::npos && none.find(login.string()) != std::string::npos);

        // The server's own run is outside the seat's wall, and only a pinned helper's, in a directory it names.
        const int walls = wall_builder.calls;
        for (const bool named : {true, false}) {
            WalledRunRequest own;
            own.caller_ai = "emma";
            own.conn = conn;
            own.mode = WalledRunMode::PinnedHelper;
            own.helper_name = "nova-cairn";
            own.server_helper = true;
            if (named) own.working_directory = tmp.path.string();
            CHECK_TRUE(both.submit(std::move(own), [](WalledRunResult) {}).ok() == named);
        }
        CHECK_TRUE(coord.run_next_manual_work());
        (void)coord.drain_completions();
        CHECK_TRUE(backend->last_prepared.unwalled && wall_builder.calls == walls);
        WalledRunRequest shell;
        shell.caller_ai = "emma";
        shell.conn = conn;
        shell.mode = WalledRunMode::SeatWorkspace;
        shell.argv = {"/bin/sh"};
        shell.server_helper = true;
        CHECK_TRUE(!both.submit(std::move(shell), [](WalledRunResult) {}).ok());

        // An app bundle: the first directory that holds a helper, never an empty one before it.
        const fs::path contents = tmp.path / "Nexus.app" / "Contents";
        for (const char* d : {"MacOS", "Resources/bin", "bin"}) fs::create_directories(contents / d, ec);
        const std::string program = (contents / "MacOS" / "Nexus").string();
        std::string dir;
        CHECK_TRUE(helper_dir_beside(program, dir).ok() && fs::path(dir).filename() == "MacOS");
        write_regular_file(contents / "bin" / "nova-cairn", "#!/bin/sh\nexit 0\n", 0755);
        CHECK_TRUE(helper_dir_beside(program, dir).ok() && fs::path(dir).parent_path().filename() == "Contents");
        write_regular_file(contents / "Resources" / "bin" / "nova-cairn", "#!/bin/sh\nexit 0\n", 0755);
        CHECK_TRUE(helper_dir_beside(program, dir).ok() && fs::path(dir).parent_path().filename() == "Resources");
        // As the app is installed: its own helpers, by their own names, and no nova- one.
        fs::remove(contents / "Resources" / "bin" / "nova-cairn", ec);
        fs::remove(contents / "bin" / "nova-cairn", ec);
        for (const char* own : {"nexus-cairn", "nexus-config", "nexus-roadmap", "nexus-sandbox", "nexus-tools"}) {
            const fs::path file = contents / "Resources" / "bin" / own;
            write_regular_file(file, "#!/bin/sh\nexit 0\n", 0755);
            CHECK_TRUE(helper_dir_beside(program, dir).ok() && fs::path(dir).parent_path().filename() == "Resources");
            fs::remove(file, ec);
        }
    }

    // 4. Group-writable (0775) pinned_helper_dir is REFUSED.
    const fs::path bad_dir = tmp.path / "bad_group_dir";
    fs::create_directories(bad_dir, ec);
    CHECK_TRUE(::chmod(bad_dir.c_str(), 0775) == 0);
    write_regular_file(bad_dir / "nova-cairn", "#!/bin/sh\n", 0755);

    WalledRunnerConfig bad_dir_cfg = cfg;
    bad_dir_cfg.pinned_helper_dir = bad_dir.string();
    WalledProcessRunner bad_dir_runner(coord, bad_dir_cfg);
    WalledRunRequest bad_req;
    bad_req.caller_ai = "emma";
    bad_req.conn = conn;
    bad_req.mode = WalledRunMode::PinnedHelper;
    bad_req.helper_name = "nova-cairn";
    CHECK_TRUE(!bad_dir_runner.submit(std::move(bad_req), [](WalledRunResult) {}).ok());
#endif
}

void test_bounded_output_capture_v1_markers() {
    // 1. project_shell: 12288 head + 4096 tail
    {
        const OutputCapSpec spec = OutputCapSpec::for_tool("project_shell");
        CHECK_TRUE(spec.head_bytes == 12288 && spec.tail_bytes == 4096);

        BoundedOutputCapture exact(spec, "git log");
        const std::string s16k(16384, 'A');
        exact.feed(s16k);
        CHECK_TRUE(!exact.truncated());
        CHECK_TRUE(exact.finish() == s16k);

        BoundedOutputCapture big(spec, "git log");
        std::string head_part(12288, 'H');
        std::string mid_part(83616, 'M');
        std::string tail_part(4096, 'T');
        // Feed in irregular small slices
        const std::string full = head_part + mid_part + tail_part;
        for (std::size_t off = 0; off < full.size(); off += 137) {
            big.feed(std::string_view(full).substr(off, std::min<std::size_t>(137, full.size() - off)));
        }
        CHECK_TRUE(big.truncated());
        CHECK_TRUE(big.total_bytes() == 100000);
        const std::string expected_marker =
            "\n[project_shell: bytes 12289-95904 of 100000 were left out here; a result holds the first 12288 and the "
            "last 4096. Read them with: git log | tail -c +12289 | head -c 83616, or a smaller range of them]\n";
        CHECK_TRUE(big.finish() == head_part + expected_marker + tail_part);
    }

    // 2. nexus_fleet / nexus_sandbox / nexus_go_cache_clean: 0 head + 131072 tail
    {
        const OutputCapSpec spec = OutputCapSpec::for_tool("nexus_fleet");
        CHECK_TRUE(spec.head_bytes == 0 && spec.tail_bytes == 131072);
        BoundedOutputCapture cap(spec);
        cap.feed(std::string(70000, 'X'));
        cap.feed(std::string(131072, 'Z'));
        CHECK_TRUE(cap.truncated());
        CHECK_TRUE(cap.finish() == "[earlier output cut]\n" + std::string(131072, 'Z'));
    }

    // nexus_ssh: twice v1's reply (LIMIT * 2), so a job's own line and its last 131072 bytes both come through whole
    {
        const OutputCapSpec spec = OutputCapSpec::for_tool("nexus_ssh");
        CHECK_TRUE(spec.head_bytes == 262144 && spec.tail_bytes == 0);
        BoundedOutputCapture cap(spec);
        const std::string whole = "nexus-job-exit 00000000000000aa 0 900000\n" + std::string(131071, 'S') + "E";
        cap.feed(whole);
        CHECK_TRUE(!cap.truncated() && cap.finish() == whole);
    }

    // The tools v1 ran through its own helpers: an inventory comes through whole
    for (const char* tool : {"nexus_registry", "nexus_config", "nexus_sprint", "nexus_cairn", "nexus_roadmap", "nexus_reserve"}) {
        const OutputCapSpec spec = OutputCapSpec::for_tool(tool);
        CHECK_TRUE(spec.head_bytes == 1024u * 1024u && spec.tail_bytes == 0);
        BoundedOutputCapture cap(spec);
        const std::string inventory(300000, 'i');
        cap.feed(inventory);
        CHECK_TRUE(!cap.truncated() && cap.finish() == inventory);
    }

    // 3. Default / nexus_github: 131072 head + 0 tail
    {
        const OutputCapSpec spec = OutputCapSpec::for_tool("nexus_github");
        CHECK_TRUE(spec.head_bytes == 131072 && spec.tail_bytes == 0);
        BoundedOutputCapture cap(spec);
        cap.feed(std::string(131072, 'G'));
        cap.feed(std::string(500, 'X'));
        CHECK_TRUE(cap.truncated());
        CHECK_TRUE(cap.finish() == std::string(131072, 'G') + "\n[output truncated]");
    }
}

void test_secrets_env_guard_and_split_chunk_redaction() {
    ScopedTempDir tmp;
    const fs::path bin_dir = tmp.path / "bin";
    write_regular_file(bin_dir / "gh", "#!/bin/sh\n", 0755);
#if !defined(_WIN32)
    CHECK_TRUE(::chmod(bin_dir.c_str(), 0755) == 0);
#endif

    vault::Redactor shared_redactor;
    const std::string vault_tok = "sk-ant-api03-VaultSharedSecretValue9876543210abcdef";
    shared_redactor.add_secret("ANTHROPIC_API_KEY", vault::SecretBytes(vault_tok));

    AsyncJobCoordinator coord(/*manual_executor=*/true);
    const AsyncConnectionTag conn = coord.open_connection(3);
    auto backend = std::make_shared<FakeProcessBackend>();

    const fs::path work_emma = tmp.path / "state" / "work" / "emma";
    {
        std::error_code ec;
        fs::create_directories(work_emma, ec);
    }
    FakeSeatWallBuilder wall_builder;
    WalledRunnerConfig cfg;
    cfg.state_dir = (tmp.path / "state").string();
    cfg.pinned_helper_dir = bin_dir.string();
    cfg.wall_builder = &wall_builder;
    cfg.shared_redactor = &shared_redactor;
    cfg.backend = backend;
    cfg.seat_lookup = [&](std::string_view caller, AsyncConnectionTag) -> std::optional<WalledSeatConfig> {
        if (caller == "emma") {
            WalledSeatConfig sc;
            sc.seat_name = "emma";
            sc.is_admin = false;
            sc.rw_roots = {work_emma.string()};
            return sc;
        }
        return std::nullopt;
    };
    WalledProcessRunner runner(coord, cfg);

    const std::string gh_tok = "ghp_1234567890abcdefghijklmnopqrstuvwxyzABCD";

    // 1. Allow-listed untrusted env carrying a token-shaped value in SeatWorkspace is REFUSED by EnvArgvGuard without leaking the token,
    //    and any untrusted_env on PinnedHelper is REFUSED without leaking the token.
    {
        WalledRunRequest bad_ws;
        bad_ws.caller_ai = "emma";
        bad_ws.conn = conn;
        bad_ws.mode = WalledRunMode::SeatWorkspace;
        bad_ws.argv = {"/bin/echo", "hi"};
        bad_ws.untrusted_env = {"TERM=" + gh_tok};
        Status st_ws = runner.submit(std::move(bad_ws), [](WalledRunResult) {});
        CHECK_TRUE(!st_ws.ok());
        CHECK_TRUE(st_ws.what.find(gh_tok) == std::string::npos);

        WalledRunRequest bad;
        bad.caller_ai = "emma";
        bad.conn = conn;
        bad.mode = WalledRunMode::PinnedHelper;
        bad.helper_name = "gh";
        bad.untrusted_env = {"TERM=" + gh_tok};
        Status st = runner.submit(std::move(bad), [](WalledRunResult) {});
        CHECK_TRUE(!st.ok());
        CHECK_TRUE(st.what.find(gh_tok) == std::string::npos);
    }

    // 2. Forbidden injected secret env var names (LD_PRELOAD, PATH) are REFUSED.
    for (const char* forbidden_var : {"LD_PRELOAD", "DYLD_INSERT_LIBRARIES", "PATH", "TMPDIR"}) {
        WalledRunRequest bad;
        bad.caller_ai = "emma";
        bad.conn = conn;
        bad.mode = WalledRunMode::PinnedHelper;
        bad.helper_name = "gh";
        name_secrets(bad, {{forbidden_var, gh_tok}});
        CHECK_TRUE(!runner.submit(std::move(bad), [](WalledRunResult) {}).ok());
    }

    // 3. Authorized SecretBytes in injected_secrets is ALLOWED to spawn AND scrubbed across 1-byte chunks!
    {
        const std::string raw_out = "auth=" + gh_tok + " shared=" + vault_tok + " done\n";
        const std::string raw_err = "err=" + gh_tok + "!\n";
        backend->next_script = {};
        for (char c : raw_out) {
            backend->next_script.chunks.push_back({WalledStreamKind::Stdout, std::string(1, c)});
        }
        for (char c : raw_err) {
            backend->next_script.chunks.push_back({WalledStreamKind::Stderr, std::string(1, c)});
        }

        std::string streamed_out;
        std::string streamed_err;
        WalledRunRequest req;
        req.caller_ai = "emma";
        req.conn = conn;
        req.tool_name = "nexus_github";
        req.mode = WalledRunMode::PinnedHelper;
        req.helper_name = "gh";
        req.argv = {"pr", "view"};
        name_secrets(req, {{"GH_TOKEN", gh_tok}});
        req.on_output = [&](WalledStreamKind kind, std::string_view chunk) {
            if (kind == WalledStreamKind::Stdout) streamed_out.append(chunk);
            else streamed_err.append(chunk);
        };

        std::optional<WalledRunResult> got;
        CHECK_TRUE(runner.submit(std::move(req), [&](WalledRunResult r) { got = std::move(r); }).ok());
        CHECK_TRUE(coord.run_next_manual_work());
        CHECK_TRUE(backend->last_injected_secret_Snapshot["GH_TOKEN"] == gh_tok);
        CHECK_TRUE(backend->secrets_cleared_right_after_spawn);

        // Drain streaming chunks on loop thread before completion, then drain completion.
        (void)runner.drain_stream_chunks();
        CHECK_TRUE(coord.drain_completions() == 1);
        CHECK_TRUE(got.has_value() && got->ok);

        CHECK_TRUE(got->stdout_text.find(gh_tok) == std::string::npos);
        CHECK_TRUE(got->stdout_text.find(vault_tok) == std::string::npos);
        CHECK_TRUE(got->stderr_text.find(gh_tok) == std::string::npos);
        CHECK_TRUE(streamed_out.find(gh_tok) == std::string::npos);
        CHECK_TRUE(streamed_out.find(vault_tok) == std::string::npos);
        CHECK_TRUE(streamed_err.find(gh_tok) == std::string::npos);

        CHECK_TRUE(got->stdout_text == "auth=<GH_TOKEN> shared=<ANTHROPIC_API_KEY> done\n");
        CHECK_TRUE(got->stderr_text == "err=<GH_TOKEN>!\n");
        CHECK_TRUE(streamed_out == got->stdout_text);
        CHECK_TRUE(streamed_err == got->stderr_text);
    }
}

void test_timeouts_cancel_conn_close_stop_and_1024_cap() {
    ScopedTempDir tmp;
    const fs::path bin_dir = tmp.path / "bin";
    write_regular_file(bin_dir / "nova-helper", "#!/bin/sh\n", 0755);
#if !defined(_WIN32)
    CHECK_TRUE(::chmod(bin_dir.c_str(), 0755) == 0);
#endif

    AsyncJobCoordinator coord(/*manual_executor=*/true);
    auto backend = std::make_shared<FakeProcessBackend>();
    std::uint64_t now = 10000;

    const fs::path work_emma = tmp.path / "state" / "work" / "emma";
    {
        std::error_code ec;
        fs::create_directories(work_emma, ec);
    }
    FakeSeatWallBuilder wall_builder;
    WalledRunnerConfig cfg;
    cfg.state_dir = (tmp.path / "state").string();
    cfg.pinned_helper_dir = bin_dir.string();
    cfg.wall_builder = &wall_builder;
    cfg.backend = backend;
    cfg.clock_ms = [&]() { return now; };
    cfg.seat_lookup = [&](std::string_view caller, AsyncConnectionTag) -> std::optional<WalledSeatConfig> {
        if (caller == "emma") {
            WalledSeatConfig sc;
            sc.seat_name = "emma";
            sc.is_admin = false;
            sc.rw_roots = {work_emma.string()};
            return sc;
        }
        return std::nullopt;
    };
    WalledProcessRunner runner(coord, cfg);

    // 1. timeout_ms == 0 is unbounded (deadline_ms == 0, never expires).
    {
        const AsyncConnectionTag c1 = coord.open_connection(10);
        WalledRunRequest req;
        req.caller_ai = "emma";
        req.conn = c1;
        req.mode = WalledRunMode::PinnedHelper;
        req.helper_name = "nova-helper";
        req.timeout_ms = 0;

        std::uint64_t jid = 0;
        std::optional<WalledRunResult> got;
        CHECK_TRUE(runner.submit(std::move(req), [&](WalledRunResult r) { got = std::move(r); }, &jid).ok());
        const auto snap = coord.snapshot_job(jid);
        CHECK_TRUE(snap.has_value() && snap->deadline_ms == 0);

        now += 36000ULL * 1000ULL;  // +10 hours: still running!
        CHECK_TRUE(coord.check_deadlines(now) == 0);
        CHECK_TRUE(coord.run_next_manual_work());
        CHECK_TRUE(coord.drain_completions() == 1);
        CHECK_TRUE(got.has_value() && got->ok);
    }

    // 1b. Huge timeout_ms clamps deadline_ms to UINT64_MAX instead of wrapping uint64_t.
    {
        const AsyncConnectionTag c_ovf = coord.open_connection(15);
        WalledRunRequest req;
        req.caller_ai = "emma";
        req.conn = c_ovf;
        req.mode = WalledRunMode::PinnedHelper;
        req.helper_name = "nova-helper";
        req.timeout_ms = std::numeric_limits<std::uint64_t>::max() - 5ULL;

        std::uint64_t jid = 0;
        std::optional<WalledRunResult> got;
        CHECK_TRUE(runner.submit(std::move(req), [&](WalledRunResult r) { got = std::move(r); }, &jid).ok());
        const auto snap = coord.snapshot_job(jid);
        CHECK_TRUE(snap.has_value() && snap->deadline_ms == std::numeric_limits<std::uint64_t>::max());
        CHECK_TRUE(coord.check_deadlines(now + 1000ULL) == 0);
        CHECK_TRUE(coord.run_next_manual_work());
        CHECK_TRUE(coord.drain_completions() == 1);
        CHECK_TRUE(got.has_value() && got->ok);
    }

    // 2. timeout_ms > 0 produces plain "Timed out after N s".
    {
        const AsyncConnectionTag c2 = coord.open_connection(11);
        WalledRunRequest req;
        req.caller_ai = "emma";
        req.conn = c2;
        req.mode = WalledRunMode::PinnedHelper;
        req.helper_name = "nova-helper";
        req.timeout_ms = 7000;

        std::optional<WalledRunResult> got;
        CHECK_TRUE(runner.submit(std::move(req), [&](WalledRunResult r) { got = std::move(r); }).ok());
        now += 7000;
        CHECK_TRUE(coord.check_deadlines(now) == 1);
        CHECK_TRUE(coord.drain_completions() == 1);
        CHECK_TRUE(got.has_value() && !got->ok && got->timed_out);
        CHECK_TRUE(got->error == "Timed out after 7 s");
        // Late manual worker unwinds without double-reply.
        (void)coord.run_next_manual_work();
        CHECK_TRUE(coord.drain_completions() == 0);
    }

    // 3. Connection close & generation reuse suppresses streaming and final replies.
    {
        const AsyncConnectionTag old_conn = coord.open_connection(12);
        int stream_callbacks = 0;
        int final_callbacks = 0;
        backend->next_script = {};
        backend->next_script.chunks = {{WalledStreamKind::Stdout, "late chunk\n"}};

        WalledRunRequest req;
        req.caller_ai = "emma";
        req.conn = old_conn;
        req.mode = WalledRunMode::PinnedHelper;
        req.helper_name = "nova-helper";
        req.on_output = [&](WalledStreamKind, std::string_view) { ++stream_callbacks; };

        CHECK_TRUE(runner.submit(std::move(req), [&](WalledRunResult) { ++final_callbacks; }).ok());
        coord.on_connection_closed(12);
        const AsyncConnectionTag new_conn = coord.open_connection(12);
        CHECK_TRUE(new_conn.generation != old_conn.generation);

        (void)coord.run_next_manual_work();
        CHECK_TRUE(runner.drain_stream_chunks() == 0);
        CHECK_TRUE(coord.drain_completions() == 0);
        CHECK_TRUE(stream_callbacks == 0 && final_callbacks == 0);
    }

    // 4. /stop cancels running jobs and refuses new submissions until resumed.
    {
        const AsyncConnectionTag c3 = coord.open_connection(13);
        WalledRunRequest req;
        req.caller_ai = "emma";
        req.conn = c3;
        req.mode = WalledRunMode::PinnedHelper;
        req.helper_name = "nova-helper";

        std::optional<WalledRunResult> got;
        CHECK_TRUE(runner.submit(std::move(req), [&](WalledRunResult r) { got = std::move(r); }).ok());
        coord.on_ai_stopped("emma");
        CHECK_TRUE(coord.drain_completions() == 1);
        CHECK_TRUE(got.has_value() && !got->ok && got->stopped);

        WalledRunRequest blocked;
        blocked.caller_ai = "emma";
        blocked.conn = c3;
        blocked.mode = WalledRunMode::PinnedHelper;
        blocked.helper_name = "nova-helper";
        CHECK_TRUE(!runner.submit(std::move(blocked), [](WalledRunResult) {}).ok());

        coord.on_ai_resumed("emma");
        (void)coord.run_next_manual_work();
    }

    // The first of a call's two runs (nexus_cairn opens its session before most verbs) is over, and its answer waits: a stop then
    // is what it answers, though the AI is started again before the loop comes round. A run with nothing behind it keeps its own.
    for (const bool first : {true, false}) {
        WalledRunRequest req;
        req.caller_ai = "emma";
        req.conn = coord.open_connection(14);
        req.mode = WalledRunMode::PinnedHelper;
        req.helper_name = "nova-helper";
        req.more_follows = first;
        std::optional<WalledRunResult> got;
        CHECK_TRUE(runner.submit(std::move(req), [&](WalledRunResult r) { got = std::move(r); }).ok());
        CHECK_TRUE(coord.run_next_manual_work());
        coord.on_ai_stopped("emma");
        coord.on_ai_resumed("emma");
        CHECK_TRUE(coord.drain_completions() == 1);
        CHECK_TRUE(got.has_value() && got->stopped == first);
    }

    // 5. No count refuses a run (row 3.9): with 1,024 runs on the 1,024 workers the 1,025th is accepted and
    //    queued; after its connection closes, nothing runs or waits, and the queued run's work never ran.
    {
        const AsyncConnectionTag c4 = coord.open_connection(14);
        const int executed_before = backend->execute_calls;
        for (std::size_t i = 0; i < kMaxAsyncWorkers; ++i) {
            WalledRunRequest req;
            req.caller_ai = "emma";
            req.conn = c4;
            req.mode = WalledRunMode::PinnedHelper;
            req.helper_name = "nova-helper";
            CHECK_TRUE(runner.submit(std::move(req), [](WalledRunResult) {}).ok());
        }
        CHECK_TRUE(coord.running_job_count() == 1024);
        CHECK_TRUE(coord.queued_job_count() == 0);

        int over_fetches = 0;
        WalledRunRequest over;
        over.caller_ai = "emma";
        over.conn = c4;
        over.mode = WalledRunMode::PinnedHelper;
        over.helper_name = "nova-helper";
        name_secrets(over, {{"GH_TOKEN", "ghp_QueuedRunTokenValue123456"}}, &over_fetches);
        std::uint64_t over_id = 0;
        CHECK_TRUE(runner.submit(std::move(over), [](WalledRunResult) {}, &over_id).ok());
        CHECK_TRUE(coord.running_job_count() == 1024);
        CHECK_TRUE(coord.queued_job_count() == 1);
        CHECK_TRUE(coord.queued_job_ids() == std::vector<std::uint64_t>{over_id});

        coord.on_connection_closed(14);
        CHECK_TRUE(coord.running_job_count() == 0);
        CHECK_TRUE(coord.queued_job_count() == 0);
        while (coord.run_next_manual_work()) {
        }
        CHECK_TRUE(backend->execute_calls == executed_before);  // none of the closed runs' work ran
        CHECK_TRUE(over_fetches == 0);                          // the queued run never fetched its secret
    }
}

// A run queued behind a busy worker holds no wall-plan descriptor and no secret while it waits; when it starts, its
// plan is built and its secrets fetched then, and its deadline is clock_ms() + timeout_ms at that moment (as
// v1.0.80's helper timeout starts at spawn), not at submit. A run whose work starts after its runner is gone ends
// with an error and touches nothing.
void test_queued_run_takes_deadline_plan_and_secrets_at_start() {
    ScopedTempDir tmp;
    const fs::path bin_dir = tmp.path / "bin";
    write_regular_file(bin_dir / "nova-helper", "#!/bin/sh\n", 0755);
#if !defined(_WIN32)
    CHECK_TRUE(::chmod(bin_dir.c_str(), 0755) == 0);
#endif
    const fs::path work_emma = tmp.path / "state" / "work" / "emma";
    {
        std::error_code ec;
        fs::create_directories(work_emma, ec);
    }

    AsyncJobCoordinator coord(/*manual_executor=*/true);
    coord.set_max_workers_for_test(1);
    auto backend = std::make_shared<FakeProcessBackend>();
    std::uint64_t now = 10000;
    FakeSeatWallBuilder wall_builder;
    wall_builder.siblings = {"/srv/state/work/rowan"};
    wall_builder.written = {"/srv/state/work/emma"};
    int lookups = 0;
    WalledRunnerConfig cfg;
    cfg.state_dir = (tmp.path / "state").string();
    cfg.pinned_helper_dir = bin_dir.string();
    cfg.wall_builder = &wall_builder;
    cfg.backend = backend;
    cfg.clock_ms = [&]() { return now; };
    cfg.seat_lookup = [&](std::string_view caller, AsyncConnectionTag) -> std::optional<WalledSeatConfig> {
        ++lookups;
        if (caller != "emma") return std::nullopt;
        WalledSeatConfig sc;
        sc.seat_name = "emma";
        sc.rw_roots = {work_emma.string()};
        return sc;
    };
    const std::string tok = "ghp_QueuedStartTokenValue123456";
    std::optional<WalledRunResult> got_c;
    std::optional<WalledRunResult> got_d;
    {
        WalledProcessRunner runner(coord, cfg);
        const AsyncConnectionTag conn = coord.open_connection(30);

        WalledRunRequest a;
        a.caller_ai = "emma";
        a.conn = conn;
        a.mode = WalledRunMode::PinnedHelper;
        a.helper_name = "nova-helper";
        std::optional<WalledRunResult> got_a;
        CHECK_TRUE(runner.submit(std::move(a), [&](WalledRunResult r) { got_a = std::move(r); }).ok());

#if !defined(_WIN32)
        int submit_pipe[2] = {-1, -1};
        CHECK_TRUE(::pipe(submit_pipe) == 0);
        ::close(submit_pipe[0]);
        wall_builder.next_preserve_fd_to_append = submit_pipe[1];
#endif
        int fetches = 0;
        WalledRunRequest b;
        b.caller_ai = "emma";
        b.conn = conn;
        b.mode = WalledRunMode::PinnedHelper;
        b.helper_name = "nova-helper";
        b.timeout_ms = 2000;
        name_secrets(b, {{"GH_TOKEN", tok}}, &fetches);
        std::uint64_t b_id = 0;
        std::optional<WalledRunResult> got_b;
        CHECK_TRUE(runner.submit(std::move(b), [&](WalledRunResult r) { got_b = std::move(r); }, &b_id).ok());
        CHECK_TRUE(coord.queued_job_ids() == std::vector<std::uint64_t>{b_id});
#if !defined(_WIN32)
        // The plan submit built to check the request is released at once: the queued run holds no descriptor.
        CHECK_TRUE(::fcntl(submit_pipe[1], F_GETFD) == -1 && errno == EBADF);
#endif
        CHECK_TRUE(fetches == 0);  // and no secret

        // It waits far past its own timeout (from submit, 12,000): no timeout while it waits.
        now = 50000;
        CHECK_TRUE(coord.check_deadlines(now) == 0);

#if !defined(_WIN32)
        int start_pipe[2] = {-1, -1};
        CHECK_TRUE(::pipe(start_pipe) == 0);
        ::close(start_pipe[0]);
#endif
        CHECK_TRUE(coord.run_next_manual_work());  // a ends; its worker takes b
        CHECK_TRUE(coord.queued_job_count() == 0);
        CHECK_TRUE(coord.check_deadlines(now) == 0);
        CHECK_TRUE(coord.snapshot_job(b_id)->deadline_ms == 52000);
#if !defined(_WIN32)
        wall_builder.next_preserve_fd_to_append = start_pipe[1];
        backend->check_fd_closed_during_run = start_pipe[1];
        backend->preserve_fd_closed_during_run = false;
#endif
        const int builds_before_start = wall_builder.calls;
        // The start runs on a worker, which may read none of the engine's state: neither the seat nor the other AIs'
        // directories is asked for again, and the plan is built from what submit read on the loop.
        const int lookups_before_start = lookups;
        const int sibling_asks_before_start = wall_builder.sibling_asks;
        const int written_asks_before_start = wall_builder.written_asks;
        wall_builder.siblings = {"/changed/since"};
        wall_builder.written = {"/changed/since"};
        CHECK_TRUE(coord.run_next_manual_work());  // b's work: plan, secrets and deadline taken now
        CHECK_TRUE(wall_builder.calls == builds_before_start + 1);
        CHECK_TRUE(lookups == lookups_before_start);
        CHECK_TRUE(wall_builder.sibling_asks == sibling_asks_before_start);
        CHECK_TRUE(wall_builder.last_req.sibling_homes == std::vector<std::string>{"/srv/state/work/rowan"});
        CHECK_TRUE(wall_builder.written_asks == written_asks_before_start);
        CHECK_TRUE(wall_builder.last_req.written_dirs == std::vector<std::string>{"/srv/state/work/emma"});
        CHECK_TRUE(fetches == 1);
        CHECK_TRUE(backend->last_deadline_ms == 52000);
        CHECK_TRUE(backend->last_injected_secret_Snapshot["GH_TOKEN"] == tok);
        CHECK_TRUE(backend->secrets_cleared_right_after_spawn);
#if !defined(_WIN32)
        CHECK_TRUE(backend->preserve_fd_closed_during_run);
#endif
        CHECK_TRUE(coord.drain_completions() == 2);
        CHECK_TRUE(got_a.has_value() && got_a->ok);
        CHECK_TRUE(got_b.has_value() && got_b->ok);

        // A run queued when its runner goes away.
        WalledRunRequest c;
        c.caller_ai = "emma";
        c.conn = conn;
        c.mode = WalledRunMode::PinnedHelper;
        c.helper_name = "nova-helper";
        WalledRunRequest d = c;
        CHECK_TRUE(runner.submit(std::move(c), [&](WalledRunResult r) { got_c = std::move(r); }).ok());
        CHECK_TRUE(runner.submit(std::move(d), [&](WalledRunResult r) { got_d = std::move(r); }).ok());
        CHECK_TRUE(coord.queued_job_count() == 1);
        // The runner ends here, before either run's work.
    }
    const int executed_before_close = backend->execute_calls;
    while (coord.run_next_manual_work()) {
    }
    CHECK_TRUE(backend->execute_calls == executed_before_close);
    CHECK_TRUE(coord.drain_completions() == 2);
    CHECK_TRUE(got_c.has_value() && !got_c->ok && got_c->error == "walled runner closed before the run started");
    CHECK_TRUE(got_d.has_value() && !got_d->ok && got_d->error == "walled runner closed before the run started");
    coord.shutdown();
}

// nexus_secrets exec (WalledRunMode::AdminUnwalled with secrets named): the admin's words go to the program as they are, a
// token-shaped one, a branch name that looks like a key and the very value it was handed included, and what comes back is
// redacted. The guard over arguments stands for every other run: one with no secret named, and a walled seat's with one.
void test_admin_exec_arguments_are_not_guarded_and_no_other_run_is_let_through() {
    ScopedTempDir tmp;
    const fs::path state = tmp.path / "state";
    std::error_code ec;
    for (const char* ai : {"rowan", "emma"}) fs::create_directories(state / "work" / ai, ec);
    AsyncJobCoordinator coord(/*manual_executor=*/true);
    const AsyncConnectionTag conn = coord.open_connection(31);
    auto backend = std::make_shared<FakeProcessBackend>();
    FakeSeatWallBuilder wall_builder;
    WalledRunnerConfig cfg;
    cfg.state_dir = state.string();
    cfg.wall_builder = &wall_builder;
    cfg.backend = backend;
    cfg.seat_lookup = [&](std::string_view caller, AsyncConnectionTag) -> std::optional<WalledSeatConfig> {
        WalledSeatConfig sc;
        sc.seat_name = std::string(caller);
        sc.is_admin = caller == "rowan";
        sc.rw_roots = {(state / "work" / std::string(caller)).string()};
        return sc;
    };
    WalledProcessRunner runner(coord, cfg);

    const std::string token = "ghp_1234567890abcdefghijklmnopqrstuvwxyzABCD";  // made up, and of a real one's shape
    const std::string handed = "made-up-handed-value-01";
    const std::vector<std::string> argv = {"/bin/sh", "-c", "gh pr view disk-nova-space-timer-fix", token, handed};
    const auto request = [&](const char* ai, WalledRunMode mode) {
        WalledRunRequest req;
        req.caller_ai = ai;
        req.conn = conn;
        req.tool_name = "nexus_secrets";
        req.mode = mode;
        req.argv = argv;
        return req;
    };

    WalledRunRequest exec = request("rowan", WalledRunMode::AdminUnwalled);
    name_secrets(exec, {{"HANDED", handed}, {"SHORT_PIN", "7Q"}});
    backend->next_script = {};
    backend->next_script.chunks = {{WalledStreamKind::Stdout, "got " + handed + " and 7Q\n"}};
    std::optional<WalledRunResult> got;
    const Status st = runner.submit(std::move(exec), [&](WalledRunResult r) { got = std::move(r); });
    if (!st.ok()) std::fprintf(stderr, "admin exec refused: %s\n", st.what.c_str());
    CHECK_TRUE(st.ok());
    CHECK_TRUE(coord.run_next_manual_work());
    CHECK_TRUE(coord.drain_completions() == 1 && got.has_value() && got->ok);
    CHECK_TRUE(backend->execute_calls == 1 && backend->last_prepared.argv == argv);
    CHECK_TRUE(got->stdout_text == "got <HANDED> and <SHORT_PIN>\n");

    // The guard refuses each of these, says so, and does not repeat the token; nothing runs.
    const auto refused = [&](WalledRunRequest req) {
        const Status s = runner.submit(std::move(req), [](WalledRunResult) {});
        CHECK_TRUE(!s.ok() && s.what.find("EnvArgvGuard") != std::string::npos && s.what.find(token) == std::string::npos);
    };
    refused(request("rowan", WalledRunMode::AdminUnwalled));
    WalledRunRequest admin_seat = request("rowan", WalledRunMode::SeatWorkspace);
    name_secrets(admin_seat, {{"HANDED", handed}});
    refused(std::move(admin_seat));
    WalledRunRequest walled = request("emma", WalledRunMode::SeatWorkspace);
    walled.working_directory = (state / "work" / "emma").string();
    name_secrets(walled, {{"HANDED", handed}});
    refused(std::move(walled));
    CHECK_TRUE(backend->execute_calls == 1);
}

void test_default_home_server_memory_layout_and_short_secrets() {
    ScopedTempDir tmp;
    const fs::path fake_home = tmp.path / "fake_home";
    const fs::path state_dir = fake_home / ".nexus" / "server";
    const fs::path account_home = state_dir / "harness" / "claude" / "claude-main";
    const fs::path emma_mem = state_dir / "ais" / "emma" / "memory";
    const fs::path rowan_mem = state_dir / "ais" / "rowan" / "memory";
    const fs::path emma_work = fake_home / "work" / "emma";
    const fs::path alt_state = tmp.path / "alt_state";
    const fs::path alt_emma_mem = alt_state / "server" / "ais" / "emma" / "memory";
    const fs::path alt_rowan_mem = alt_state / "server" / "ais" / "rowan" / "memory";

    std::error_code ec;
    fs::create_directories(account_home, ec);
    fs::create_directories(emma_mem, ec);
    fs::create_directories(rowan_mem, ec);
    fs::create_directories(emma_work, ec);
    fs::create_directories(fake_home / ".ssh", ec);
    fs::create_directories(fake_home / ".nexus" / "core", ec);
    fs::create_directories(alt_emma_mem, ec);
    fs::create_directories(alt_rowan_mem, ec);

    AsyncJobCoordinator coord(/*manual_executor=*/true);
    FakeSeatWallBuilder wall_builder;
    auto backend = std::make_shared<FakeProcessBackend>();

    std::vector<std::string> configured_rw_roots = {
        emma_work.string(), emma_mem.string(), alt_emma_mem.string(),
    };

    WalledRunnerConfig cfg;
    cfg.state_dir = state_dir.string();
    cfg.wall_builder = &wall_builder;
    cfg.backend = backend;
    cfg.seat_lookup = [&](std::string_view caller, AsyncConnectionTag) -> std::optional<WalledSeatConfig> {
        if (caller != "emma") return std::nullopt;
        WalledSeatConfig sc;
        sc.seat_name = "emma";
        sc.session_id = "sess-home";
        sc.is_admin = false;
        sc.account_home = account_home.string();
        sc.rw_roots = configured_rw_roots;
        return sc;
    };

    WalledProcessRunner runner(coord, cfg);
    const auto conn = coord.open_connection(55);

    // 1. Default HOME/.nexus/server/ais/emma/memory and <alt_state>/server/ais/emma/memory are ALLOWED
    for (const fs::path& allowed_mem : {emma_mem, alt_emma_mem}) {
        WalledRunRequest ok_req;
        ok_req.caller_ai = "emma";
        ok_req.conn = conn;
        ok_req.mode = WalledRunMode::SeatWorkspace;
        ok_req.argv = {"/bin/echo", "mem-ok"};
        ok_req.working_directory = allowed_mem.string();
        ok_req.narrow_rw_paths = {emma_work.string(), allowed_mem.string()};
        std::optional<WalledRunResult> got;
        CHECK_TRUE(runner.submit(std::move(ok_req), [&](WalledRunResult r) { got = std::move(r); }).ok());
        CHECK_TRUE(coord.run_next_manual_work());
        CHECK_TRUE(coord.drain_completions() == 1 && got.has_value() && got->ok);
    }

    // 2a. Sibling AI memory under HOME/.nexus/server, ~/.ssh, ~/.nexus/core, and harness account_home are REFUSED
    for (const fs::path& bad_dir : {rowan_mem, fake_home / ".ssh", fake_home / ".nexus" / "core", account_home}) {
        configured_rw_roots = {emma_work.string(), emma_mem.string()};
        WalledRunRequest bad_narrow;
        bad_narrow.caller_ai = "emma";
        bad_narrow.conn = conn;
        bad_narrow.mode = WalledRunMode::SeatWorkspace;
        bad_narrow.argv = {"/bin/echo", "nope"};
        bad_narrow.working_directory = emma_work.string();
        bad_narrow.narrow_rw_paths = {bad_dir.string()};
        CHECK_TRUE(!runner.submit(std::move(bad_narrow), [](WalledRunResult) {}).ok());

        configured_rw_roots = {emma_work.string(), bad_dir.string()};
        WalledRunRequest bad_root;
        bad_root.caller_ai = "emma";
        bad_root.conn = conn;
        bad_root.mode = WalledRunMode::SeatWorkspace;
        bad_root.argv = {"/bin/echo", "nope"};
        bad_root.working_directory = emma_work.string();
        CHECK_TRUE(!runner.submit(std::move(bad_root), [](WalledRunResult) {}).ok());
    }

    // 2b. <alt_state>/server/ais/rowan/memory is REFUSED when state_dir == alt_state
    {
        WalledRunnerConfig alt_cfg = cfg;
        alt_cfg.state_dir = alt_state.string();
        WalledProcessRunner alt_runner(coord, alt_cfg);
        configured_rw_roots = {emma_work.string(), alt_rowan_mem.string()};
        WalledRunRequest bad_alt;
        bad_alt.caller_ai = "emma";
        bad_alt.conn = conn;
        bad_alt.mode = WalledRunMode::SeatWorkspace;
        bad_alt.argv = {"/bin/echo", "nope"};
        bad_alt.working_directory = emma_work.string();
        CHECK_TRUE(!alt_runner.submit(std::move(bad_alt), [](WalledRunResult) {}).ok());
    }
    configured_rw_roots = {emma_work.string(), emma_mem.string(), alt_emma_mem.string()};

    // 3. Injected secrets shorter than RedactorConfig{}.min_secret_len (6 bytes) are REFUSED when the run starts (its
    //    secrets are fetched then, never at submit): nothing spawns; >= 6 bytes SUCCEED & redact
    const int calls_before = backend->execute_calls;
    for (const char* short_sec : {"", "a", "abcd", "abcde"}) {
        WalledRunRequest sreq;
        sreq.caller_ai = "emma";
        sreq.conn = conn;
        sreq.mode = WalledRunMode::SeatWorkspace;
        sreq.argv = {"/bin/echo", "short"};
        sreq.working_directory = emma_work.string();
        sreq.narrow_rw_paths = {emma_work.string()};
        name_secrets(sreq, {{"API_SECRET", short_sec}});
        std::optional<WalledRunResult> sres;
        CHECK_TRUE(runner.submit(std::move(sreq), [&](WalledRunResult r) { sres = std::move(r); }).ok());
        CHECK_TRUE(coord.run_next_manual_work());
        CHECK_TRUE(coord.drain_completions() == 1);
        CHECK_TRUE(sres.has_value() && !sres->ok && !sres->launched);
        CHECK_TRUE(sres.has_value() && sres->error.find("shorter than redactor minimum") != std::string::npos);
    }
    CHECK_TRUE(backend->execute_calls == calls_before);

    backend->next_script.chunks = {{WalledStreamKind::Stdout, "tok=abcdef6_ok\n"}};
    WalledRunRequest ok6;
    ok6.caller_ai = "emma";
    ok6.conn = conn;
    ok6.mode = WalledRunMode::SeatWorkspace;
    ok6.argv = {"/bin/echo", "six"};
    ok6.working_directory = emma_work.string();
    ok6.narrow_rw_paths = {emma_work.string()};
    name_secrets(ok6, {{"SIX_BYTE_TOK", "abcdef"}});
    std::optional<WalledRunResult> res6;
    CHECK_TRUE(runner.submit(std::move(ok6), [&](WalledRunResult r) { res6 = std::move(r); }).ok());
    CHECK_TRUE(coord.run_next_manual_work());
    CHECK_TRUE(coord.drain_completions() == 1 && res6.has_value() && res6->ok);
    CHECK_TRUE(res6->stdout_text.find("abcdef") == std::string::npos);
    CHECK_TRUE(res6->stdout_text.find("<SIX_BYTE_TOK>") != std::string::npos);
}

}  // namespace

int main() {
    test_seat_workspace_confinement_and_modes();
    test_pinned_helper_trust();
    test_bounded_output_capture_v1_markers();
    test_secrets_env_guard_and_split_chunk_redaction();
    test_timeouts_cancel_conn_close_stop_and_1024_cap();
    test_queued_run_takes_deadline_plan_and_secrets_at_start();
    test_admin_exec_arguments_are_not_guarded_and_no_other_run_is_let_through();
    test_default_home_server_memory_layout_and_short_secrets();
    std::printf("app_walled_runner_unit_test: ALL PASSED\n");
    return 0;
}
