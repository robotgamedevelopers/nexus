// Red-first / regression tests for handle_rpc op "nova.cli.bridge" (PR #1249 follow-up):
//   1. Non-capable caller MUST be refused (fail closed without spawning).
//   2. Hanging bridged tool (stays up after stdout goes quiet) MUST be killed at deadline.
#include "app/engine/engine.h"
#include "app/store/fs.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>

#if !defined(_WIN32)
#include <cerrno>
#include <csignal>
#include <pwd.h>
#include <sys/resource.h>
#include <sys/stat.h>
#if defined(__linux__)
#include <sys/prctl.h>
#endif
#include <thread>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {

int g_checks = 0;
int g_failed = 0;

void check_impl(bool cond, const char* expr, int line) {
    ++g_checks;
    if (!cond) {
        ++g_failed;
        std::fprintf(stderr, "engine_bridge_test.cpp:%d: FAILED: %s\n", line, expr);
    }
}

#define CHECK(c) check_impl((c), #c, __LINE__)

class BridgeCaps final : public nexus::app::jobs::CapabilityChecker {
public:
    bool granted(const std::string& principal, const std::string& capability) const override {
        return principal == "admin-ai" && capability == "nova.cli.bridge";
    }
};

#if !defined(_WIN32)
namespace ci = nexus::core::interface;
namespace cp = nexus::core::platform;
namespace ae = nexus::app::engine;
namespace store = nexus::app::store;

// Use the production app entry and wire protocol. Each side opens its own
// store, so the same exclusive lock applies as in separate processes.
struct L6Server {
    cp::Handle core_end, app_end;
    ci::Session session{ci::Role::core};
    NexusAppRunOptions options{};
    std::thread worker;
    int result = -1;
    int opening = 0;  // how often it said that it opens its store
    std::string refused;  // why it cannot, as it said it on the connection

    ~L6Server() { finish(); }

    void finish() {
        core_end.reset();
        if (worker.joinable()) worker.join();
    }

    bool start(const ae::EngineConfig& config, bool replacement) {
        if (!cp::local_pair(core_end, app_end).ok()) return false;
        options.struct_size = sizeof(options);
        options.abi_version = NEXUS_APP_ABI_VERSION;
        options.connection_handle = app_end.get();
        if (replacement) options.flags |= NEXUS_APP_FLAG_EXPECT_HANDOVER;
        worker = std::thread([this, config] {
            result = ae::run_unified_l6_side(ci::Side::server, &options, config);
            app_end.reset();
        });
        ci::Hello hello{};
        return session.accept_hello(core_end, hello).ok() && hello.side == ci::Side::server;
    }

    bool receive(ci::MessageKind kind, ci::Message& message, bool want_opening = false) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < deadline) {
            bool got = false;
            if (!session.poll_recv(core_end, message, got).ok()) return false;
            // The server's greeting on the channel for secrets and sign-ins comes when it will (app/signin/private_link.h).
            if (got && message.kind == ci::MessageKind::channel && message.channel.name == "app.pair.sync.private") continue;
            if (got && message.kind == ci::MessageKind::channel && message.channel.name == ci::kOpeningChannel) {
                if (message.channel.op == ci::ChannelOp::close) {
                    refused = message.channel.reason;
                    continue;
                }
                ++opening;
                if (want_opening) return true;
                continue;
            }
            if (got && message.kind != kind) {
                std::fprintf(stderr, "engine_bridge_test.cpp: message kind %d (channel '%s') came, not %d\n",
                             static_cast<int>(message.kind), message.channel.name.c_str(), static_cast<int>(kind));
            }
            if (got) return message.kind == kind;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }
};

// Names the step of check_l6_handover that did not hold, so a failure says which one.
bool l6_step_failed(int line) {
    std::fprintf(stderr, "engine_bridge_test.cpp:%d: l6 handover step did not hold\n", line);
    return false;
}

class OpeningStore final : public store::MemFs {
public:
    store::Status lock(const std::string& dir, store::LockMode mode, std::unique_ptr<store::FileLock>& out) override {
        const auto status = MemFs::lock(dir, mode, out);
        if (status.is_ok() && mode == store::LockMode::Exclusive) {
            std::unique_lock<std::mutex> lock(mu_);
            acquired_ = true;
            changed_.notify_all();
            changed_.wait(lock, [this] { return released_; });
        }
        return status;
    }

    bool wait_for_writer() {
        std::unique_lock<std::mutex> lock(mu_);
        return changed_.wait_for(lock, std::chrono::seconds(5), [this] { return acquired_; });
    }

    void release_open() {
        {
            std::lock_guard<std::mutex> lock(mu_);
            released_ = true;
        }
        changed_.notify_all();
    }

private:
    std::mutex mu_;
    std::condition_variable changed_;
    bool acquired_ = false;
    bool released_ = false;
};

bool check_l6_close_while_opening(const fs::path& state) {
    OpeningStore opening_store;
    ae::EngineConfig cfg;
    cfg.state_dir = state.string();
    cfg.store_fs_override = &opening_store;
    cfg.vault_wrap_store = std::make_shared<nexus::app::vault::FileWrapKeyStore>(state.string() + "-vault-wrap");
    L6Server server;
    ci::Message message{};
    const bool opening = server.start(cfg, false) && opening_store.wait_for_writer() &&
                         server.receive(ci::MessageKind::channel, message, /*want_opening=*/true) &&
                         message.channel.name == ci::kOpeningChannel;
    server.core_end.reset();
    opening_store.release_open();
    server.finish();
    if (!opening || server.result != static_cast<int>(cp::Code::closed)) return l6_step_failed(__LINE__);

    L6Server reopened;
    if (!reopened.start(cfg, false) || !reopened.receive(ci::MessageKind::ready, message)) return l6_step_failed(__LINE__);
    reopened.finish();
    return reopened.result == 0;
}

bool check_l6_handover(const fs::path& state) {
    ae::EngineConfig cfg;
    cfg.state_dir = state.string();
    // The servers and the probe open one vault, so they share its seat keys' wrapping key (as the server's own
    // entry point would make it: beside the state dir, here inside this test's directory).
    cfg.vault_wrap_store = std::make_shared<nexus::app::vault::FileWrapKeyStore>(state.string() + "-vault-wrap");
    L6Server original, replacement;
    ci::Message reply{};
    if (!original.start(cfg, false) || !original.receive(ci::MessageKind::ready, reply) ||
        !replacement.start(cfg, true)) return l6_step_failed(__LINE__);

    // A replacement can negotiate while the incumbent still owns the writer.
    ae::UnifiedServerEngine probe(cfg);
    const auto blocked = probe.open();
    if (blocked.ok() || blocked.what.find("locked by another writer") == std::string::npos) return l6_step_failed(__LINE__);
    if (original.opening == 0) return l6_step_failed(__LINE__);
    {
        // A cold start says hello first, whatever its open does; a store another holds is a refusal, not the build's fault.
        L6Server second;
        if (!second.start(cfg, false) || second.receive(ci::MessageKind::ready, reply) || second.opening == 0)
            return l6_step_failed(__LINE__);
        second.finish();
        if (second.result != ci::kOpenRefusedExit) return l6_step_failed(__LINE__);
        // So is a state directory that is none: said after the hello, never a failed start. A roster that does not read is no
        // refusal at all.
        ae::EngineConfig nowhere = cfg;
        nowhere.state_dir = "not/absolute";
        ae::EngineConfig typo = cfg;
        typo.state_dir = state.string() + "-typo";
        fs::create_directories(typo.state_dir + "/nexus-config");
        std::ofstream(typo.state_dir + "/nexus-config/ais.json") << "{\"version\":2,\"ais\":[";
        // A damaged snapshot too: the data, and no build's fault.
        ae::EngineConfig hurt = cfg;
        hurt.state_dir = state.string() + "-snapshot";
        fs::create_directories(hurt.state_dir + "/store");
        {
            namespace store = nexus::app::store;
            const auto files = store::make_os_fs();
            std::unique_ptr<store::Store> one;
            if (!store::Store::open(*files, hurt.state_dir + "/store", {}, one).is_ok() ||
                !one->transact([](store::Transaction& tx) { return tx.put("k", "a", store::Bytes{1}); }).is_ok() ||
                !one->compact().is_ok() || !one->close().is_ok()) return l6_step_failed(__LINE__);
            std::fstream at(hurt.state_dir + "/store/snapshot", std::ios::in | std::ios::out | std::ios::binary);
            at.seekp(40);
            at.put('\x7f');
        }
        L6Server fifth;
        if (!fifth.start(hurt, false) || fifth.receive(ci::MessageKind::ready, reply)) return l6_step_failed(__LINE__);
        fifth.finish();
        if (fifth.result != ci::kOpenRefusedExit || fifth.refused.find("the snapshot is damaged") == std::string::npos)
            return l6_step_failed(__LINE__);
        L6Server third, fourth;
        if (!third.start(nowhere, false) || third.receive(ci::MessageKind::ready, reply)) return l6_step_failed(__LINE__);
        third.finish();
        if (third.result != ci::kOpenRefusedExit || third.options.error_buf[0] == '\0') return l6_step_failed(__LINE__);
        if (!fourth.start(typo, false) || !fourth.receive(ci::MessageKind::ready, reply)) return l6_step_failed(__LINE__);
        fourth.finish();
        if (fourth.result != 0) return l6_step_failed(__LINE__);
    }

    ci::Message drain{};
    drain.kind = ci::MessageKind::channel;
    drain.channel = {ci::ChannelOp::data, 1, "nexus.runtime.drain", {}, {}};
    // A refused drain must leave both the writer and the channel usable.
    drain.channel.payload = {1};
    if (!original.session.send(original.core_end, drain).ok() ||
        !original.receive(ci::MessageKind::channel, reply) ||
        reply.channel.op != ci::ChannelOp::close || reply.channel.name != drain.channel.name ||
        reply.channel.id != drain.channel.id || reply.channel.reason.empty() || probe.open().ok()) return l6_step_failed(__LINE__);
    ci::Message heartbeat{};
    heartbeat.kind = ci::MessageKind::heartbeat;
    heartbeat.heartbeat = {ci::Side::server, 42};
    if (!original.session.send(original.core_end, heartbeat).ok() ||
        !original.receive(ci::MessageKind::heartbeat, reply) || reply.heartbeat.round != 42) return l6_step_failed(__LINE__);
    drain.channel.payload.clear();
    ci::Message handover{};
    if (!original.session.send(original.core_end, drain).ok() ||
        !original.receive(ci::MessageKind::handover, handover) ||
        handover.handover.payload.empty() || handover.handover.generation != 1) return l6_step_failed(__LINE__);

    // Deliberately do not join the original before delivering its frame.
    if (!replacement.session.send(replacement.core_end, handover).ok() ||
        !replacement.receive(ci::MessageKind::ready, reply)) return l6_step_failed(__LINE__);
    original.finish();
    if (original.result != 0) {
        std::fprintf(stderr, "engine_bridge_test.cpp: the first server ended with %d: %s\n", original.result, original.options.error_buf);
        return l6_step_failed(__LINE__);
    }

    // A stale frame cannot displace the new writer. A refused candidate
    // must report why the transfer failed and never acknowledge readiness.
    L6Server stale;
    if (!stale.start(cfg, true) || !stale.session.send(stale.core_end, handover).ok() ||
        stale.receive(ci::MessageKind::ready, reply)) {
        std::fprintf(stderr, "engine_bridge_test.cpp: the second server ended with %d: %s; the third: %d %s\n", replacement.result,
                     replacement.options.error_buf, stale.result, stale.options.error_buf);
        return l6_step_failed(__LINE__);
    }
    stale.finish();
    const std::string error = stale.options.error_buf;
    if (stale.result == 0 || error.find("could not adopt writer") == std::string::npos ||
        error.find("locked by another writer") == std::string::npos) return l6_step_failed(__LINE__);

    ci::Message next{};
    if (!replacement.session.send(replacement.core_end, drain).ok() ||
        !replacement.receive(ci::MessageKind::handover, next) ||
        next.handover.generation != 2 || next.handover.payload.empty()) return l6_step_failed(__LINE__);
    replacement.finish();
    if (replacement.result != 0) return l6_step_failed(__LINE__);

    // Crash recovery has no predecessor snapshot. Only an explicitly empty
    // frame allows recovery from the store. Corrupt snapshots still fail.
    L6Server corrupt;
    next.handover.payload = {1};
    if (!corrupt.start(cfg, true) || !corrupt.session.send(corrupt.core_end, next).ok() ||
        corrupt.receive(ci::MessageKind::ready, reply)) return l6_step_failed(__LINE__);
    corrupt.finish();
    if (corrupt.result == 0 ||
        std::string(corrupt.options.error_buf).find("cursor handover too short") == std::string::npos) return l6_step_failed(__LINE__);

    L6Server recovery;
    next.handover.payload.clear();
    if (!recovery.start(cfg, true) || !recovery.session.send(recovery.core_end, next).ok() ||
        !recovery.receive(ci::MessageKind::ready, reply) || probe.open().ok() ||
        !recovery.session.send(recovery.core_end, drain).ok() ||
        !recovery.receive(ci::MessageKind::handover, reply) || reply.handover.payload.empty()) return l6_step_failed(__LINE__);
    recovery.finish();
    if (recovery.result != 0 || !probe.open().ok()) return l6_step_failed(__LINE__);
    return true;
}

void check_driver_handover(nexus::app::engine::UnifiedServerEngine& before,
                           const nexus::app::engine::EngineConfig& config, nexus::app::bus::Clock& clock) {
    namespace drivers = nexus::app::drivers;
    const fs::path child = fs::path(config.state_dir) / "handover-driver";
    {
        std::ofstream script(child);
        script << R"SH(#!/bin/sh
turn=0
while IFS= read -r line; do
    case "$line" in
        *'"kind":"send"'*)
            turn=$((turn + 1))
            printf '{"kind":"text","turn":%s,"delta":"driver reply %s"}\n' "$turn" "$turn"
            printf '{"kind":"done","turn":%s,"outcome":"ok"}\n' "$turn"
            ;;
    esac
done
)SH";
    }
    if (::chmod(child.c_str(), 0700) != 0) {
        CHECK(false && "prepare driver fixture");
        return;
    }

    drivers::SessionConfig session;
    session.session_id = "99";
    session.ai_name = "pat-ai-2";  // The current vault seat authorizes this test harness.
    session.harness = drivers::Harness::Mock;
    session.binary = child.string();
    session.project_dir = config.state_dir;
    const auto created = before.drivers().create_or_update_session(session);
    const auto started = created.is_ok() ? before.drivers().start_driver(session.session_id) : created;
    if (!created.is_ok() || !started.is_ok()) {
        std::fprintf(stderr, "engine_bridge_test.cpp: %s refused: %s\n",
                     created.is_ok() ? "start_driver" : "create_or_update_session", started.message().c_str());
        CHECK(false && "start real driver as the configured admin");
        return;
    }

    const auto complete_turn = [&](drivers::DriverSessionManager& manager, const char* prompt, const char* reply) {
        const auto* snapshot = manager.session(session.session_id);
        if (!snapshot) return false;
        // On failure, say what the session looked like, so a flake names its cause.
        const auto said = [&](const char* what, const std::string& why) {
            std::fprintf(stderr, "engine_bridge_test.cpp: turn \"%s\": %s%s%s; open_turn %llu, alive %d, down %d, "
                         "exit %d, error \"%s\", transcript:", prompt, what, why.empty() ? "" : ": ", why.c_str(),
                         static_cast<unsigned long long>(snapshot->open_turn), snapshot->driver_alive ? 1 : 0,
                         snapshot->driver_down ? 1 : 0, snapshot->last_exit_status.value_or(-1),
                         snapshot->last_error_message.c_str());
            for (const auto& item : snapshot->transcript) std::fprintf(stderr, " [%s]", item.text.c_str());
            std::fprintf(stderr, "\n");
            return false;
        };
        const auto submitted = manager.submit_prompt(session.session_id, prompt, nullptr, false);
        if (!submitted.is_ok()) return said("submit refused", submitted.message());
        for (int i = 0; i < 50 && snapshot->open_turn != 0; ++i) {
            const auto polled = manager.poll_session(session.session_id, 50, clock.now_ms());
            if (!polled.is_ok()) return said("poll refused", polled.message());
        }
        if (snapshot->open_turn != 0) return said("no answer in 50 polls", "");
        if (std::count_if(snapshot->transcript.begin(), snapshot->transcript.end(),
                          [&](const auto& item) { return item.text == reply; }) != 1) {
            return said("reply not once in the transcript", reply);
        }
        return true;
    };
    if (!complete_turn(before.drivers(), "before handover", "driver reply 1")) {
        CHECK(false && "receive first real driver reply");
        return;
    }
    const auto pid = before.drivers().driver_pid(session.session_id);
    CHECK(pid > 0);
    // Swap row 3.10: the drain waits for an open turn and keeps its driver (an idle one it would stop).
    std::vector<std::uint8_t> cursor{1};
    CHECK(before.drivers().submit_prompt(session.session_id, "held open", nullptr, false).is_ok());
    const auto refused = before.save_handover(cursor);
    CHECK(refused.code == cp::Code::busy && cursor.empty());
    CHECK(before.is_open() && before.drivers().driver_pid(session.session_id) == pid);
    {
        const auto* open = before.drivers().session(session.session_id);
        for (int i = 0; i < 50 && open && open->open_turn != 0; ++i) {
            CHECK(before.drivers().poll_session(session.session_id, 50, clock.now_ms()).is_ok());
        }
        CHECK(open && open->open_turn == 0);
    }
    std::map<std::string, drivers::HandoverProcessState> live_drivers;
    if (!before.drivers().detach_session_for_handover(session.session_id, live_drivers[session.session_id]).is_ok()) {
        CHECK(false && "detach the real driver");
        return;
    }
    CHECK(before.drivers().driver_pid(session.session_id) == -1);
    CHECK(before.save_handover(cursor).ok() && !cursor.empty());
    before.close();

    nexus::app::engine::UnifiedServerEngine after(config);
    if (!after.open(false, &live_drivers).ok()) {
        CHECK(false && "open engine with transferred driver");
        return;
    }
    const auto* adopted = after.drivers().session(session.session_id);
    CHECK(adopted && adopted->driver_alive && !adopted->driver_down && adopted->return_owed == 0);
    CHECK(after.drivers().driver_pid(session.session_id) == pid);
    CHECK(complete_turn(after.drivers(), "after handover", "driver reply 3"));
    CHECK(after.drivers().driver_pid(session.session_id) == pid);

    after.close();
    CHECK(!after.is_open());
    CHECK(::kill(pid, 0) == -1 && errno == ESRCH);

    nexus::app::engine::UnifiedServerEngine recovered(config);
    if (!recovered.open(true).ok()) {
        CHECK(false && "reopen released store after shutdown");
        return;
    }
    const auto* stopped = recovered.drivers().session(session.session_id);
    // An ordinary stop saw its idle driver end: the session is not down, and its AI is told nothing.
    CHECK(stopped && !stopped->driver_alive && !stopped->durable_live && !stopped->driver_down &&
          stopped->return_owed == 0 && stopped->ended.empty());
    CHECK(recovered.drivers().driver_pid(session.session_id) == -1);
    CHECK(recovered.save_handover(cursor).ok() && !cursor.empty());
    if (stopped) {
        CHECK(std::count_if(stopped->transcript.begin(), stopped->transcript.end(),
                           [](const auto& item) { return item.text == "driver reply 3"; }) == 1);
    }
}
#endif

}  // namespace

int main() {
#if defined(_WIN32)
    std::printf("app_engine_bridge_test: skipped on Windows\n");
    return 0;
#else
    const fs::path root = fs::temp_directory_path() / ("nexus-engine-bridge-test-" + std::to_string(::getpid()));
    const fs::path state_dir = root / "state";
    const fs::path bin_dir = root / "bin";
    fs::remove_all(root);
    fs::create_directories(state_dir);
    fs::create_directories(bin_dir);

    // Fake nova-bus script that emits one line, closes stdout/stderr, then hangs for 10s.
    const fs::path fake_tool = bin_dir / "nova-bus";
    {
        std::ofstream out(fake_tool);
        out << "#!/bin/sh\n"
            << "echo quiet-now\n"
            << "exec 1>&- 2>&-\n"
            << "sleep 10\n";
    }
    ::chmod(fake_tool.c_str(), 0755);

    CHECK(check_l6_close_while_opening(state_dir / "l6-open-stop"));
    CHECK(check_l6_handover(state_dir / "l6-swap"));
#if !defined(_WIN32)
    // The L6 server side turned core files off for this process (app/engine/no_core_dumps.h; t-sp-later-vault).
    {
        struct rlimit core {};
        CHECK(::getrlimit(RLIMIT_CORE, &core) == 0 && core.rlim_cur == 0 && core.rlim_max == 0);
#if defined(__linux__)
        CHECK(::prctl(PR_GET_DUMPABLE, 0, 0, 0, 0) == 0);
#endif
    }
#endif

    // Failure after acquiring the store lock must release it on return.
    {
        nexus::app::engine::EngineConfig cfg;
        cfg.state_dir = (state_dir / "failed-open").string();
        auto invalid = cfg;
        invalid.initial_grants = {{"", "admin"}};
        nexus::app::engine::UnifiedServerEngine failed(invalid);
        const auto status = failed.open();
        CHECK(!status.ok() && status.what.find("grant_capability") != std::string::npos);

        nexus::app::engine::UnifiedServerEngine replacement(cfg);
        CHECK(replacement.open().ok());
    }

    auto write_bridge_roster = [](const fs::path& sdir) {
        fs::create_directories(sdir / "nexus-config");
        {
            std::ofstream out(sdir / "nexus-config" / "accounts.json", std::ios::binary);
            out << R"({"version":3,"owner":"pat","accounts":[{"name":"pat-work","provider":"claude","billing":"subscription"}]})";
        }
        {
            std::ofstream out(sdir / "nexus-config" / "ais.json", std::ios::binary);
            out << R"({"version":2,"ais":[{"name":"untrusted-ai","accounts":["pat-work"],"default":"pat-work","admin":false},)"
                << R"({"name":"admin-ai","accounts":["pat-work"],"default":"pat-work","admin":true}]})";
        }
    };
    auto call_bridge_async = [](nexus::app::engine::UnifiedServerEngine& eng,
                                nexus::app::engine::AsyncConnectionTag conn,
                                const std::string& caller,
                                std::string_view req_json,
                                std::chrono::milliseconds wait = std::chrono::seconds(5)) -> std::string {
        std::optional<std::string> async_reply;
        const std::string imm = eng.handle_rpc_async(
            caller, req_json, conn, [&](std::string r) { async_reply = std::move(r); });
        if (!imm.empty()) return imm;
        // The wait outlasts the engine's bridge bound, so the bridge's own answer (a timeout included) is read.
        const auto deadline = std::chrono::steady_clock::now() + wait;
        while (!async_reply.has_value() && std::chrono::steady_clock::now() < deadline) {
            eng.wait_for_async_wakeup(10);
            (void)eng.check_async_deadlines();
            (void)eng.drain_async_completions();
        }
        return async_reply.value_or(std::string{});
    };
    ::chmod(bin_dir.c_str(), 0755);

    // 1. Default EngineConfig (bridge_caps == nullptr): MUST fail closed without spawning!
    {
        write_bridge_roster(state_dir / "s1");
        nexus::app::engine::EngineConfig cfg;
        cfg.state_dir = (state_dir / "s1").string();
        cfg.day1_bridge_nova_clis = true;
        cfg.nova_bin_dir = bin_dir.string();
        cfg.bridge_deadline_ms = 500;
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());
        const auto conn = eng.open_async_connection(1);

        const auto t0 = std::chrono::steady_clock::now();
        const std::string resp = call_bridge_async(
            eng, conn, "untrusted-ai", R"({"op":"nova.cli.bridge","tool":"nova-bus","args":["who"]})");
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0).count();
        CHECK(resp.find("\"ok\":false") != std::string::npos);
        CHECK(resp.find("capability") != std::string::npos);
        CHECK(ms < 1500);
        eng.close();
    }

    // 2. With BridgeCaps: synchronous handle_rpc refused; async untrusted-ai refused, admin-ai allowed & hanging tool killed at deadline.
    {
        write_bridge_roster(state_dir / "s2");
        BridgeCaps caps;
        nexus::app::engine::EngineConfig cfg;
        cfg.state_dir = (state_dir / "s2").string();
        cfg.day1_bridge_nova_clis = true;
        cfg.nova_bin_dir = bin_dir.string();
        cfg.bridge_caps = &caps;
        cfg.bridge_deadline_ms = 500;
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());
        const auto conn = eng.open_async_connection(2);

        const std::string sync_refused = eng.handle_rpc(
            "admin-ai", R"({"op":"nova.cli.bridge","tool":"nova-bus","args":["who"]})");
        CHECK(sync_refused.find("\"ok\":false") != std::string::npos);
        CHECK(sync_refused.find("requires async transport") != std::string::npos);

        const std::string denied = call_bridge_async(
            eng, conn, "untrusted-ai", R"({"op":"nova.cli.bridge","tool":"nova-bus","args":["who"]})");
        CHECK(denied.find("\"ok\":false") != std::string::npos);
        CHECK(denied.find("capability") != std::string::npos);

        const auto t0 = std::chrono::steady_clock::now();
        const std::string hung = call_bridge_async(
            eng, conn, "admin-ai", R"({"op":"nova.cli.bridge","tool":"nova-bus","args":["who"]})");
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0).count();
        CHECK(hung.find("\"ok\":false") != std::string::npos);
        CHECK(hung.find("\"timed_out\":true") != std::string::npos);
        CHECK(ms < 2500);
        eng.close();
    }

    // 3. Leader exits immediately after spawning a sleeping grandchild in the same process group:
    //    bridge MUST kill the whole process group on exit so the grandchild does not survive!
    //    The leader exits at once, so the deadline is only a bound: 500 ms (above) was shorter than a
    //    loaded macOS runner takes to start the shell, which then was killed by the deadline before it
    //    wrote the grandchild's pid. The answer must not be a timeout: that kill is not the one tested.
    //    10 s stays well inside ctest's 30 s TIMEOUT, so a hang still prints what the bridge answered.
    {
        write_bridge_roster(state_dir / "s3");
        BridgeCaps caps;
        nexus::app::engine::EngineConfig cfg;
        cfg.state_dir = (state_dir / "s3").string();
        cfg.day1_bridge_nova_clis = true;
        cfg.nova_bin_dir = bin_dir.string();
        cfg.bridge_caps = &caps;
        cfg.bridge_deadline_ms = 10'000;
        // Written before the server starts: a helper is pinned then, and one that comes later is not run.
        const fs::path gc_pid_file = root / "grandchild.pid";
        const fs::path fake_gc_tool = bin_dir / "nova-cairn";
        {
            std::ofstream out(fake_gc_tool);
            out << "#!/bin/sh\n"
                << "sleep 30 </dev/null >/dev/null 2>&1 &\n"
                << "echo $! > \"" << gc_pid_file.string() << "\"\n"
                << "exit 0\n";
        }
        ::chmod(fake_gc_tool.c_str(), 0755);

        nexus::app::engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());
        const auto conn = eng.open_async_connection(3);

        const std::string gc_resp = call_bridge_async(
            eng, conn, "admin-ai", R"({"op":"nova.cli.bridge","tool":"nova-cairn","args":[]})",
            std::chrono::seconds(12));
        CHECK(gc_resp.find("\"bridged_tool\":\"nova-cairn\"") != std::string::npos);
        CHECK(gc_resp.find("\"timed_out\":false") != std::string::npos);

        pid_t gc_pid = 0;
        {
            std::ifstream in(gc_pid_file);
            long long raw_pid = 0;
            if (in >> raw_pid) gc_pid = static_cast<pid_t>(raw_pid);
        }
        if (gc_pid <= 1) std::fprintf(stderr, "engine_bridge_test.cpp: no grandchild pid; bridge answered %s\n", gc_resp.c_str());
        CHECK(gc_pid > 1);
        bool gc_dead = false;
        for (int i = 0; i < 40; ++i) {
            if (::kill(gc_pid, 0) != 0 && errno == ESRCH) {
                gc_dead = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (!gc_dead && gc_pid > 1) {
            (void)::kill(gc_pid, SIGKILL);
        }
        CHECK(gc_dead);
        eng.close();
    }

    fs::remove_all(root);

    // Fresh roster: configured names register vault, bus, cursor, and wall seats. No personal-name fallback.
    {
        const fs::path roster_root = fs::temp_directory_path() / ("nexus-engine-roster-test-" + std::to_string(::getpid()));
        fs::remove_all(roster_root);
        const fs::path state = roster_root / "state";
        fs::create_directories(state / "nexus-config");
        const std::string accounts =
            "{\"version\":3,\"owner\":\"pat\",\"accounts\":[{\"name\":\"pat-work\",\"provider\":\"claude\",\"billing\":\"subscription\"}]}";
        const std::string ais =
            "{\"version\":2,\"ais\":[{\"name\":\"pat-ai-1\",\"accounts\":[\"pat-work\"],\"default\":\"pat-work\",\"admin\":false},"
            "{\"name\":\"pat-ai-2\",\"accounts\":[\"pat-work\"],\"admin\":true}]}";
        {
            std::ofstream out(state / "nexus-config" / "accounts.json", std::ios::binary);
            out << accounts;
        }
        {
            std::ofstream out(state / "nexus-config" / "ais.json", std::ios::binary);
            out << ais;
        }
        nexus::app::bus::ManualClock clock(1'700'000'000'000ull);
        nexus::app::engine::EngineConfig cfg;
        cfg.state_dir = state.string();
        cfg.clock_override = &clock;
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        const auto opened = eng.open();
        CHECK(opened.ok());
        if (!opened.ok()) {
            std::fprintf(stderr, "roster open failed: %s\n", opened.what.c_str());
        } else {
            CHECK(eng.transport_caller() == "pat");
            CHECK(eng.roster_org().empty());
            CHECK(eng.roster_owner() == "pat");
            CHECK(eng.broker().directory().owner == "pat");
            const auto* first = eng.vault().find_seat("pat-ai-1");
            const auto* second = eng.vault().find_seat("pat-ai-2");
            const auto* server = eng.vault().find_seat("server");
            CHECK(first != nullptr && !first->is_admin && !first->is_server);
            CHECK(second != nullptr && second->is_admin);
            CHECK(server != nullptr && server->is_server && !server->is_admin);
            const std::string who = eng.bus().who();
            CHECK(who.find("pat-ai-1") != std::string::npos);
            CHECK(who.find("pat-ai-2") != std::string::npos);
            CHECK(who.find("emma") == std::string::npos);
            CHECK(who.find("rowan") == std::string::npos);
            CHECK(fs::is_directory(state / "work" / "pat-ai-1"));
            CHECK(fs::is_directory(state / "work" / "pat-ai-2"));
            CHECK(!fs::exists(state / "work" / "emma"));
            CHECK(eng.active_wall_plan().resolved_cwd.find("pat-ai-2") != std::string::npos);
            CHECK(eng.active_wall_plan().resolved_cwd.find("emma") == std::string::npos);
            CHECK(eng.cursor_engine().record_for(1).has_value());
            const std::string init = eng.handle_rpc(
                "pat-ai-1", "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{}}");
            CHECK(init.find("pat-ai-1") != std::string::npos);
            CHECK(init.find("\"owner\":\"pat\"") != std::string::npos || init.find("pat") != std::string::npos);
            CHECK(init.find("emma") == std::string::npos);
            const std::string missing = eng.handle_rpc("", "{\"op\":\"bus.status\"}");
            CHECK(missing.find("REFUSED: missing caller identity") != std::string::npos);
            const std::string stranger = eng.handle_rpc("stranger-ai", "{\"op\":\"bus.status\"}");
            CHECK(stranger.find("REFUSED: caller is not a configured seat") != std::string::npos);
            const std::string no_to = eng.handle_rpc("pat-ai-1", "{\"op\":\"bus.send\",\"subject\":\"x\"}");
            CHECK(no_to.find("REFUSED: missing recipient") != std::string::npos);
            check_driver_handover(eng, cfg, clock);
            eng.close();
        }

        const fs::path marked = roster_root / "marked";
        fs::create_directories(marked / "nexus-config");
        {
            std::ofstream out(marked / "nexus-config" / "accounts.json", std::ios::binary);
            out << accounts;
        }
        {
            std::ofstream out(marked / "nexus-config" / "ais.json", std::ios::binary);
            out << "{\"version\":2,\"ais\":[{\"name\":\"pat-ai-1\",\"accounts\":[\"pat-work\"],\"admin\":false},"
                << "{\"name\":\"pat-ai-2\",\"accounts\":[\"pat-work\"],\"admin\":true}]}";
        }
        nexus::app::engine::EngineConfig marked_cfg;
        marked_cfg.state_dir = marked.string();
        marked_cfg.clock_override = &clock;
        nexus::app::engine::UnifiedServerEngine marked_eng(marked_cfg);
        CHECK(marked_eng.open().ok());
        CHECK(marked_eng.transport_caller() == "pat");
        CHECK(marked_eng.roster_org().empty());
        const auto* marked_first = marked_eng.vault().find_seat("pat-ai-1");
        const auto* marked_second = marked_eng.vault().find_seat("pat-ai-2");
        CHECK(marked_first != nullptr && !marked_first->is_admin);
        CHECK(marked_second != nullptr && marked_second->is_admin);
        marked_eng.close();

        const fs::path corrupt = roster_root / "corrupt";
        fs::create_directories(corrupt / "nexus-config");
        {
            std::ofstream out(corrupt / "nexus-config" / "accounts.json", std::ios::binary);
            out << accounts;
        }
        {
            std::ofstream out(corrupt / "nexus-config" / "ais.json", std::ios::binary);
            out << "{";
        }
        nexus::app::engine::EngineConfig bad_cfg;
        bad_cfg.state_dir = corrupt.string();
        bad_cfg.clock_override = &clock;
        nexus::app::engine::UnifiedServerEngine bad_eng(bad_cfg);
        const auto bad_opened = bad_eng.open();
        CHECK(bad_opened.ok());
        if (bad_opened.ok()) {
            CHECK(!bad_eng.has_configured_roster());
            CHECK(bad_eng.vault().find_seat("pat-ai-1") == nullptr);
            CHECK(bad_eng.vault().find_seat("pat-ai-2") == nullptr);
            bad_eng.close();
        }

        const fs::path noadmin = roster_root / "noadmin";
        fs::create_directories(noadmin / "nexus-config");
        {
            std::ofstream out(noadmin / "nexus-config" / "accounts.json", std::ios::binary);
            out << accounts;
        }
        {
            std::ofstream out(noadmin / "nexus-config" / "ais.json", std::ios::binary);
            out << R"({"version":2,"ais":[{"name":"pat-ai-1","accounts":["pat-work"],"admin":false}]})";
        }
        nexus::app::engine::EngineConfig noadmin_cfg;
        noadmin_cfg.state_dir = noadmin.string();
        noadmin_cfg.clock_override = &clock;
        nexus::app::engine::UnifiedServerEngine noadmin_eng(noadmin_cfg);
        const auto noadmin_opened = noadmin_eng.open();
        CHECK(noadmin_opened.ok());
        if (noadmin_opened.ok()) {
            const auto* seat = noadmin_eng.vault().find_seat("pat-ai-1");
            CHECK(seat != nullptr && !seat->is_admin);
            CHECK(!noadmin_eng.seat_is_admin("pat-ai-1"));
            noadmin_eng.close();
        }

        const fs::path emptyais = roster_root / "emptyais";
        fs::create_directories(emptyais / "nexus-config");
        {
            std::ofstream out(emptyais / "nexus-config" / "accounts.json", std::ios::binary);
            out << accounts;
        }
        {
            std::ofstream out(emptyais / "nexus-config" / "ais.json", std::ios::binary);
            out << R"({"version":2,"ais":[]})";
        }
        nexus::app::engine::EngineConfig empty_cfg;
        empty_cfg.state_dir = emptyais.string();
        empty_cfg.clock_override = &clock;
        nexus::app::engine::UnifiedServerEngine empty_eng(empty_cfg);
        const auto empty_opened = empty_eng.open();
        CHECK(empty_opened.ok());
        if (empty_opened.ok()) {
            CHECK(!empty_eng.has_configured_roster());
            CHECK(empty_eng.vault().find_seat("pat-ai-1") == nullptr);
            empty_eng.close();
        }

        const fs::path osowner = roster_root / "osowner";
        fs::create_directories(osowner / "nexus-config");
        {
            std::ofstream out(osowner / "nexus-config" / "accounts.json", std::ios::binary);
            out << R"({"version":3,"accounts":[{"name":"pat-work","provider":"claude","billing":"subscription"}]})";
        }
        {
            std::ofstream out(osowner / "nexus-config" / "ais.json", std::ios::binary);
            out << R"({"version":2,"ais":[{"name":"pat-ai-1","accounts":["pat-work"],"admin":true}]})";
        }
        struct stat st {};
        CHECK(::stat(osowner.c_str(), &st) == 0);
        const passwd* pw = ::getpwuid(st.st_uid);
        CHECK(pw != nullptr && pw->pw_name != nullptr && pw->pw_name[0] != '\0');
        nexus::app::engine::EngineConfig os_cfg;
        os_cfg.state_dir = osowner.string();
        os_cfg.clock_override = &clock;
        nexus::app::engine::UnifiedServerEngine os_eng(os_cfg);
        const auto os_opened = os_eng.open();
        CHECK(os_opened.ok());
        if (os_opened.ok() && pw != nullptr && pw->pw_name != nullptr) {
            CHECK(os_eng.transport_caller() == pw->pw_name);
            CHECK(os_eng.roster_owner() == pw->pw_name);
            CHECK(os_eng.transport_caller() != "pat-ai-1");
            os_eng.close();
        }

        fs::remove_all(roster_root);
    }

    std::printf("app_engine_bridge_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
#endif
}
