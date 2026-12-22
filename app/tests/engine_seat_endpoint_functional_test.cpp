// Functional end-to-end test for Row 1.3 (t-sp-seat-endpoint):
//   1. Live AF_UNIX per-seat endpoints (parent is_child=false and child is_child=true): real client sockets
//      round-trip tools/list and deferred async tools/call with transport-bound (ai_name, session_id, is_child),
//      PID+seq unique socket leaf names, <state_dir>/mcp/<ai_name>/ep-<id> isolation, and <1ms poll wakeup.
//   2. Live socket EOF immediately cancels an in-flight deferred async job via on_async_connection_closed.
//   3. Live OS-walled driver end-to-end on BOTH Linux (Landlock+seccomp --dial-fd + SCM_RIGHTS via
//      <nexus-wall-exec> dial --fd <N>) AND macOS (Seatbelt sandbox-exec + /usr/bin/nc -U <mcp_socket>,
//      verifying another seat's MCP socket and state_dir/vault are blocked while own MCP socket succeeds).
#include "app/broker/json.h"
#include "app/drivers/json.h"
#include "app/drivers/process.h"
#include "app/engine/engine.h"
#include "app/engine/seat_endpoints.h"
#include "core/platform/platform.h"
#include "core/tests/check.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace {

#if !defined(_WIN32)

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace broker = nexus::app::broker;
namespace drivers = nexus::app::drivers;

void write_file(const fs::path& p, const std::string& content) {
    std::error_code ec;
    if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << content;
}

void setup_roster_dir(const fs::path& state_dir) {
    std::error_code ec;
    fs::remove_all(state_dir, ec);
    fs::create_directories(state_dir / "nexus-config", ec);
    write_file(state_dir / "nexus-config" / "accounts.json",
               R"({"version":3,"owner":"glenn","workspace_org":"robotgamedevelopers",)"
               R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    write_file(state_dir / "nexus-config" / "ais.json",
               R"({"version":2,"ais":[)"
               R"({"name":"emma","accounts":["fixture"],"admin":false},)"
               R"({"name":"rowan","accounts":["fixture"],"admin":true}]})");
}

int connect_unix_stream(const std::string& path) {
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof(addr.sun_path)) {
        ::close(fd);
        return -1;
    }
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    if (::connect(fd, reinterpret_cast<const struct sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

bool write_line_fd(int fd, const std::string& line) {
    std::string payload = line;
    if (payload.empty() || payload.back() != '\n') payload.push_back('\n');
    std::size_t off = 0;
    while (off < payload.size()) {
        const ssize_t n = ::write(fd, payload.data() + off, payload.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        off += static_cast<std::size_t>(n);
    }
    return true;
}

bool try_read_line_nonblocking(int fd, std::string& rx_buf, std::string& out_line) {
    const auto nl_existing = rx_buf.find('\n');
    if (nl_existing != std::string::npos) {
        out_line = rx_buf.substr(0, nl_existing);
        rx_buf.erase(0, nl_existing + 1);
        return true;
    }
    struct pollfd pfd{fd, POLLIN, 0};
    if (::poll(&pfd, 1, 0) > 0 && (pfd.revents & (POLLIN | POLLHUP)) != 0) {
        char tmp[4096];
        const ssize_t n = ::read(fd, tmp, sizeof(tmp));
        if (n > 0) {
            rx_buf.append(tmp, static_cast<std::size_t>(n));
        }
    }
    const auto nl = rx_buf.find('\n');
    if (nl != std::string::npos) {
        out_line = rx_buf.substr(0, nl);
        rx_buf.erase(0, nl + 1);
        return true;
    }
    return false;
}


class ManualTestClock final : public nexus::app::bus::Clock {
public:
    explicit ManualTestClock(std::uint64_t t) : now_(t) {}
    std::uint64_t now_ms() const override { return now_; }
    void advance_ms(std::uint64_t delta) { now_ += delta; }
private:
    std::uint64_t now_ = 0;
};

bool write_raw_nonblocking_all(int fd, std::string_view data, engine::UnifiedServerEngine& eng) {
    std::size_t off = 0;
    const int fl = ::fcntl(fd, F_GETFL);
    if (fl >= 0) (void)::fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    int spins = 0;
    while (off < data.size() && spins < 4000) {
        const ssize_t n = ::write(fd, data.data() + off, data.size() - off);
        if (n > 0) {
            off += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            eng.pump_seat_endpoints();
            ++spins;
            continue;
        }
        break;
    }
    if (fl >= 0) (void)::fcntl(fd, F_SETFL, fl);
    return off == data.size();
}

void test_per_endpoint_dos_bounds_backpressure_and_partial_line_timeout() {
    const unsigned long pid = static_cast<unsigned long>(::getpid());
    const fs::path root = fs::temp_directory_path() / ("nx_seat_ep_dos_" + std::to_string(pid));
    const fs::path state_dir = root / "state";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(state_dir / "nexus-config", ec);
    write_file(state_dir / "nexus-config" / "accounts.json",
               R"({"version":3,"owner":"glenn","workspace_org":"robotgamedevelopers",)"
               R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    // Both seats admin=true so both receive live AF_UNIX listening sockets on Linux and macOS.
    write_file(state_dir / "nexus-config" / "ais.json",
               R"({"version":2,"ais":[)"
               R"({"name":"seat_a","accounts":["fixture"],"admin":true},)"
               R"({"name":"seat_b","accounts":["fixture"],"admin":true}]})");

    fs::create_directories(root / "work" / "seat_a");
    fs::create_directories(root / "work" / "seat_b");
    fs::create_directories(root / "acct" / "seat_a");
    fs::create_directories(root / "acct" / "seat_b");
    fs::create_directories(root / "acct" / "agy_a");

    ManualTestClock clock(1000);
    drivers::MockProcessHost host;
    engine::EngineConfig cfg;
    cfg.state_dir = state_dir.string();
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    cfg.seat_endpoints_live_transport = true;

    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());

    std::size_t big_sync_calls = 0;
    const std::string big_chunk(512u * 1024u, 'B');
    engine::UnifiedServerEngine::ChildBatchHooks bhooks;
    bhooks.visible = [](const broker::CallerContext&) { return true; };
    bhooks.tool = [&](const broker::CallerContext& caller,
                      const broker::JsonValue&) -> std::optional<broker::BrokerInfraResult> {
        ++big_sync_calls;
        broker::BrokerInfraResult r;
        r.ok = true;
        r.text = "batch:" + caller.ai_name + ":" + caller.session_id + ":" +
                 (caller.is_child ? "child:" : "parent:") + big_chunk;
        r.capability = "nexus_child_batch";
        return r;
    };
    eng.set_child_batch_hooks(std::move(bhooks));

    drivers::SessionConfig sa;
    sa.session_id = "51";
    sa.ai_name = "seat_a";
    sa.harness = drivers::Harness::Claude;
    sa.binary = "/bin/sh";
    sa.account_home = (root / "acct" / "seat_a").string();
    sa.project_dir = (root / "work" / "seat_a").string();
    sa.include_project_tools = true;
    CHECK(eng.drivers().create_or_update_session(sa).is_ok());
    CHECK(eng.drivers().start_driver("51").is_ok());

    drivers::SessionConfig sb;
    sb.session_id = "52";
    sb.ai_name = "seat_b";
    sb.harness = drivers::Harness::Claude;
    sb.binary = "/bin/sh";
    sb.account_home = (root / "acct" / "seat_b").string();
    sb.project_dir = (root / "work" / "seat_b").string();
    sb.include_project_tools = true;
    CHECK(eng.drivers().create_or_update_session(sb).is_ok());
    CHECK(eng.drivers().start_driver("52").is_ok());

    const auto* mcp_a = eng.drivers().active_seat_mcp("51");
    const auto* mcp_b = eng.drivers().active_seat_mcp("52");
    CHECK(mcp_a != nullptr && mcp_b != nullptr);
    if (!mcp_a || !mcp_b) {
        eng.close();
        fs::remove_all(root, ec);
        return;
    }

    // ---- (a) Max 64 concurrent client streams per endpoint; excess shed cleanly; Seat B unaffected ----
    {
        std::vector<int> fds;
        for (int i = 0; i < 72; ++i) {
            const int cfd = connect_unix_stream(mcp_a->mcp_socket);
            if (cfd >= 0) fds.push_back(cfd);
            eng.pump_seat_endpoints();
        }
        for (int p = 0; p < 6; ++p) eng.pump_seat_endpoints();
        CHECK(fds.size() == 72u);
        CHECK(eng.seat_endpoints()->active_client_count("51", false) ==
              engine::SeatEndpointManager::kMaxClientsPerEndpoint);

        // Seat B connects and round-trips normally while Seat A is at its 64-client cap!
        const int b_fd = connect_unix_stream(mcp_b->mcp_socket);
        CHECK(b_fd >= 0);
        if (b_fd >= 0) {
            CHECK(write_line_fd(b_fd, R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})"));
            // Follow-up A over live wire: raw {"op": ...} refused even on admin seat_b!
            CHECK(write_line_fd(b_fd, R"({"op":"engine.status"})"));
            std::string b_rx, line1, line2;
            for (int i = 0; i < 50 && (line1.empty() || line2.empty()); ++i) {
                eng.pump_seat_endpoints();
                if (line1.empty()) (void)try_read_line_nonblocking(b_fd, b_rx, line1);
                if (!line1.empty() && line2.empty()) (void)try_read_line_nonblocking(b_fd, b_rx, line2);
            }
            CHECK(line1.find("\"tools\"") != std::string::npos);
            CHECK(line2.find("REFUSED: seat MCP endpoints accept JSON-RPC 2.0 MCP requests only") !=
                  std::string::npos);
            ::close(b_fd);
        }
        for (int cfd : fds) ::close(cfd);
        for (int p = 0; p < 8; ++p) eng.pump_seat_endpoints();
        CHECK(eng.seat_endpoints()->active_client_count("51", false) == 0u);
    }

    // ---- (b) O(N) offset line parser: 256 KiB burst of bare newlines + trailing request in < 50 ms ----
    {
        const int cfd = connect_unix_stream(mcp_a->mcp_socket);
        CHECK(cfd >= 0);
        if (cfd >= 0) {
            eng.pump_seat_endpoints();
            std::string burst(256u * 1024u, '\n');
            burst += R"({"jsonrpc":"2.0","id":202,"method":"tools/list"})";
            burst.push_back('\n');

            const auto t0 = std::chrono::steady_clock::now();
            CHECK(write_raw_nonblocking_all(cfd, burst, eng));
            std::string rx, reply;
            for (int i = 0; i < 64 && reply.empty(); ++i) {
                eng.pump_seat_endpoints();
                (void)try_read_line_nonblocking(cfd, rx, reply);
            }
            const auto elapsed_ms =
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            if (elapsed_ms >= 50) {
                std::fprintf(stderr, "256 KiB newline burst took %lld ms (expected < 50 ms)\n",
                             static_cast<long long>(elapsed_ms));
            }
            CHECK(elapsed_ms < 50);
            CHECK(reply.find("\"id\":202") != std::string::npos);
            ::close(cfd);
            eng.pump_seat_endpoints();
        }
    }

    // ---- (c) tx_buf backpressure (>= 4 MiB pauses recv/dispatch until peer drains, then resumes) ----
    {
        const int cfd = connect_unix_stream(mcp_a->mcp_socket);
        CHECK(cfd >= 0);
        if (cfd >= 0) {
            int small_buf = 32768;
            (void)::setsockopt(cfd, SOL_SOCKET, SO_RCVBUF, &small_buf, sizeof(small_buf));
            eng.pump_seat_endpoints();

            big_sync_calls = 0;
            std::string pipelined;
            constexpr int kTotalCalls = 16; // 16 * 512 KiB = 8 MiB > 4 MiB backpressure threshold
            for (int i = 0; i < kTotalCalls; ++i) {
                pipelined += "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(500 + i) +
                             ",\"method\":\"tools/call\",\"params\":{\"name\":\"nexus_child_batch\","
                             "\"arguments\":{\"action\":\"status\"}}}\n";
            }
            CHECK(write_line_fd(cfd, pipelined));

            for (int p = 0; p < 5; ++p) eng.pump_seat_endpoints();
            const std::size_t tx_held = eng.seat_endpoints()->pending_client_tx_bytes("51", false, 0);
            const std::size_t calls_while_paused = big_sync_calls;
            CHECK(tx_held >= engine::SeatEndpointManager::kTxBackpressureStopReadBytes);
            CHECK(tx_held <= engine::SeatEndpointManager::kMaxClientTxBufBytes);
            CHECK(calls_while_paused > 0u && calls_while_paused < static_cast<std::size_t>(kTotalCalls));

            // Extra pumps while client still does not read MUST keep dispatch paused!
            eng.pump_seat_endpoints();
            eng.pump_seat_endpoints();
            CHECK(big_sync_calls == calls_while_paused);

            // Now drain client socket and pump: backpressure lifts and all 16 replies arrive!
            const int fl = ::fcntl(cfd, F_GETFL);
            if (fl >= 0) (void)::fcntl(cfd, F_SETFL, fl | O_NONBLOCK);
            std::size_t newlines_seen = 0;
            char drain_buf[65536];
            for (int round = 0; round < 8192 && newlines_seen < static_cast<std::size_t>(kTotalCalls); ++round) {
                eng.pump_seat_endpoints();
                while (true) {
                    const ssize_t n = ::read(cfd, drain_buf, sizeof(drain_buf));
                    if (n <= 0) break;
                    for (ssize_t k = 0; k < n; ++k) {
                        if (drain_buf[k] == '\n') ++newlines_seen;
                    }
                }
            }
            CHECK(big_sync_calls == static_cast<std::size_t>(kTotalCalls));
            CHECK(newlines_seen == static_cast<std::size_t>(kTotalCalls));
            CHECK(eng.seat_endpoints()->pending_client_tx_bytes("51", false, 0) == 0u);
            ::close(cfd);
            eng.pump_seat_endpoints();
        }
    }

    // ---- (d) Unfinished partial-line idle timeout (60,000 ms closes stalled stream) ----
    {
        const int cfd = connect_unix_stream(mcp_a->mcp_socket);
        CHECK(cfd >= 0);
        if (cfd >= 0) {
            eng.pump_seat_endpoints();
            const std::string partial = R"({"jsonrpc":"2.0","id":999,"method":"tools/list")"; // NO trailing newline
            CHECK(::write(cfd, partial.data(), partial.size()) == static_cast<ssize_t>(partial.size()));
            eng.pump_seat_endpoints();
            CHECK(eng.seat_endpoints()->active_client_count("51", false) == 1u);

            // At +30s (< 60s), stalled partial line is still kept alive.
            clock.advance_ms(30000);
            eng.pump_seat_endpoints();
            CHECK(eng.seat_endpoints()->active_client_count("51", false) == 1u);

            // Past +60s total idle without completing newline, stream is closed!
            clock.advance_ms(30005);
            eng.pump_seat_endpoints();
            CHECK(eng.seat_endpoints()->active_client_count("51", false) == 0u);
            char eof_ch = 0;
            CHECK(::read(cfd, &eof_ch, 1) == 0);
            ::close(cfd);
        }
    }

    // ---- (e) Live Antigravity room/.agents/mcp_config.json points to is_child=true Unix socket ----
    {
        const fs::path agy_home = root / "acct" / "agy_a";
        const fs::path mcp_cfg_file = agy_home / "room" / ".agents" / "mcp_config.json";
        drivers::SessionConfig s_agy;
        s_agy.session_id = "53";
        s_agy.ai_name = "seat_a";
        s_agy.harness = drivers::Harness::Antigravity;
        s_agy.binary = "/bin/sh";
        s_agy.account_home = agy_home.string();
        s_agy.project_dir = (root / "work" / "seat_a").string();
        s_agy.include_project_tools = true;
        CHECK(eng.drivers().create_or_update_session(s_agy).is_ok());
        CHECK(eng.drivers().start_driver("53").is_ok());
        host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":2,"result":{"sessionId":"agy-live-53"}})");
        CHECK(eng.drivers().poll_session("53", 0, clock.now_ms()).is_ok());
        CHECK(fs::is_regular_file(mcp_cfg_file));

        std::ifstream in(mcp_cfg_file, std::ios::binary);
        std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        drivers::JsonValue doc;
        CHECK(drivers::parse_json(raw, doc).is_ok());
        const auto* args = doc.get("mcpServers")->get("nexus_project")->get("args")->as_array();
        CHECK(args != nullptr && !args->empty());
        const std::string subagent_sock = (args && !args->empty() && args->back().as_string())
                                              ? *args->back().as_string()
                                              : "";
        const auto* parent_agy = eng.drivers().active_seat_mcp("53");
        CHECK(parent_agy != nullptr && !subagent_sock.empty() && subagent_sock != parent_agy->mcp_socket);

        const int sub_fd = connect_unix_stream(subagent_sock);
        CHECK(sub_fd >= 0);
        if (sub_fd >= 0) {
            CHECK(write_line_fd(
                sub_fd,
                R"({"jsonrpc":"2.0","id":701,"method":"tools/call","params":{"name":"nexus_cairn","arguments":{"action":"append","args":["x"]}}})"));
            std::string rx, rep;
            for (int i = 0; i < 40 && rep.empty(); ++i) {
                eng.pump_seat_endpoints();
                (void)try_read_line_nonblocking(sub_fd, rx, rep);
            }
            CHECK(rep.find("child subagents cannot open or append session cairns") != std::string::npos);
            ::close(sub_fd);
        }
    }

    eng.close();
    fs::remove_all(root, ec);
}

void test_live_unix_socket_roundtrip_and_eof_cancels_async_job() {
    const unsigned long pid = static_cast<unsigned long>(::getpid());
    const fs::path root = fs::temp_directory_path() / ("nx_seat_ep_live_" + std::to_string(pid));
    const fs::path state_dir = root / "state";
    setup_roster_dir(state_dir);

    const fs::path work_dir = root / "work" / "rowan";
    const fs::path acct_dir = root / "acct" / "rowan";
    fs::create_directories(work_dir);
    fs::create_directories(acct_dir);

    drivers::MockProcessHost host;
    engine::EngineConfig cfg;
    cfg.state_dir = state_dir.string();
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.driver_process_host_override = &host;
    cfg.seat_endpoints_live_transport = true;

    engine::UnifiedServerEngine eng(cfg);
    const auto open_st = eng.open();
    CHECK(open_st.ok());
    if (!open_st.ok()) {
        std::fprintf(stderr, "open failed: %s\n", open_st.what.c_str());
        return;
    }

    std::atomic<bool> block_forever_mode{false};
    std::atomic<int> started_blocks{0};
    std::atomic<int> cancelled_blocks{0};

    eng.set_async_mcp_tool_planner(
        [&](const broker::CallerContext& caller,
            const std::string& tool_name,
            const broker::JsonValue&) -> std::optional<engine::UnifiedServerEngine::AsyncMcpToolPlan> {
            if (tool_name != "nexus_fleet") return std::nullopt;
            engine::UnifiedServerEngine::AsyncMcpToolPlan plan;
            plan.timeout_ms = 60000;
            if (block_forever_mode.load()) {
                plan.work = [&started_blocks](const std::atomic<bool>& cancelled) {
                    started_blocks.fetch_add(1);
                    while (!cancelled.load()) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    }
                    broker::BrokerInfraResult r;
                    r.ok = false;
                    r.text = "unwound";
                    return r;
                };
                plan.on_cancel = [&cancelled_blocks]() {
                    cancelled_blocks.fetch_add(1);
                };
            } else {
                plan.work = [ai = caller.ai_name, sid = caller.session_id, ch = caller.is_child](
                                const std::atomic<bool>&) {
                    broker::BrokerInfraResult r;
                    r.ok = true;
                    r.text = "live-" + ai + "-sid-" + sid + "-child-" + (ch ? "1" : "0");
                    r.capability = "fleet.status";
                    return r;
                };
            }
            return plan;
        });

    drivers::SessionConfig sc;
    sc.session_id = "71";
    sc.ai_name = "rowan";
    sc.harness = drivers::Harness::Claude;
    sc.binary = "/bin/sh";
    sc.account_home = acct_dir.string();
    sc.project_dir = work_dir.string();
    sc.include_project_tools = true;
    CHECK(eng.drivers().create_or_update_session(sc).is_ok());
    CHECK(eng.drivers().start_driver("71").is_ok());

    const auto* parent_mcp = eng.drivers().active_seat_mcp("71");
    CHECK(parent_mcp != nullptr && !parent_mcp->mcp_socket.empty());
    CHECK(parent_mcp->mcp_config_dir.find("/mcp/rowan/ep-") != std::string::npos);
    CHECK(parent_mcp->mcp_socket.find("/e" + std::to_string(pid) + "-") != std::string::npos);

    drivers::DriverSessionManager::SeatMcpBinding child_mcp;
    CHECK(eng.drivers().acquire_child_seat_mcp("71", child_mcp).is_ok());
    CHECK(!child_mcp.mcp_socket.empty() && child_mcp.mcp_socket != parent_mcp->mcp_socket);

    // 1. Live round-trip + immediate wait_for_seat_or_async_wakeup on incoming socket bytes!
    const int pfd = connect_unix_stream(parent_mcp->mcp_socket);
    const int cfd = connect_unix_stream(child_mcp.mcp_socket);
    CHECK(pfd >= 0);
    CHECK(cfd >= 0);
    // Listener wakes immediately when connections are pending!
    CHECK(eng.wait_for_seat_or_async_wakeup(5));
    eng.pump_seat_endpoints();

    CHECK(write_line_fd(pfd, R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})"));
    CHECK(eng.wait_for_seat_or_async_wakeup(5));
    CHECK(write_line_fd(
        pfd, R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})"));
    CHECK(write_line_fd(
        cfd, R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})"));

    std::string prx, crx, pline1, pline2, cline1;
    bool got_p1 = false, got_p2 = false, got_c1 = false;
    for (int i = 0; i < 400 && (!got_p1 || !got_p2 || !got_c1); ++i) {
        eng.pump_seat_endpoints();
        (void)eng.drain_async_completions();
        eng.pump_seat_endpoints();
        if (!got_p1) got_p1 = try_read_line_nonblocking(pfd, prx, pline1);
        if (got_p1 && !got_p2) got_p2 = try_read_line_nonblocking(pfd, prx, pline2);
        if (!got_c1) got_c1 = try_read_line_nonblocking(cfd, crx, cline1);
        if (!got_p1 || !got_p2 || !got_c1) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
    CHECK(got_p1 && pline1.find("\"tools\"") != std::string::npos);
    CHECK(got_p2 && pline2.find("live-rowan-sid-71-child-0") != std::string::npos);
    CHECK(got_c1 && cline1.find("live-rowan-sid-71-child-1") != std::string::npos);
    ::close(cfd);

    // 2. Client socket EOF mid-call cancels the in-flight async job and drains cleanly!
    block_forever_mode.store(true);
    CHECK(write_line_fd(
        pfd, R"({"jsonrpc":"2.0","id":99,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})"));

    for (int i = 0; i < 300 && started_blocks.load() == 0; ++i) {
        eng.pump_seat_endpoints();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(started_blocks.load() == 1);
    CHECK(eng.running_async_job_count() == 1);

    // Abruptly close client socket while async tool worker is in flight!
    ::close(pfd);
    for (int i = 0; i < 300 && (cancelled_blocks.load() == 0 || !eng.async_drain_refusal().empty()); ++i) {
        eng.pump_seat_endpoints();
        (void)eng.drain_async_completions();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(cancelled_blocks.load() == 1);
    CHECK(eng.running_async_job_count() == 0);
    CHECK(eng.async_drain_refusal().empty());

    eng.close();
    std::error_code ec;
    fs::remove_all(root, ec);
}

#endif  // !_WIN32

#if defined(__linux__) || defined(__APPLE__)

std::string g_self_exe;

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

bool read_line_blocking_timeout(int fd, std::string& rx_buf, std::string& out_line, int timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
        const auto nl = rx_buf.find('\n');
        if (nl != std::string::npos) {
            out_line = rx_buf.substr(0, nl);
            rx_buf.erase(0, nl + 1);
            return true;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) return false;
        const int rem_ms = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        struct pollfd pfd{fd, POLLIN, 0};
        const int pr = ::poll(&pfd, 1, rem_ms > 0 ? rem_ms : 1);
        if (pr < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (pr == 0) return false;
        char tmp[4096];
        const ssize_t n = ::read(fd, tmp, sizeof(tmp));
        if (n <= 0) return false;
        rx_buf.append(tmp, static_cast<std::size_t>(n));
    }
}

int walled_claude_dial_probe_main(int argc, char** argv) {
    std::ifstream marker("seat_dial_probe.txt");
    std::string vault_dir, other_seat_socket, out_path;
    if (!std::getline(marker, vault_dir) ||
        !std::getline(marker, other_seat_socket) ||
        !std::getline(marker, out_path)) {
        ::_exit(90);
    }

    std::ofstream out(out_path, std::ios::binary | std::ios::trunc);

#if defined(__linux__)
    // 1a. Inside Linux seccomp wall, socket(AF_UNIX) MUST fail with EPERM!
    const int ux = ::socket(AF_UNIX, SOCK_STREAM, 0);
    const int ux_err = (ux < 0) ? errno : 0;
    if (ux >= 0) ::close(ux);
    out << "UNIX_BLOCKED=" << ((ux < 0 && ux_err == EPERM) ? 1 : 0) << "\n";
#elif defined(__APPLE__)
    // 1b. Inside macOS Seatbelt wall, connecting to another seat's MCP socket MUST fail!
    const int other_fd = other_seat_socket.empty() ? -1 : connect_unix_stream(other_seat_socket);
    if (other_fd >= 0) ::close(other_fd);
    out << "OTHER_SOCKET_BLOCKED=" << ((!other_seat_socket.empty() && other_fd < 0) ? 1 : 0) << "\n";
#endif

    // 2. Inside OS wall, server state_dir/vault MUST be unreadable!
    const int vfd = ::open(vault_dir.c_str(), O_RDONLY);
    if (vfd >= 0) ::close(vfd);
    out << "VAULT_BLOCKED=" << (vfd < 0 ? 1 : 0) << "\n";

    // 3. Locate --mcp-config <claude-mcp.json> on argv and read it inside the wall!
    std::string mcp_cfg_path;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--mcp-config") == 0) {
            mcp_cfg_path = argv[i + 1];
            break;
        }
    }
    const std::string cfg_text = mcp_cfg_path.empty() ? std::string{} : read_file(mcp_cfg_path);
    drivers::JsonValue doc;
    std::string bridge_cmd;
    std::vector<std::string> bridge_args;
    int dial_fd = -1;
    if (!cfg_text.empty() && drivers::parse_json(cfg_text, doc).is_ok()) {
        const auto* srv = doc.get("mcpServers") ? doc.get("mcpServers")->get("nexus") : nullptr;
        if (srv != nullptr) {
            bridge_cmd = srv->get_str("command").value_or("");
            if (const auto* arr = srv->get("args") ? srv->get("args")->as_array() : nullptr) {
                for (const auto& item : *arr) {
                    bridge_args.push_back(item.as_string() ? *item.as_string() : std::string{});
                }
            }
        }
    }
#if defined(__linux__)
    if (bridge_args.size() == 3 && bridge_args[0] == "dial" && bridge_args[1] == "--fd") {
        dial_fd = std::atoi(bridge_args[2].c_str());
    }
    const bool transport_ok = (dial_fd >= 3) && (::fcntl(dial_fd, F_GETFD) >= 0);
#else
    const bool transport_ok =
        (bridge_cmd == "/usr/bin/nc") &&
        (bridge_args.size() == 2) &&
        (bridge_args[0] == "-U") &&
        !bridge_args[1].empty();
#endif
    const bool cfg_ok = !bridge_cmd.empty() && transport_ok &&
                        (mcp_cfg_path.find("/mcp/emma/ep-") != std::string::npos);
    out << "CONFIG_READ_OK=" << (cfg_ok ? 1 : 0) << "\n";
    out.flush();
    if (!cfg_ok) {
        out.close();
        ::_exit(91);
    }

    // 4. Spawn the configured stdio MCP transport command inside the OS wall!
    int to_child[2]{-1, -1};
    int from_child[2]{-1, -1};
    if (::pipe(to_child) != 0 || ::pipe(from_child) != 0) {
        out.close();
        ::_exit(92);
    }

    const pid_t cpid = ::fork();
    if (cpid < 0) {
        out.close();
        ::_exit(93);
    }
    if (cpid == 0) {
        ::close(to_child[1]);
        ::close(from_child[0]);
        ::dup2(to_child[0], STDIN_FILENO);
        ::dup2(from_child[1], STDOUT_FILENO);
        ::close(to_child[0]);
        ::close(from_child[1]);
        if (dial_fd >= 3) {
            const int fd_flags = ::fcntl(dial_fd, F_GETFD);
            if (fd_flags >= 0) (void)::fcntl(dial_fd, F_SETFD, fd_flags & ~FD_CLOEXEC);
        }

        std::vector<std::string> av_store;
        av_store.push_back(bridge_cmd);
        for (const auto& a : bridge_args) av_store.push_back(a);
        std::vector<char*> av;
        for (auto& s : av_store) av.push_back(s.data());
        av.push_back(nullptr);
        ::execv(av[0], av.data());
        ::_exit(127);
    }
    ::close(to_child[0]);
    ::close(from_child[1]);

    const bool w1 = write_line_fd(
        to_child[1],
        R"({"jsonrpc":"2.0","id":11,"method":"tools/call","params":{"name":"nexus_health","arguments":{}}})");
    const bool w2 = write_line_fd(
        to_child[1],
        R"({"jsonrpc":"2.0","id":12,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})");

    std::string rx, line1, line2;
    const bool r1 = w1 && read_line_blocking_timeout(from_child[0], rx, line1, 10000);
    const bool r2 = w2 && r1 && read_line_blocking_timeout(from_child[0], rx, line2, 10000);
    ::close(to_child[1]);
    ::close(from_child[0]);

    // Terminate the stdio helper promptly (macOS /usr/bin/nc -U otherwise waits for server EOF).
    (void)::kill(cpid, SIGTERM);
    int wstatus = 0;
    (void)::waitpid(cpid, &wstatus, 0);

    const bool roundtrip_ok =
        r1 && r2 &&
        line1.find("\"id\":11") != std::string::npos &&
        line1.find("\"result\"") != std::string::npos &&
        line2.find("\"id\":12") != std::string::npos &&
        line2.find("walled-fleet-emma-session-72-child-0") != std::string::npos;

    out << "MCP_ROUNDTRIP_OK=" << (roundtrip_ok ? 1 : 0) << "\n";
    out.flush();
    out.close();
    // _exit avoids LeakSanitizer's ptrace stop-the-world helper inside the seccomp wall;
    // the parent engine test process runs full at-exit LeakSanitizer outside the wall.
    ::_exit(roundtrip_ok ? 0 : 94);
}

void test_walled_driver_end_to_end_linux_and_macos() {
    const unsigned long pid = static_cast<unsigned long>(::getpid());
    const fs::path root = fs::temp_directory_path() / ("nx_seat_ep_wall_" + std::to_string(pid));
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    ::chmod(root.c_str(), 0700);

    const fs::path state_dir = root / "state";
    const fs::path acct_dir = root / "acct" / "emma";
    const fs::path proj_dir = root / "proj" / "emma";
    setup_roster_dir(state_dir);
    fs::create_directories(state_dir / "vault", ec);
    fs::create_directories(acct_dir, ec);
    fs::create_directories(proj_dir, ec);

    engine::EngineConfig cfg;
    cfg.state_dir = state_dir.string();
    cfg.repo_root = NEXUS_REPO_ROOT;

    engine::UnifiedServerEngine eng(cfg);
    const auto ost = eng.open();
    CHECK(ost.ok());
    if (!ost.ok()) {
        std::fprintf(stderr, "open failed: %s\n", ost.what.c_str());
        return;
    }

    // Mint a second seat's live Unix socket endpoint (rowan, session 99) so macOS Seatbelt
    // verifies that emma's wall CANNOT connect to rowan's per-seat MCP socket!
    drivers::SessionConfig other_cfg;
    other_cfg.session_id = "99";
    other_cfg.ai_name = "rowan";
    other_cfg.harness = drivers::Harness::Claude;
    drivers::DriverSessionManager::SeatMcpBinding other_mcp;
    CHECK(eng.seat_endpoints()->acquire(other_cfg, /*admin=*/true, /*is_child=*/false, other_mcp).is_ok());
    CHECK(!other_mcp.mcp_socket.empty());

    const fs::path probe_out = proj_dir / "seat_dial_result.txt";
    write_file(proj_dir / "seat_dial_probe.txt",
               (state_dir / "vault").string() + "\n" +
               other_mcp.mcp_socket + "\n" +
               probe_out.string() + "\n");

    eng.set_async_mcp_tool_planner(
        [](const broker::CallerContext& caller,
           const std::string& tool_name,
           const broker::JsonValue&) -> std::optional<engine::UnifiedServerEngine::AsyncMcpToolPlan> {
            if (tool_name != "nexus_fleet") return std::nullopt;
            engine::UnifiedServerEngine::AsyncMcpToolPlan plan;
            plan.timeout_ms = 30000;
            plan.work = [ai = caller.ai_name, sid = caller.session_id, ch = caller.is_child](
                            const std::atomic<bool>&) {
                broker::BrokerInfraResult r;
                r.ok = true;
                r.text = "walled-fleet-" + ai + "-session-" + sid + "-child-" + (ch ? "1" : "0");
                r.capability = "fleet.status";
                return r;
            };
            return plan;
        });

    drivers::SessionConfig sc;
    sc.session_id = "72";
    sc.ai_name = "emma";  // non-admin -> enforced OS wall (Linux Landlock+seccomp / macOS Seatbelt)!
    sc.harness = drivers::Harness::Claude;
    sc.binary = g_self_exe;
    sc.account_home = acct_dir.string();
    sc.project_dir = proj_dir.string();
    sc.include_project_tools = true;
    sc.read_dirs = {fs::path(g_self_exe).parent_path().string()};
#if defined(__linux__)
    if (fs::is_directory("/opt")) {
        sc.read_dirs.push_back("/opt");
    }
#endif

    CHECK(eng.drivers().create_or_update_session(sc).is_ok());
    const auto sst = eng.drivers().start_driver("72");
    if (!sst.is_ok()) {
        std::fprintf(stderr, "walled start_driver(72) failed: %s\n", sst.message().c_str());
    }
    CHECK(sst.is_ok());

    if (sst.is_ok()) {
        const auto t0_wall = std::chrono::steady_clock::now();
        for (int i = 0; i < 2000; ++i) {
            eng.pump_seat_endpoints();
            (void)eng.drain_async_completions();
            eng.pump_seat_endpoints();
            const std::uint64_t real_now_ms = 5000ULL + static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - t0_wall).count());
            (void)eng.drivers().poll_session("72", 5, real_now_ms);
            const auto* snap = eng.drivers().session("72");
            if (snap != nullptr && !snap->driver_alive) break;
            (void)eng.wait_for_seat_or_async_wakeup(5);
        }
        const auto* snap = eng.drivers().session("72");
        CHECK(snap != nullptr && !snap->driver_alive);
        if (snap != nullptr && snap->last_exit_status.has_value() && *snap->last_exit_status != 0) {
            std::fprintf(stderr, "walled probe exited %d; result:\n%s\n",
                         *snap->last_exit_status, read_file(probe_out).c_str());
        }
        CHECK(snap != nullptr && snap->last_exit_status.has_value() && *snap->last_exit_status == 0);
        const std::string res = read_file(probe_out);
#if defined(__linux__)
        CHECK(res.find("UNIX_BLOCKED=1") != std::string::npos);
#elif defined(__APPLE__)
        CHECK(res.find("OTHER_SOCKET_BLOCKED=1") != std::string::npos);
#endif
        CHECK(res.find("VAULT_BLOCKED=1") != std::string::npos);
        CHECK(res.find("CONFIG_READ_OK=1") != std::string::npos);
        CHECK(res.find("MCP_ROUNDTRIP_OK=1") != std::string::npos);
    }

    eng.close();
    fs::remove_all(root, ec);
}

#endif  // __linux__ || __APPLE__

}  // namespace

int main(int argc, char** argv) {
#if defined(__linux__)
    {
        char exe[4096]{};
        const ssize_t n = ::readlink("/proc/self/exe", exe, sizeof(exe) - 1);
        g_self_exe = (n > 0) ? std::string(exe, static_cast<std::size_t>(n)) : std::string(argv[0]);
    }
    if (argc >= 2 && fs::exists("seat_dial_probe.txt")) {
        return walled_claude_dial_probe_main(argc, argv);
    }
#elif defined(__APPLE__)
    {
        char exe[4096]{};
        uint32_t sz = static_cast<uint32_t>(sizeof(exe));
        if (_NSGetExecutablePath(exe, &sz) == 0) {
            std::error_code ec;
            const fs::path can = fs::canonical(fs::path(exe), ec);
            g_self_exe = (!ec && !can.empty()) ? can.string() : std::string(exe);
        } else {
            g_self_exe = std::string(argv[0]);
        }
    }
    if (argc >= 2 && fs::exists("seat_dial_probe.txt")) {
        return walled_claude_dial_probe_main(argc, argv);
    }
#else
    (void)argc;
    (void)argv;
#endif
#if !defined(_WIN32)
    test_live_unix_socket_roundtrip_and_eof_cancels_async_job();
    test_per_endpoint_dos_bounds_backpressure_and_partial_line_timeout();
#endif
#if defined(__linux__) || defined(__APPLE__)
    test_walled_driver_end_to_end_linux_and_macos();
#endif
    return check::finish("app_engine_seat_endpoint_functional_test");
}
