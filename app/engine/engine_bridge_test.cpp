// Red-first / regression tests for handle_rpc op "nova.cli.bridge" (PR #1249 follow-up):
//   1. Non-capable caller MUST be refused (fail closed without spawning).
//   2. Hanging bridged tool (stays up after stdout goes quiet) MUST be killed at deadline; the tool runs as an async
//      job off the engine's loop, answered later, and a stopped seat cancels it.
#include "app/engine/engine.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <string>

#if !defined(_WIN32)
#include <cerrno>
#include <csignal>
#include <pwd.h>
#include <sys/stat.h>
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

// Use the production app entry and wire protocol. Each side opens its own
// store, so the same exclusive lock applies as in separate processes.
struct L6Server {
    cp::Handle core_end, app_end;
    ci::Session session{ci::Role::core};
    NexusAppRunOptions options{};
    std::thread worker;
    int result = -1;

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

    bool receive(ci::MessageKind kind, ci::Message& message) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < deadline) {
            bool got = false;
            if (!session.poll_recv(core_end, message, got).ok()) return false;
            if (got) return message.kind == kind;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }
};

// Calls nova.cli.bridge as the transport does (handle_rpc_async, with a reply) and pumps the engine's async
// completions on this thread until the answer comes, at most `bound`. `deferred` says the call returned at once with
// no answer (the tool runs as an async job, off the loop); `in_flight` that the engine then had the job running or its
// answer waiting (answers are delivered only by drain_async_completions, on the loop's thread). "" if none came.
std::string bridge_call(ae::UnifiedServerEngine& eng, const char* caller, const char* request,
                        std::chrono::milliseconds bound, bool& deferred, bool* in_flight = nullptr) {
    auto answer = std::make_shared<std::optional<std::string>>();
    const std::string now = eng.handle_rpc_async(caller, request, {}, [answer](std::string r) { *answer = std::move(r); });
    deferred = now.empty() && !answer->has_value();
    if (!now.empty()) return now;
    if (in_flight) *in_flight = !eng.async_drain_refusal().empty();
    const auto end = std::chrono::steady_clock::now() + bound;
    while (!answer->has_value() && std::chrono::steady_clock::now() < end) {
        eng.async_jobs().wait_for_wakeup(20);
        (void)eng.drain_async_completions();
    }
    return answer->value_or("");
}

// Names the step of check_l6_handover that did not hold, so a failure says which one.
bool l6_step_failed(int line) {
    std::fprintf(stderr, "engine_bridge_test.cpp:%d: l6 handover step did not hold\n", line);
    return false;
}

bool check_l6_handover(const fs::path& state) {
    ae::EngineConfig cfg;
    cfg.state_dir = state.string();
    L6Server original, replacement;
    ci::Message reply{};
    if (!original.start(cfg, false) || !original.receive(ci::MessageKind::ready, reply) ||
        !replacement.start(cfg, true)) return l6_step_failed(__LINE__);

    // A replacement can negotiate while the incumbent still owns the writer.
    ae::UnifiedServerEngine probe(cfg);
    const auto blocked = probe.open();
    if (blocked.ok() || blocked.what.find("locked by another writer") == std::string::npos) return l6_step_failed(__LINE__);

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
    if (original.result != 0) return l6_step_failed(__LINE__);

    // A stale frame cannot displace the new writer. A refused candidate
    // must report why the transfer failed and never acknowledge readiness.
    L6Server stale;
    if (!stale.start(cfg, true) || !stale.session.send(stale.core_end, handover).ok() ||
        stale.receive(ci::MessageKind::ready, reply)) return l6_step_failed(__LINE__);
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
    std::vector<std::uint8_t> cursor{1};
    const auto refused = before.save_handover(cursor);
    CHECK(refused.code == cp::Code::busy && cursor.empty());
    CHECK(before.is_open() && before.drivers().driver_pid(session.session_id) == pid);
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
    CHECK(complete_turn(after.drivers(), "after handover", "driver reply 2"));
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
    CHECK(stopped && !stopped->driver_alive && stopped->driver_down && stopped->return_owed == 1);
    CHECK(recovered.drivers().driver_pid(session.session_id) == -1);
    CHECK(recovered.save_handover(cursor).ok() && !cursor.empty());
    if (stopped) {
        CHECK(std::count_if(stopped->transcript.begin(), stopped->transcript.end(),
                           [](const auto& item) { return item.text == "driver reply 2"; }) == 1);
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

    CHECK(check_l6_handover(state_dir / "l6-swap"));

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

    // 1. Default EngineConfig (bridge_caps == nullptr): MUST fail closed without spawning!
    {
        nexus::app::engine::EngineConfig cfg;
        cfg.state_dir = (state_dir / "s1").string();
        cfg.day1_bridge_nova_clis = true;
        cfg.nova_bin_dir = bin_dir.string();
        cfg.bridge_deadline_ms = 500;
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());

        const auto t0 = std::chrono::steady_clock::now();
        const std::string resp = eng.handle_rpc(
            "untrusted-ai", R"({"op":"nova.cli.bridge","tool":"nova-bus","args":["who"]})");
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0).count();
        CHECK(resp.find("\"ok\":false") != std::string::npos);
        CHECK(resp.find("capability") != std::string::npos);
        CHECK(ms < 1500);
        eng.close();
    }

    // 2. With BridgeCaps: untrusted-ai refused, admin-ai allowed & hanging tool killed at deadline.
    {
        BridgeCaps caps;
        nexus::app::engine::EngineConfig cfg;
        cfg.state_dir = (state_dir / "s2").string();
        cfg.day1_bridge_nova_clis = true;
        cfg.nova_bin_dir = bin_dir.string();
        cfg.bridge_caps = &caps;
        cfg.bridge_deadline_ms = 500;
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());

        const std::string denied = eng.handle_rpc(
            "untrusted-ai", R"({"op":"nova.cli.bridge","tool":"nova-bus","args":["who"]})");
        CHECK(denied.find("\"ok\":false") != std::string::npos);
        CHECK(denied.find("capability") != std::string::npos);

        // A caller with no reply cannot be answered later: refused, and nothing is spawned.
        const std::string sync_call = eng.handle_rpc(
            "admin-ai", R"({"op":"nova.cli.bridge","tool":"nova-bus","args":["who"]})");
        CHECK(sync_call.find("answers later") != std::string::npos);
        CHECK(eng.async_drain_refusal().empty());

        // The tool runs as an async job: the call returns at once, the job is in flight, and the engine answers
        // other calls meanwhile; the hanging tool is killed at its deadline and the answer says so.
        const auto t0 = std::chrono::steady_clock::now();
        bool deferred = false, in_flight = false;
        const std::string hung = bridge_call(eng, "admin-ai", R"({"op":"nova.cli.bridge","tool":"nova-bus","args":["who"]})",
                                             std::chrono::seconds(10), deferred, &in_flight);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0).count();
        CHECK(deferred && in_flight);
        CHECK(hung.find("\"ok\":false") != std::string::npos);
        CHECK(hung.find("\"timed_out\":true") != std::string::npos);
        CHECK(ms < 2500);
        CHECK(eng.async_drain_refusal().empty());
        eng.close();
    }

    // 2b. A stopped seat cancels its bridged tool: the tool's group is killed at once (not at its deadline), and the
    //     answer says it was stopped.
    {
        BridgeCaps caps;
        nexus::app::engine::EngineConfig cfg;
        cfg.state_dir = (state_dir / "s2b").string();
        cfg.day1_bridge_nova_clis = true;
        cfg.nova_bin_dir = bin_dir.string();
        cfg.bridge_caps = &caps;
        cfg.bridge_deadline_ms = 20'000;
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());

        const fs::path pid_file = root / "sprint.pid";
        {
            std::ofstream out(bin_dir / "nova-sprint");
            out << "#!/bin/sh\n"
                << "echo $$ > \"" << pid_file.string() << "\"\n"
                << "exec sleep 30\n";
        }
        ::chmod((bin_dir / "nova-sprint").c_str(), 0755);

        auto answer = std::make_shared<std::optional<std::string>>();
        const std::string now = eng.handle_rpc_async(
            "admin-ai", R"({"op":"nova.cli.bridge","tool":"nova-sprint","args":[]})", {},
            [answer](std::string r) { *answer = std::move(r); });
        CHECK(now.empty());
        pid_t pid = 0;
        for (const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
             pid <= 1 && std::chrono::steady_clock::now() < end;) {
            std::ifstream in(pid_file);
            long long raw = 0;
            if (in >> raw) pid = static_cast<pid_t>(raw);
            else std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(pid > 1);
        const auto t0 = std::chrono::steady_clock::now();
        eng.stop_ai_async_jobs("admin-ai");
        for (const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
             !answer->has_value() && std::chrono::steady_clock::now() < end;) {
            eng.async_jobs().wait_for_wakeup(20);
            (void)eng.drain_async_completions();
        }
        CHECK(answer->has_value() && (*answer)->find("STOPPED") != std::string::npos);
        bool dead = false;
        for (const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
             pid > 1 && !dead && std::chrono::steady_clock::now() < end;) {
            dead = ::kill(pid, 0) != 0 && errno == ESRCH;
            if (!dead) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(dead);
        CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(10));  // well before the 20 s deadline
        if (!dead && pid > 1) (void)::kill(pid, SIGKILL);
        eng.resume_ai_async_jobs("admin-ai");
        eng.close();
    }

    // 3. Leader exits immediately after spawning a sleeping grandchild in the same process group:
    //    bridge MUST kill the whole process group on exit so the grandchild does not survive!
    //    The leader exits at once, so the deadline is only a bound: 500 ms (above) was shorter than a
    //    loaded macOS runner takes to start the shell, which then was killed by the deadline before it
    //    wrote the grandchild's pid. The answer must not be a timeout: that kill is not the one tested.
    //    10 s stays well inside ctest's 30 s TIMEOUT, so a hang still prints what the bridge answered.
    {
        BridgeCaps caps;
        nexus::app::engine::EngineConfig cfg;
        cfg.state_dir = (state_dir / "s3").string();
        cfg.day1_bridge_nova_clis = true;
        cfg.nova_bin_dir = bin_dir.string();
        cfg.bridge_caps = &caps;
        cfg.bridge_deadline_ms = 10'000;
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());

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

        bool gc_deferred = false;
        const std::string gc_resp = bridge_call(eng, "admin-ai", R"({"op":"nova.cli.bridge","tool":"nova-cairn","args":[]})",
                                                std::chrono::seconds(15), gc_deferred);
        CHECK(gc_deferred);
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
        CHECK(!bad_eng.open().ok());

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
        CHECK(!noadmin_opened.ok());
        CHECK(noadmin_opened.what.find("admin") != std::string::npos);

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
        CHECK(!empty_opened.ok());
        CHECK(empty_opened.what.find("empty") != std::string::npos);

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
