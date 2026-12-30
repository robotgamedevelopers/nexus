// Functional end-to-end test for Row 1.3 (t-sp-seat-endpoint):
//   1. Live AF_UNIX per-seat endpoints (parent is_child=false and child is_child=true): real client sockets
//      round-trip tools/list and deferred async tools/call with transport-bound (ai_name, session_id, is_child),
//      PID+seq unique socket leaf names, <state_dir>/mcp/<ai_name>/ep-<id> isolation, and <1ms poll wakeup.
//   2. As v1's answer_each: at the end of a client's stream a call still running finishes and is answered before the
//      connection closes; a connection the server closes for its own reason cancels the calls running on it.
//   3. Live OS-walled driver end-to-end on BOTH Linux (Landlock+seccomp --dial-fd + SCM_RIGHTS via
//      <nexus-wall-exec> dial --fd <N>) AND macOS (Seatbelt sandbox-exec + /usr/bin/nc -U <mcp_socket>,
//      verifying another seat's MCP socket and state_dir/vault are blocked while own MCP socket succeeds).
#include "app/broker/json.h"
#include "app/drivers/json.h"
#include "app/drivers/child_process.h"
#include "app/engine/engine.h"
#include "app/engine/seat_endpoints.h"
#include "app/tests/claude_token_fixture.h"
#include "core/platform/platform.h"
#include "core/tests/check.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/resource.h>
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

// A test's scratch lives in its own working directory (ctest gives each its run/<test> directory), never in the
// system's temporary directory.
fs::path scratch_dir(const std::string& name) { return fs::current_path() / name; }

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
               R"({"version":3,"owner":"pat","workspace_org":"robotgamedevelopers",)"
               R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"})"
               R"(,{"name":"fixture-codex","provider":"codex","billing":"subscription"},{"name":"fixture-grok","provider":"grok","billing":"subscription"},{"name":"fixture-antigravity","provider":"antigravity","billing":"subscription"},{"name":"fixture-muse","provider":"muse","billing":"subscription"}]})");
    write_file(state_dir / "nexus-config" / "ais.json",
               R"({"version":2,"ais":[)"
               R"({"name":"emma","accounts":["fixture","fixture-codex","fixture-grok","fixture-antigravity","fixture-muse"],"admin":false},)"
               R"({"name":"rowan","accounts":["fixture","fixture-codex","fixture-grok","fixture-antigravity","fixture-muse"],"admin":true}]})");
    nexus::app::test::store_claude_fixture_tokens(state_dir / "nexus-config");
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
    void step_back_ms(std::uint64_t delta) { now_ -= delta; }  // a wall clock set back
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

// Raises this process's open-file limit toward `want` (macOS starts at 256), so a test can hold hundreds of
// connections and the server ends of them; bounded by the hard limit.
void raise_fd_limit(rlim_t want) {
    struct rlimit rl{};
    if (::getrlimit(RLIMIT_NOFILE, &rl) != 0) return;
    if (rl.rlim_cur >= want) return;
    rl.rlim_cur = (rl.rlim_max == RLIM_INFINITY || rl.rlim_max >= want) ? want : rl.rlim_max;
    (void)::setrlimit(RLIMIT_NOFILE, &rl);
}

// Reads every whole line the peer has been sent so far (non-blocking), appending each to `out`.
void read_available_lines(int fd, std::string& rx, std::vector<std::string>& out) {
    char buf[65536];
    for (;;) {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), MSG_DONTWAIT);
        if (n <= 0) break;
        rx.append(buf, static_cast<std::size_t>(n));
    }
    std::size_t start = 0;
    for (std::size_t nl = rx.find('\n'); nl != std::string::npos; nl = rx.find('\n', start)) {
        out.push_back(rx.substr(start, nl - start));
        start = nl + 1;
    }
    rx.erase(0, start);
}

// Pumps the engine (at most `rounds` times) until `fd` has been sent `want` lines in all.
void pump_until_lines(engine::UnifiedServerEngine& eng, int fd, std::string& rx, std::vector<std::string>& out,
                      std::size_t want, int rounds = 4000) {
    for (int i = 0; i < rounds && out.size() < want; ++i) {
        eng.pump_seat_endpoints();
        read_available_lines(fd, rx, out);
    }
}

// The server's side is closed and nothing more was sent. The seat's lane closes it, a moment after the pass that let it
// go: waited for, 5 s at most.
bool at_its_end(int fd, int wait_ms = 5000) {
    struct pollfd p{fd, POLLIN, 0};
    char c = 0;
    return ::poll(&p, 1, wait_ms) == 1 && ::recv(fd, &c, 1, MSG_DONTWAIT) == 0;
}

// The same for a pipe: every copy of its writing end is closed.
bool at_its_end_of_pipe(int fd) {
    struct pollfd p{fd, POLLIN, 0};
    char c = 0;
    return ::poll(&p, 1, 30000) == 1 && ::read(fd, &c, 1) == 0;
}

const std::string* line_with(const std::vector<std::string>& lines, const std::string& needle) {
    for (const auto& l : lines) {
        if (l.find(needle) != std::string::npos) return &l;
    }
    return nullptr;
}

// One tools/list request of exactly `total` bytes (no newline), its id `id_json` at the head.
std::string padded_request(const std::string& id_json, std::size_t total) {
    std::string s = R"({"jsonrpc":"2.0","id":)" + id_json + R"(,"method":"tools/list","params":{"pad":")";
    const std::string tail = "\"}}";
    if (total > s.size() + tail.size()) s.append(total - s.size() - tail.size(), 'x');
    s += tail;
    return s;
}

std::string batch_call(int id) {
    return "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) +
           ",\"method\":\"tools/call\",\"params\":{\"name\":\"nexus_child_batch\",\"arguments\":{\"action\":\"status\"}}}";
}

int connect_small_rcvbuf(const std::string& path) {
    const int fd = connect_unix_stream(path);
    if (fd >= 0) {
        int small_buf = 32768;
        (void)::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &small_buf, sizeof(small_buf));
    }
    return fd;
}

// A TCP connection (loopback) with unsent data and minutes of SO_LINGER, its peer never reading: whoever closes the
// last copy of it waits them out, unless the linger is taken off first. `peer` is the other end, kept open.
// Five minutes: macOS keeps a linger in ticks, 100 a second, in 15 bits, and refuses one that does not fit.
int lingering_tcp(int& listener, int& peer, int seconds = 300) {
    listener = ::socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof(at);
    int small = 4096;
    (void)::setsockopt(listener, SOL_SOCKET, SO_RCVBUF, &small, sizeof(small));
    CHECK(::bind(listener, reinterpret_cast<struct sockaddr*>(&at), sizeof(at)) == 0);
    CHECK(::listen(listener, 1) == 0);
    CHECK(::getsockname(listener, reinterpret_cast<struct sockaddr*>(&at), &len) == 0);
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    CHECK(::connect(fd, reinterpret_cast<struct sockaddr*>(&at), sizeof(at)) == 0);
    peer = ::accept(listener, nullptr, nullptr);
    CHECK(peer >= 0);
    const int fl = ::fcntl(fd, F_GETFL);
    (void)::fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    const std::string fill(65536, 'f');
    for (int i = 0; i < 4096 && ::write(fd, fill.data(), fill.size()) > 0; ++i) {
    }
    (void)::fcntl(fd, F_SETFL, fl);  // a close waits out the linger only on a blocking socket on some systems
    struct linger minutes{1, seconds};
#if defined(SO_LINGER_SEC)
    const int option = SO_LINGER_SEC;  // macOS counts SO_LINGER itself in ticks, 100 a second
#else
    const int option = SO_LINGER;
#endif
    CHECK(::setsockopt(fd, SOL_SOCKET, option, &minutes, sizeof(minutes)) == 0);
    return fd;
}

// The other end was closed with its linger taken off: reset, whatever was still unsent.
bool reset_within(int peer, int wait_ms) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
    for (;;) {
        // Asked for by name: macOS says nothing of a socket it was asked nothing about. It also wakes for the bytes that
        // wait there unread, with nothing to say, so the wait is in short steps.
        struct pollfd p{peer, POLLHUP, 0};
        if (::poll(&p, 1, 0) == 1 && (p.revents & (POLLHUP | POLLERR)) != 0) return true;
        if (std::chrono::steady_clock::now() >= until) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

// Sends `bytes` with one descriptor attached, and closes the sender's copy of it.
bool send_with_fd(int sock, const std::string& bytes, int passed) {
    union {
        struct cmsghdr align;
        char bytes[CMSG_SPACE(sizeof(int))];
    } ctrl{};
    struct iovec io{const_cast<char*>(bytes.data()), bytes.size()};
    struct msghdr msg{};
    msg.msg_iov = &io;
    msg.msg_iovlen = 1;
    msg.msg_control = ctrl.bytes;
    msg.msg_controllen = sizeof(ctrl.bytes);
    struct cmsghdr* c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(int));
    std::memcpy(CMSG_DATA(c), &passed, sizeof(int));
    const bool sent = ::sendmsg(sock, &msg, 0) == static_cast<ssize_t>(bytes.size());
    ::close(passed);
    return sent;
}

// A new connection to `path`, given back once every descriptor the seat's lane had to close before it is closed: the lane
// closes in turn, so the end of a pipe sent on it is closed after them all, and the pipe's other end then says so. For a
// case that counts the free descriptors, which the lane would otherwise still be adding to.
int connect_with_the_lane_done(engine::UnifiedServerEngine& eng, const std::string& path) {
    const int fd = connect_unix_stream(path);
    int ends[2] = {-1, -1};
    CHECK(fd >= 0 && ::pipe(ends) == 0);
    CHECK(send_with_fd(fd, "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"tools/list\"}\n", ends[1]));
    std::string rx;
    std::vector<std::string> lines;
    pump_until_lines(eng, fd, rx, lines, 1);
    CHECK(lines.size() == 1u);
    CHECK(at_its_end_of_pipe(ends[0]));
    ::close(ends[0]);
    return fd;
}

void test_per_endpoint_memory_bounds_line_limit_and_stalled_reader() {
    const unsigned long pid = static_cast<unsigned long>(::getpid());
    const fs::path root = scratch_dir("nx_seat_ep_dos_" + std::to_string(pid));
    const fs::path state_dir = root / "state";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(state_dir / "nexus-config", ec);
    write_file(state_dir / "nexus-config" / "accounts.json",
               R"({"version":3,"owner":"pat","workspace_org":"robotgamedevelopers",)"
               R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"})"
               R"(,{"name":"fixture-codex","provider":"codex","billing":"subscription"},{"name":"fixture-grok","provider":"grok","billing":"subscription"},{"name":"fixture-antigravity","provider":"antigravity","billing":"subscription"},{"name":"fixture-muse","provider":"muse","billing":"subscription"}]})");
    // The admin Claude sessions below use live AF_UNIX listening sockets on Linux and macOS.
    write_file(state_dir / "nexus-config" / "ais.json",
               R"({"version":2,"ais":[)"
               R"({"name":"seat_a","accounts":["fixture","fixture-codex","fixture-grok","fixture-antigravity","fixture-muse"],"admin":true},)"
               R"({"name":"seat_b","accounts":["fixture","fixture-codex","fixture-grok","fixture-antigravity","fixture-muse"],"admin":true}]})");
    nexus::app::test::store_claude_fixture_tokens(state_dir / "nexus-config");

    fs::create_directories(root / "work" / "seat_a");
    fs::create_directories(root / "work" / "seat_b");
    fs::create_directories(root / "acct" / "seat_a");
    fs::create_directories(root / "acct" / "seat_b");

    raise_fd_limit(2048);

    ManualTestClock clock(1000);
    class TestProcessHost : public drivers::MockProcessHost {
    public:
#if defined(__linux__)
        drivers::Status spawn(const drivers::HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                              std::unique_ptr<drivers::ProcessHandle>& out) override {
            if (capture_fds) {
                for (int fd : preserve_fds) {
                    const int copy = ::fcntl(fd, F_DUPFD_CLOEXEC, 3);
                    CHECK(copy >= 0);
                    inherited.emplace_back(fd, nexus::core::platform::Handle(copy));
                }
            }
            return MockProcessHost::spawn(spec, preserve_fds, out);
        }

        bool capture_fds = false;
        std::vector<std::pair<int, nexus::core::platform::Handle>> inherited;
#endif
    } host;
    engine::EngineConfig cfg;
    cfg.state_dir = state_dir.string();
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    cfg.seat_endpoints_live_transport = true;

    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());

    using SEM = engine::SeatEndpointManager;
    std::size_t big_sync_calls = 0;
    std::function<void()> during_call;  // what a nexus_child_batch call does to the server while it runs
    std::size_t answer_bytes = 512u * 1024u;  // the size of each nexus_child_batch answer's text
    engine::UnifiedServerEngine::ChildBatchHooks bhooks;
    bhooks.visible = [](const broker::CallerContext&) { return true; };
    bhooks.tool = [&](const broker::CallerContext& caller,
                      const broker::JsonValue&) -> std::optional<broker::BrokerInfraResult> {
        ++big_sync_calls;
        if (during_call) std::exchange(during_call, {})();  // once
        broker::BrokerInfraResult r;
        r.ok = true;
        r.text = "batch:" + caller.ai_name + ":" + caller.session_id + ":" +
                 (caller.is_child ? "child:" : "parent:") + std::string(answer_bytes, 'B');
        r.capability = "nexus_child_batch";
        return r;
    };
    std::uint64_t wait_job = 0;  // the nexus_child_batch wait the test answers by hand
    bhooks.wait = [&](const broker::CallerContext&, const broker::JsonValue&, std::uint64_t job_id,
                      engine::AsyncJobSpec::CancelFn&) {
        wait_job = job_id;
        return true;
    };
    eng.set_child_batch_hooks(std::move(bhooks));
    eng.give_long_answers_whole_for_test();  // these answers are to fill the connections
    // nexus_fleet here is a call with no deadline (timeout_ms 0) that runs until it is cancelled.
    std::atomic<int> endless_started{0};
    std::atomic<int> endless_cancelled{0};
    eng.set_async_mcp_tool_planner(
        [&](const broker::CallerContext&, const std::string& tool_name,
            const broker::JsonValue&) -> std::optional<engine::UnifiedServerEngine::AsyncMcpToolPlan> {
            if (tool_name != "nexus_fleet") return std::nullopt;
            engine::UnifiedServerEngine::AsyncMcpToolPlan plan;
            plan.timeout_ms = 0;
            plan.work = [&endless_started](const std::atomic<bool>& cancelled) {
                endless_started.fetch_add(1);
                while (!cancelled.load()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
                broker::BrokerInfraResult r;
                r.ok = false;
                r.text = "cancelled";
                return r;
            };
            plan.on_cancel = [&endless_cancelled]() { endless_cancelled.fetch_add(1); };
            return plan;
        });

    drivers::SessionConfig sa;
    sa.session_id = "51";
    sa.ai_name = "seat_a";
    sa.harness = drivers::Harness::Claude;
    sa.account = "fixture";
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
    sb.account = "fixture";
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
    SEM* seps = eng.seat_endpoints();
    auto clients_a = [&]() { return seps->active_client_count("51", false); };

    // ---- (0) the loop's idle wait is one poll over every source it serves: a message on the loop's own connection
    //          ends it at once, rather than waiting out the seat endpoints' slice first (rule 3: nothing blocks the
    //          loop while any of its sources has work) ----
    {
        int lp[2] = {-1, -1};
        CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, lp) == 0);
        for (int p = 0; p < 4; ++p) eng.pump_seat_endpoints();
        CHECK(!eng.wait_for_seat_or_async_wakeup(5, lp[0]));  // nothing ready anywhere: the slice runs out
        // A walled git at the gateway wakes it too, with no job running.
        CHECK(!eng.has_active_async_work());
        eng.shared_async_jobs()->wake();
        CHECK(eng.wait_for_seat_or_async_wakeup(5, lp[0]));
        (void)eng.drain_async_completions();
        CHECK(!eng.wait_for_seat_or_async_wakeup(5, lp[0]));
        CHECK(::write(lp[1], "m", 1) == 1);
        CHECK(eng.wait_for_seat_or_async_wakeup(5, lp[0]));
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(seps->wait_for_io(10'000, {lp[0]}));
        const auto waited = std::chrono::steady_clock::now() - t0;
        CHECK(waited < std::chrono::seconds(2));
        ::close(lp[0]);
        ::close(lp[1]);
    }

    // ---- (a) 200 connections on one endpoint (a harness and its sub-agents each open one; the only count limit is
    //          1,024 children): every one is kept and answered, and Seat B is unaffected ----
    {
        CHECK(SEM::kMaxClientsPerEndpoint == SEM::kMaxSeatChildren + 1u);
        CHECK(SEM::kMaxSeatChildren == 1024u);
        constexpr int kClients = 200;
        std::vector<int> fds;
        for (int i = 0; i < kClients; ++i) {
            const int cfd = connect_unix_stream(mcp_a->mcp_socket);
            if (cfd >= 0) fds.push_back(cfd);
            eng.pump_seat_endpoints();
        }
        for (int p = 0; p < 32 && clients_a() < fds.size(); ++p) eng.pump_seat_endpoints();
        CHECK(fds.size() == static_cast<std::size_t>(kClients));
        CHECK(clients_a() == static_cast<std::size_t>(kClients));
        for (std::size_t i = 0; i < fds.size(); ++i) {
            CHECK(write_line_fd(fds[i], "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(1000 + i) +
                                            ",\"method\":\"tools/list\"}"));
        }
        std::vector<std::string> rx(fds.size());
        std::vector<std::vector<std::string>> got(fds.size());
        std::size_t answered = 0;
        for (int round = 0; round < 2000 && answered < fds.size(); ++round) {
            eng.pump_seat_endpoints();
            answered = 0;
            for (std::size_t i = 0; i < fds.size(); ++i) {
                if (got[i].empty()) read_available_lines(fds[i], rx[i], got[i]);
                if (!got[i].empty()) ++answered;
            }
        }
        CHECK(answered == fds.size());
        bool every_id_right = true;
        for (std::size_t i = 0; i < fds.size(); ++i) {
            if (got[i].empty() || got[i][0].find("\"id\":" + std::to_string(1000 + i)) == std::string::npos ||
                got[i][0].find("\"tools\"") == std::string::npos) {
                every_id_right = false;
            }
        }
        CHECK(every_id_right);
        CHECK(clients_a() == static_cast<std::size_t>(kClients));
        // Each accepted socket is bound to the tab whose endpoint took it (what a walled run for its calls reads).
        std::size_t bound_a = 0;
        for (std::uint64_t id = SEM::kSeatConnIdBase; id < SEM::kSeatConnIdBase + 1000u; ++id) {
            const auto who = eng.async_connection_session(id);
            if (who.has_value() && who->first == "seat_a" && who->second == "51") ++bound_a;
        }
        CHECK(bound_a >= static_cast<std::size_t>(kClients));

        // Seat B connects and round-trips normally while Seat A holds 200 connections.
        const int b_fd = connect_unix_stream(mcp_b->mcp_socket);
        CHECK(b_fd >= 0);
        if (b_fd >= 0) {
            CHECK(write_line_fd(b_fd, R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})"));
            // Follow-up A over live wire: raw {"op": ...} refused even on admin seat_b!
            CHECK(write_line_fd(b_fd, R"({"op":"engine.status"})"));
            std::string b_rx;
            std::vector<std::string> b_lines;
            pump_until_lines(eng, b_fd, b_rx, b_lines, 2, 200);
            CHECK(b_lines.size() == 2u);
            CHECK(line_with(b_lines, "\"tools\"") != nullptr);
            CHECK(line_with(b_lines, "REFUSED: seat MCP endpoints accept JSON-RPC 2.0 MCP requests only") != nullptr);
            ::close(b_fd);
        }
        for (int cfd : fds) ::close(cfd);
        for (int p = 0; p < 16 && clients_a() > 0u; ++p) eng.pump_seat_endpoints();
        CHECK(clients_a() == 0u);
    }

    // ---- (b) Empty lines, as v1: each is answered -32700 with id null (json.loads of a bare newline fails); a burst
    //          of 64 Ki of them, then a request, is answered in order and in time linear in its length ----
    {
        const int cfd = connect_unix_stream(mcp_a->mcp_socket);
        CHECK(cfd >= 0);
        if (cfd >= 0) {
            eng.pump_seat_endpoints();
            constexpr std::size_t kEmpty = 64u * 1024u;
            std::string burst = "\r\n";  // the first, with a carriage return: v1 says char 2
            burst.append(kEmpty - 1u, '\n');
            burst += R"({"jsonrpc":"2.0","id":202,"method":"tools/list"})";
            burst.push_back('\n');

            const auto t0 = std::chrono::steady_clock::now();
            CHECK(write_raw_nonblocking_all(cfd, burst, eng));
            std::string rx;
            std::vector<std::string> lines;
            pump_until_lines(eng, cfd, rx, lines, kEmpty + 1u, 40000);
            const auto elapsed_ms =
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            if (elapsed_ms >= 2000) {
                std::fprintf(stderr, "64 Ki empty lines took %lld ms (expected < 2000 ms)\n",
                             static_cast<long long>(elapsed_ms));
            }
            CHECK(elapsed_ms < 2000);
            CHECK(lines.size() == kEmpty + 1u);
            const std::string want_crlf =
                R"({"jsonrpc":"2.0","id":null,"error":{"code":-32700,"message":"The request is not JSON (Expecting value: line 2 column 1 (char 2)), so it was not run."}})";
            const std::string want_lf =
                R"({"jsonrpc":"2.0","id":null,"error":{"code":-32700,"message":"The request is not JSON (Expecting value: line 2 column 1 (char 1)), so it was not run."}})";
            CHECK(!lines.empty() && lines[0] == want_crlf);
            CHECK(lines.size() > 2u && lines[1] == want_lf && lines[kEmpty - 1u] == want_lf);
            CHECK(lines.size() == kEmpty + 1u && lines[kEmpty].find("\"id\":202") != std::string::npos);
            ::close(cfd);
            eng.pump_seat_endpoints();
        }
    }

    // ---- (c) tx_buf backpressure (>= 4 MiB pauses recv/dispatch until peer drains, then resumes) ----
    {
        const int cfd = connect_small_rcvbuf(mcp_a->mcp_socket);
        CHECK(cfd >= 0);
        if (cfd >= 0) {
            eng.pump_seat_endpoints();

            big_sync_calls = 0;
            std::string pipelined;
            constexpr int kTotalCalls = 16; // 16 * 512 KiB = 8 MiB > 4 MiB backpressure threshold
            for (int i = 0; i < kTotalCalls; ++i) pipelined += batch_call(500 + i) + "\n";
            CHECK(write_line_fd(cfd, pipelined));

            for (int p = 0; p < 5; ++p) eng.pump_seat_endpoints();
            const std::size_t tx_held = seps->pending_client_tx_bytes("51", false, 0);
            const std::size_t calls_while_paused = big_sync_calls;
            CHECK(tx_held >= SEM::kTxBackpressureStopReadBytes);
            CHECK(tx_held <= SEM::kMaxClientTxBufBytes);
            CHECK(calls_while_paused > 0u && calls_while_paused < static_cast<std::size_t>(kTotalCalls));

            // Extra pumps while client still does not read MUST keep dispatch paused!
            eng.pump_seat_endpoints();
            eng.pump_seat_endpoints();
            CHECK(big_sync_calls == calls_while_paused);

            // Now drain client socket and pump: backpressure lifts and all 16 replies arrive!
            std::string rx;
            std::vector<std::string> lines;
            pump_until_lines(eng, cfd, rx, lines, kTotalCalls, 8192);
            CHECK(big_sync_calls == static_cast<std::size_t>(kTotalCalls));
            CHECK(lines.size() == static_cast<std::size_t>(kTotalCalls));
            CHECK(seps->pending_client_tx_bytes("51", false, 0) == 0u);
            ::close(cfd);
            eng.pump_seat_endpoints();
        }
    }

    // ---- (d) No timer on an unfinished line (v1 has none; the line limit bounds it): held across ten minutes,
    //          then finished and answered ----
    {
        const int cfd = connect_unix_stream(mcp_a->mcp_socket);
        CHECK(cfd >= 0);
        if (cfd >= 0) {
            eng.pump_seat_endpoints();
            const std::string partial = R"({"jsonrpc":"2.0","id":999,"method":"tools/list")"; // NO trailing newline
            CHECK(::write(cfd, partial.data(), partial.size()) == static_cast<ssize_t>(partial.size()));
            eng.pump_seat_endpoints();
            CHECK(clients_a() == 1u);
            for (int step = 0; step < 600; ++step) {
                clock.advance_ms(1000);
                eng.pump_seat_endpoints();
            }
            CHECK(clients_a() == 1u);
            CHECK(write_line_fd(cfd, "}"));
            std::string rx;
            std::vector<std::string> lines;
            pump_until_lines(eng, cfd, rx, lines, 1, 200);
            CHECK(lines.size() == 1u && lines[0].find("\"id\":999") != std::string::npos &&
                  lines[0].find("\"tools\"") != std::string::npos);
            ::close(cfd);
            for (int p = 0; p < 4; ++p) eng.pump_seat_endpoints();
        }
    }

    // ---- (f) v1's line limit (1 MiB): a longer request is passed over and answered -32600 with its id; the
    //          connection stays up and the requests after it are answered ----
    {
        CHECK(SEM::kMaxSeatRpcLineBytes == (1u << 20));
        const int cfd = connect_unix_stream(mcp_a->mcp_socket);
        CHECK(cfd >= 0);
        if (cfd >= 0) {
            eng.pump_seat_endpoints();
            const std::size_t lim = SEM::kMaxSeatRpcLineBytes;
            std::string stream;
            stream += padded_request("77", lim + 1u) + "\n";             // one byte over: refused
            stream += R"({"jsonrpc":"2.0","id":78,"method":"tools/list"})" "\n";
            stream += padded_request("\"big-1\"", 3u * lim) + "\n";      // passed over across many reads
            stream += R"({"jsonrpc":"2.0","id":79,"method":"tools/list"})" "\n";
            stream += padded_request("80", lim) + "\n";                  // exactly the limit: read and run
            std::size_t max_held = 0;
            {
                const int fl = ::fcntl(cfd, F_GETFL);
                (void)::fcntl(cfd, F_SETFL, fl | O_NONBLOCK);
                std::size_t off = 0;
                for (int spins = 0; off < stream.size() && spins < 20000; ++spins) {
                    const ssize_t n = ::write(cfd, stream.data() + off, stream.size() - off);
                    if (n > 0) off += static_cast<std::size_t>(n);
                    eng.pump_seat_endpoints();
                    max_held = std::max(max_held, seps->endpoint_held_bytes("51", false));
                }
                (void)::fcntl(cfd, F_SETFL, fl);
                CHECK(off == stream.size());
            }
            // The 3 MiB line was never held whole: at most about one line's limit was held at a time.
            CHECK(max_held < 2u * lim);
            std::string rx;
            std::vector<std::string> lines;
            pump_until_lines(eng, cfd, rx, lines, 5, 400);
            CHECK(lines.size() == 5u);
            const std::string* r77 = line_with(lines, "\"id\":77,");
            const std::string* r78 = line_with(lines, "\"id\":78,");
            const std::string* rbig = line_with(lines, "\"id\":\"big-1\"");
            const std::string* r79 = line_with(lines, "\"id\":79,");
            const std::string* r80 = line_with(lines, "\"id\":80,");
            CHECK(r77 != nullptr && r77->find("-32600") != std::string::npos &&
                  r77->find("longer than the 1048576 bytes nexus reads in one line") != std::string::npos);
            CHECK(rbig != nullptr && rbig->find("-32600") != std::string::npos &&
                  rbig->find("longer than the 1048576 bytes") != std::string::npos);
            CHECK(r78 != nullptr && r78->find("\"tools\"") != std::string::npos);
            CHECK(r79 != nullptr && r79->find("\"tools\"") != std::string::npos);
            CHECK(r80 != nullptr && r80->find("longer than") == std::string::npos);
            CHECK(clients_a() == 1u);

            // The ids of refused requests, as v1 answers them (json.loads, then json.dumps): invalid UTF-8 is null;
            // a surrogate encoded in UTF-8 passes (surrogatepass); other characters come back ASCII-escaped; JSON
            // escapes are decoded; a number with a leading zero is not JSON, so null.
            const std::vector<std::pair<std::string, std::string>> ids = {
                {"\"bad\xff\"", "null"},
                {"\"\xed\xa0\x80\"", "\"\\ud800\""},
                {"\"caf\xc3\xa9-\xf0\x9f\x98\x80\"", "\"caf\\u00e9-\\ud83d\\ude00\""},
                {"\"a\\/b\\u0041\"", "\"a/bA\""},
                {"007", "null"},
                {"-0", "0"},
            };
            for (const auto& [raw, want] : ids) {
                CHECK(write_raw_nonblocking_all(cfd, padded_request(raw, 2u * lim) + "\n", eng));
                std::vector<std::string> one;
                pump_until_lines(eng, cfd, rx, one, 1, 400);
                CHECK(one.size() == 1u && one[0].find("\"id\":" + want + ",") != std::string::npos &&
                      one[0].find("-32600") != std::string::npos);
                if (one.size() == 1u && one[0].find("\"id\":" + want + ",") == std::string::npos) {
                    std::fprintf(stderr, "id %s answered as: %.120s\n", want.c_str(), one[0].c_str());
                }
            }

            // An over-long request whose stream ends before its newline is still refused (v1's next_line).
            CHECK(write_raw_nonblocking_all(cfd, padded_request("81", 2u * lim), eng));
            (void)::shutdown(cfd, SHUT_WR);
            std::vector<std::string> tail;
            pump_until_lines(eng, cfd, rx, tail, 1, 400);
            CHECK(tail.size() == 1u && tail[0].find("\"id\":81,") != std::string::npos &&
                  tail[0].find("-32600") != std::string::npos);
            ::close(cfd);
            for (int p = 0; p < 4; ++p) eng.pump_seat_endpoints();
            CHECK(clients_a() == 0u);
        }
    }

    // ---- (g) Any single answer arrives whole, however large and however slowly it is read (v1 delivers any): one of
    //          more than kMaxClientTxBufBytes, read a little every 100 s of loop time, and the one behind it ----
    {
        const int cfd = connect_small_rcvbuf(mcp_a->mcp_socket);
        CHECK(cfd >= 0);
        if (cfd >= 0) {
            eng.pump_seat_endpoints();
            answer_bytes = SEM::kMaxClientTxBufBytes + 1024u;
            CHECK(write_line_fd(cfd, batch_call(600) + "\n" + batch_call(601)));
            for (int p = 0; p < 4; ++p) eng.pump_seat_endpoints();
            CHECK(seps->pending_client_tx_bytes("51", false, 0) > SEM::kMaxClientTxBufBytes - 1024u * 1024u);
            std::string rx;
            std::vector<std::string> lines;
            for (int slow = 0; slow < 20; ++slow) {  // 2,000 s, with something taken every 100
                for (int t = 0; t < 100; ++t) {
                    clock.advance_ms(1000);
                    eng.pump_seat_endpoints();
                }
                char some[4096];
                const ssize_t n = ::recv(cfd, some, sizeof(some), MSG_DONTWAIT);
                CHECK(n > 0);
                if (n > 0) rx.append(some, static_cast<std::size_t>(n));
            }
            CHECK(clients_a() == 1u);
            pump_until_lines(eng, cfd, rx, lines, 2, 8000);
            CHECK(lines.size() == 2u);
            for (std::size_t k = 0; k < lines.size(); ++k) {
                CHECK(lines[k].find("\"id\":" + std::to_string(600 + k) + ",") != std::string::npos);
                CHECK(lines[k].size() > answer_bytes && lines[k].find("batch:seat_a:51:parent:") != std::string::npos);
            }
            ::close(cfd);
            for (int p = 0; p < 4; ++p) eng.pump_seat_endpoints();
        }
    }

    // ---- (g2) Answers that come later pile up only so far: one is replaced by its error when kMaxClientTxBufBytes
    //           already wait behind the one being sent, and not before, whatever that one's size ----
    {
        const int cfd = connect_small_rcvbuf(mcp_a->mcp_socket);
        CHECK(cfd >= 0);
        eng.pump_seat_endpoints();
        std::vector<std::uint64_t> jobs;
        for (int id = 610; id < 614; ++id) {
            wait_job = 0;
            CHECK(write_line_fd(cfd, R"({"jsonrpc":"2.0","id":)" + std::to_string(id) +
                                         R"(,"method":"tools/call","params":{"name":"nexus_child_batch","arguments":{"action":"wait"}}})"));
            for (int p = 0; p < 8 && wait_job == 0; ++p) eng.pump_seat_endpoints();
            CHECK(wait_job != 0);
            jobs.push_back(wait_job);
        }
        // The first, far past the bound, is being sent; 9 MiB and then 18 MiB wait behind it; the fourth is replaced.
        const std::size_t mib = 1024u * 1024u;
        const std::size_t sizes[4] = {20u * mib, 9u * mib, 9u * mib, 9u * mib};
        for (std::size_t k = 0; k < jobs.size(); ++k) {
            broker::BrokerInfraResult done;
            done.ok = true;
            done.text = std::string(sizes[k], 'w');
            done.capability = "nexus_child_batch.wait";
            CHECK(eng.complete_child_batch_wait(jobs[k], done));
            for (int i = 0; i < 4; ++i) {
                (void)eng.drain_async_completions();
                eng.pump_seat_endpoints();
            }
        }
        std::string rx;
        std::vector<std::string> lines;
        pump_until_lines(eng, cfd, rx, lines, 4, 20000);
        CHECK(lines.size() == 4u);
        for (std::size_t k = 0; k < lines.size(); ++k) {
            const bool whole = lines[k].size() > sizes[k];
            CHECK(whole == (k < 3u));
            CHECK(lines[k].find("\"id\":" + std::to_string(610 + k)) != std::string::npos);
        }
        CHECK(lines.size() == 4u && lines[3].find("so it was not sent") != std::string::npos);
        CHECK(clients_a() == 1u);
        ::close(cfd);
        for (int p = 0; p < 4; ++p) eng.pump_seat_endpoints();
    }

    // ---- (g4) A large answer taken in small pieces costs work linear in its length: its buffer is moved down only when
    //           half of it is spent (a few times in all), not after every 64 KiB ----
    {
        class TakesPieces final : public engine::SeatStreamHost {
        public:
            long recv(const engine::SeatStream&, char* buf, std::size_t cap) override {
                if (asked) return kWouldBlock;
                asked = true;
                const std::string line = "x\n";
                line.copy(buf, std::min(cap, line.size()));
                return static_cast<long>(line.size());
            }
            bool at_end(const engine::SeatStream&) override { return false; }
            bool gone(const engine::SeatStream&) override { return false; }
            long send(const engine::SeatStream&, const char*, std::size_t len) override {
                if (sent) return 0;
                sent = true;
                return static_cast<long>(std::min<std::size_t>(len, 65536u));
            }
            std::string dispatch(const engine::SeatStream&, std::string_view, bool&) override {
                return std::string(8u * 1024u * 1024u, 'a');
            }
            std::string empty_line(std::size_t) override { return "e\n"; }
            std::string refusal_line(std::string_view, bool) override { return "r\n"; }
            std::string too_large_line(std::string_view) override { return "t\n"; }
            bool asked = false;
            bool sent = false;
        } host;
        engine::SeatStreamLimits lim;
        lim.line_limit = 1024;
        lim.head_bytes = 16;
        lim.stop_read_tx = lim.conn_tx_cap = lim.budget = 64u * 1024u * 1024u;
        lim.read_chunk = 1024;
        lim.compact_at = 65536;
        lim.reads_per_pump = 1;
        lim.lines_per_pump = 1;
        engine::SeatStreams streams(lim);
        streams.add(1, -1, 0);
        CHECK(streams.read_once(host, 0) == engine::SeatStreams::Read::read);
        CHECK(streams.dispatch_one(host, 0) == engine::SeatStreams::Line::request);
        std::size_t moves = 0;
        std::size_t passes = 0;
        while (streams.at(0).pending_tx() > 0 && passes < 1000) {
            const std::size_t off = streams.at(0).tx_off;
            host.sent = false;
            (void)streams.flush(host, 0);
            if (streams.at(0).tx_off < off) ++moves;
            ++passes;
        }
        CHECK(streams.at(0).pending_tx() == 0u && passes > 100u);
        CHECK(moves <= 12u);  // 8 MiB halved down to 64 KiB, and the emptying
    }

    // ---- (g3) With the budget's worth unsent, no request runs on the endpoint: it waits, is not refused, and runs when
    //           the peer that was behind has read ----
    {
        seps->set_endpoint_memory_budget_for_test(1024u * 1024u);
        const int behind = connect_small_rcvbuf(mcp_a->mcp_socket);
        const int other = connect_unix_stream(mcp_a->mcp_socket);
        CHECK(behind >= 0 && other >= 0);
        eng.pump_seat_endpoints();
        answer_bytes = 3u * 1024u * 1024u;
        CHECK(write_line_fd(behind, batch_call(620)));
        for (int p = 0; p < 4; ++p) eng.pump_seat_endpoints();
        const std::size_t calls_before = big_sync_calls;
        CHECK(write_line_fd(other, batch_call(621)));
        for (int p = 0; p < 8; ++p) eng.pump_seat_endpoints();
        CHECK(big_sync_calls == calls_before);
        std::string rx1, rx2;
        std::vector<std::string> l1, l2;
        pump_until_lines(eng, behind, rx1, l1, 1, 4000);
        pump_until_lines(eng, other, rx2, l2, 1, 4000);
        CHECK(l1.size() == 1u && l1[0].size() > answer_bytes);
        CHECK(l2.size() == 1u && l2[0].size() > answer_bytes && l2[0].find("\"id\":621,") != std::string::npos);
        ::close(behind);
        ::close(other);
        for (int p = 0; p < 4; ++p) eng.pump_seat_endpoints();
        seps->set_endpoint_memory_budget_for_test(SEM::kEndpointMemoryBudgetBytes);
    }

    // ---- (h) Only a peer that stops reading altogether is closed: answers waiting and none taken for 120 s of loop
    //          time; a long gap between passes (a sleeping laptop) is not counted, and taking any restarts it ----
    {
        const int cfd = connect_small_rcvbuf(mcp_a->mcp_socket);
        CHECK(cfd >= 0);
        if (cfd >= 0) {
            eng.pump_seat_endpoints();
            answer_bytes = 2u * 1024u * 1024u;
            CHECK(write_line_fd(cfd, batch_call(700)));
            for (int p = 0; p < 4; ++p) eng.pump_seat_endpoints();
            CHECK(seps->pending_client_tx_bytes("51", false, 0) > 0u);

            clock.advance_ms(10u * 60u * 1000u);  // one pass after a ten-minute gap counts one second
            eng.pump_seat_endpoints();
            for (int s = 0; s < 100; ++s) {
                clock.advance_ms(1000);
                eng.pump_seat_endpoints();
            }
            CHECK(clients_a() == 1u);  // 101 s with nothing taken

            char sink[65536];
            CHECK(::recv(cfd, sink, sizeof(sink), MSG_DONTWAIT) > 0);  // the peer takes some
            for (int s = 0; s < 100; ++s) {
                clock.advance_ms(1000);
                eng.pump_seat_endpoints();
            }
            CHECK(clients_a() == 1u);
            for (int s = 0; s < 25; ++s) {
                clock.advance_ms(1000);
                eng.pump_seat_endpoints();
            }
            CHECK(clients_a() == 0u);  // 125 s with nothing taken: closed
            ::close(cfd);
        }
    }

    // ---- (i) The endpoint's memory budget (made small here): at it, an unfinished request is passed over and
    //          refused (its id found even when it began short), an answer is delivered whole all the same (the call
    //          ran), a new request waits in the kernel, and
    //          everything moves again once the held bytes are taken ----
    {
        constexpr std::size_t kBudget = 2u * 1024u * 1024u;
        seps->set_endpoint_memory_budget_for_test(kBudget);
        const int s_fd = connect_small_rcvbuf(mcp_a->mcp_socket);  // a peer that does not read for now
        const int p1 = connect_unix_stream(mcp_a->mcp_socket);
        const int p2 = connect_unix_stream(mcp_a->mcp_socket);
        const int p4 = connect_unix_stream(mcp_a->mcp_socket);
        const int p5 = connect_unix_stream(mcp_a->mcp_socket);
        CHECK(s_fd >= 0 && p1 >= 0 && p2 >= 0 && p4 >= 0 && p5 >= 0);
        if (s_fd >= 0 && p1 >= 0 && p2 >= 0 && p4 >= 0 && p5 >= 0) {
            for (int p = 0; p < 4; ++p) eng.pump_seat_endpoints();
            CHECK(clients_a() == 5u);

            // S is answered 1.9 MiB it does not read: the kernel takes some, the rest is held.
            answer_bytes = 1900u * 1024u;
            CHECK(write_line_fd(s_fd, batch_call(900)));
            for (int p = 0; p < 4; ++p) eng.pump_seat_endpoints();
            const std::size_t held_s = seps->endpoint_held_bytes("51", false);
            CHECK(held_s > 0u && held_s <= kBudget);
            const std::size_t room = kBudget - held_s;
            CHECK(room > 200u * 1024u && room < SEM::kMaxSeatRpcLineBytes);

            // P1 starts a request it has not finished: with P5's start below, the endpoint then holds 100 bytes
            // less than the budget less S's next request line, so that request runs (under the budget) but its
            // small answer does not fit.
            const std::size_t s_line = batch_call(903).size() + 1u;
            const std::string p5_start = R"({"jsonrpc":"2.0",)";
            const std::size_t target = kBudget - s_line - 100u;
            const std::size_t p1_len = target - held_s - p5_start.size();
            const std::string p1_req = padded_request("901", p1_len + 64u * 1024u);
            const std::string p1_head = p1_req.substr(0, p1_len);
            CHECK(write_raw_nonblocking_all(p1, p1_head, eng));
            for (int p = 0; p < 8; ++p) eng.pump_seat_endpoints();
            CHECK(seps->endpoint_held_bytes("51", false) == target - p5_start.size());

            // P2's unfinished request crosses the budget: passed over (its bytes given back) and refused at its end.
            CHECK(write_raw_nonblocking_all(p2, padded_request("902", 300u * 1024u), eng));
            for (int p = 0; p < 8; ++p) eng.pump_seat_endpoints();
            CHECK(seps->endpoint_held_bytes("51", false) <= kBudget + 16384u);
            CHECK(write_line_fd(p2, ""));
            std::string p2_rx;
            std::vector<std::string> p2_lines;
            pump_until_lines(eng, p2, p2_rx, p2_lines, 1, 200);
            CHECK(p2_lines.size() == 1u && p2_lines[0].find("\"id\":902,") != std::string::npos &&
                  p2_lines[0].find("-32603") != std::string::npos &&
                  p2_lines[0].find("The request was not run: nexus already holds") != std::string::npos);

            // P5 begins a request with only its first bytes, before its id.
            CHECK(write_raw_nonblocking_all(p5, p5_start, eng));
            for (int p = 0; p < 4; ++p) eng.pump_seat_endpoints();
            CHECK(seps->endpoint_held_bytes("51", false) == target);

            // S asks again for a small answer: there is no room for it, but the call ran, so it is delivered all the
            // same (held for S, who is not reading), which puts the endpoint at its budget.
            answer_bytes = 400u;
            CHECK(write_line_fd(s_fd, batch_call(903)));
            for (int p = 0; p < 4; ++p) eng.pump_seat_endpoints();
            CHECK(seps->endpoint_held_bytes("51", false) >= kBudget);
            CHECK(seps->endpoint_held_bytes("51", false) <= kBudget + SEM::kAlwaysQueuedAnswerBytes);

            // At the budget a new request is not read: P4's waits in the kernel.
            const std::size_t calls_before = big_sync_calls;
            CHECK(write_line_fd(p4, batch_call(904)));
            for (int p = 0; p < 8; ++p) eng.pump_seat_endpoints();
            std::string p4_rx;
            std::vector<std::string> p4_lines;
            read_available_lines(p4, p4_rx, p4_lines);
            CHECK(p4_lines.empty());
            CHECK(big_sync_calls == calls_before);
            CHECK(clients_a() == 5u);

            // The rest of P5's request comes at the budget: passed over and refused, its kept head topped up from
            // the bytes that followed, so its id is found.
            CHECK(write_line_fd(p5, R"("id":"p5-id","method":"tools/list"})"));
            std::string p5_rx;
            std::vector<std::string> p5_lines;
            pump_until_lines(eng, p5, p5_rx, p5_lines, 1, 200);
            CHECK(p5_lines.size() == 1u && p5_lines[0].find("\"id\":\"p5-id\"") != std::string::npos &&
                  p5_lines[0].find("The request was not run: nexus already holds") != std::string::npos);
            read_available_lines(p4, p4_rx, p4_lines);
            CHECK(p4_lines.empty());

            // More of P1's unfinished request comes while the endpoint is at its budget: it is passed over (its
            // bytes given back) and refused at its end, and with the room that frees, P4's request is read and run;
            // its answer (1 MiB) is larger than the room left, and arrives whole all the same.
            answer_bytes = 1024u * 1024u;
            CHECK(write_raw_nonblocking_all(p1, p1_req.substr(p1_len) + "\n", eng));
            std::string p1_rx;
            std::vector<std::string> p1_lines;
            pump_until_lines(eng, p1, p1_rx, p1_lines, 1, 400);
            CHECK(p1_lines.size() == 1u && p1_lines[0].find("\"id\":901,") != std::string::npos &&
                  p1_lines[0].find("The request was not run: nexus already holds") != std::string::npos);
            pump_until_lines(eng, p4, p4_rx, p4_lines, 1, 400);
            CHECK(p4_lines.size() == 1u && p4_lines[0].find("\"id\":904,") != std::string::npos &&
                  p4_lines[0].size() > answer_bytes);

            // S reads at last: its whole first answer, then its small second one.
            std::string s_rx;
            std::vector<std::string> s_lines;
            pump_until_lines(eng, s_fd, s_rx, s_lines, 2, 4000);
            CHECK(s_lines.size() == 2u);
            CHECK(!s_lines.empty() && s_lines[0].find("\"id\":900,") != std::string::npos &&
                  s_lines[0].size() > 1900u * 1024u);
            CHECK(s_lines.size() == 2u && s_lines[1].find("\"id\":903,") != std::string::npos &&
                  s_lines[1].find("batch:seat_a:51:parent:") != std::string::npos);
            CHECK(clients_a() == 5u);
        }
        for (int fd : {s_fd, p1, p2, p4, p5}) {
            if (fd >= 0) ::close(fd);
        }
        for (int p = 0; p < 8 && clients_a() > 0u; ++p) eng.pump_seat_endpoints();
        seps->set_endpoint_memory_budget_for_test(SEM::kEndpointMemoryBudgetBytes);
    }

    // ---- (j) Descriptors: the server raised its open-file limit at start; a connection that would take one of the
    //          reserved descriptors (a small limit injected here) is closed at once, the others are served ----
    {
        struct rlimit now_rl{};
        CHECK(::getrlimit(RLIMIT_NOFILE, &now_rl) == 0);
        CHECK(seps->fd_soft_limit() == static_cast<std::uint64_t>(now_rl.rlim_cur));
        CHECK(now_rl.rlim_cur > 256u);  // raised past macOS's 256 at start
        const std::uint64_t real_limit = seps->fd_soft_limit();
        const int first = connect_with_the_lane_done(eng, mcp_a->mcp_socket);
        CHECK(clients_a() == 1u);
        std::vector<int> fds;
        for (int i = 0; i < 8; ++i) fds.push_back(connect_unix_stream(mcp_a->mcp_socket));
        const int probe = ::dup(STDERR_FILENO);  // the lowest free descriptor
        CHECK(probe >= 0);
        if (probe >= 0) ::close(probe);
        seps->set_fd_limit_for_test(static_cast<std::uint64_t>(probe) + 5u, 2u, 0u);  // three free above the reserve
        for (int p = 0; p < 8; ++p) eng.pump_seat_endpoints();
        CHECK(clients_a() == 4u);  // the first, and three
        std::size_t ended = 0;
        for (const auto by = std::chrono::steady_clock::now() + std::chrono::seconds(30);
             ended < 5u && std::chrono::steady_clock::now() < by;) {
            ended = 0;
            for (int fd : fds) {
                if (fd >= 0 && at_its_end(fd, 1)) ++ended;
            }
        }
        CHECK(ended == 5u);  // closed at once, never left queued
        CHECK(!seps->wait_for_io(5));  // and nothing is left for the loop to spin on
        fds.push_back(first);
        for (int fd : fds) {
            if (fd >= 0) ::close(fd);
        }
        for (int p = 0; p < 8 && clients_a() > 0u; ++p) eng.pump_seat_endpoints();
        CHECK(clients_a() == 0u);
        seps->set_fd_limit_for_test(real_limit, SEM::kFdReserve);
    }

    // ---- (k) Out of descriptors: accept fails, and the listener is not polled again for kAcceptPauseMs of loop
    //          time (no spin); then the waiting connections are taken (Linux keeps them queued; macOS's kernel
    //          drops a connection whose accept had no descriptor), and a new one is kept ----
    {
        const int first = connect_with_the_lane_done(eng, mcp_a->mcp_socket);
        CHECK(clients_a() == 1u);
        const int c1 = connect_unix_stream(mcp_a->mcp_socket);
        const int c2 = connect_unix_stream(mcp_a->mcp_socket);
        CHECK(c1 >= 0 && c2 >= 0);
        struct rlimit saved{};
        CHECK(::getrlimit(RLIMIT_NOFILE, &saved) == 0);
        const int probe = ::dup(STDERR_FILENO);
        CHECK(probe >= 0);
        if (probe >= 0) ::close(probe);
        struct rlimit low = saved;
        low.rlim_cur = static_cast<rlim_t>(probe);  // not one descriptor free
        CHECK(::setrlimit(RLIMIT_NOFILE, &low) == 0);
        eng.pump_seat_endpoints();
        const bool woke = seps->wait_for_io(5);
        CHECK(::setrlimit(RLIMIT_NOFILE, &saved) == 0);
        CHECK(clients_a() == 1u);
        CHECK(!woke);
        eng.pump_seat_endpoints();
        CHECK(clients_a() == 1u);  // still paused on the loop clock
        // The clock is set back an hour: the pause still ends within kAcceptPauseMs of the clock as it now reads,
        // not an hour later.
        clock.step_back_ms(3600000u);
        for (int p = 0; p < 4 && clients_a() < 3u; ++p) eng.pump_seat_endpoints();
#if defined(__linux__)
        CHECK(clients_a() == 3u);
#endif
        clock.advance_ms(3600000u + SEM::kAcceptPauseMs);  // back to the clock before, past the pause
        const std::size_t before_new = clients_a();
        const int c3 = connect_unix_stream(mcp_a->mcp_socket);
        CHECK(c3 >= 0);
        for (int p = 0; p < 4 && clients_a() == before_new; ++p) eng.pump_seat_endpoints();
        CHECK(clients_a() == before_new + 1u);
        for (int fd : {first, c1, c2, c3}) {
            if (fd >= 0) ::close(fd);
        }
        for (int p = 0; p < 8 && clients_a() > 0u; ++p) eng.pump_seat_endpoints();
    }

    // ---- (l) Growth at the budget is bounded: a peer that never reads sends tiny requests, each answered with a
    //          small error that passes the bounds; once the endpoint is at its budget and the connection has more
    //          than kAtBudgetDispatchStopBytes unsent, no more of its requests run and it is not read (not even to
    //          pass over an unfinished line, whose refusal would be one more error owed) until it reads; then every
    //          request is answered ----
    {
        constexpr std::size_t kBudget = 256u * 1024u;
        constexpr int kRequests = 32768;  // 64 KiB of "x\n", each answered -32700 (about 90 bytes)
        seps->set_endpoint_memory_budget_for_test(kBudget);
        const int x = connect_small_rcvbuf(mcp_a->mcp_socket);
        CHECK(x >= 0);
        if (x >= 0) {
            eng.pump_seat_endpoints();
            // Then an unfinished "x", and a second wave of 32768 "\nx": at the budget, read, each newline would pass
            // over and refuse an unfinished line, one error owed for every two bytes read.
            std::string flood;
            for (int i = 0; i < kRequests; ++i) flood += "x\n";
            flood += "x";
            for (int i = 0; i < kRequests; ++i) flood += "\nx";
            std::size_t max_held = 0;
            const int fl = ::fcntl(x, F_GETFL);
            (void)::fcntl(x, F_SETFL, fl | O_NONBLOCK);
            std::size_t off = 0;
            for (int spins = 0; spins < 20000 && (off < flood.size() || spins < 2000); ++spins) {  // 64 a pass
                if (off < flood.size()) {
                    const ssize_t n = ::write(x, flood.data() + off, flood.size() - off);
                    if (n > 0) off += static_cast<std::size_t>(n);
                }
                eng.pump_seat_endpoints();
                max_held = std::max(max_held, seps->endpoint_held_bytes("51", false));
            }
            CHECK(off == flood.size());
            CHECK(max_held >= kBudget);  // it reached the budget
            // At most: the budget, the connection's kAtBudgetDispatchStopBytes, one more answer and one read.
            const std::size_t bound =
                kBudget + SEM::kAtBudgetDispatchStopBytes + SEM::kAlwaysQueuedAnswerBytes + 16384u;
            if (max_held > bound) std::fprintf(stderr, "held %zu past the bound %zu\n", max_held, bound);
            CHECK(max_held <= bound);
            // The peer reads: every request is answered.
            std::string rx;
            std::vector<std::string> lines;
            pump_until_lines(eng, x, rx, lines, 2u * static_cast<std::size_t>(kRequests), 400000);
            if (lines.size() != 2u * static_cast<std::size_t>(kRequests)) {
                std::fprintf(stderr, "(l) %zu answers of %d, max held %zu, clients %zu, first '%s'\n", lines.size(),
                             kRequests, max_held, clients_a(), lines.empty() ? "" : lines[0].c_str());
            }
            CHECK(lines.size() == 2u * static_cast<std::size_t>(kRequests));  // one answer for every line
            CHECK(!lines.empty() && lines.back().find("\"error\"") != std::string::npos);
            ::close(x);
        }
        for (int p = 0; p < 8 && clients_a() > 0u; ++p) eng.pump_seat_endpoints();
        seps->set_endpoint_memory_budget_for_test(SEM::kEndpointMemoryBudgetBytes);
    }

    // ---- (m) The open-call count at the end of a stream: a notification leaves none (the connection closes at once,
    //          unanswered); a request answered later holds the connection until its answer is sent; a call with no
    //          deadline is waited for without end while the peer is there to read, as v1 does; once the peer has gone,
    //          for kEndOfStreamWaitMs of loop time, then the connection closes and the call is cancelled ----
    {
        // A notification, then the end of the stream: nothing is open, so the connection closes at once.
        const int n_fd = connect_unix_stream(mcp_a->mcp_socket);
        CHECK(n_fd >= 0);
        eng.pump_seat_endpoints();
        CHECK(write_line_fd(n_fd, R"({"jsonrpc":"2.0","method":"notifications/initialized"})"));
        (void)::shutdown(n_fd, SHUT_WR);
        for (int p = 0; p < 8 && clients_a() > 0u; ++p) eng.pump_seat_endpoints();
        CHECK(clients_a() == 0u);
        {
            CHECK(at_its_end(n_fd));  // closed, and nothing was sent
        }
        ::close(n_fd);

        // A request answered later (a child batch wait), then the end of the stream: the connection waits for it.
        const int w_fd = connect_unix_stream(mcp_a->mcp_socket);
        CHECK(w_fd >= 0);
        eng.pump_seat_endpoints();
        wait_job = 0;
        constexpr std::size_t kOpenRequestBytes = 3000;
        std::string w_call = R"({"jsonrpc":"2.0","id":1201,"method":"tools/call","params":{"name":"nexus_child_batch","arguments":{"action":"wait"}}})";
        w_call.resize(kOpenRequestBytes, ' ');
        CHECK(write_line_fd(w_fd, w_call));
        for (int p = 0; p < 8 && wait_job == 0; ++p) eng.pump_seat_endpoints();
        CHECK(wait_job != 0);
        (void)::shutdown(w_fd, SHUT_WR);
        for (int p = 0; p < 16; ++p) {
            clock.advance_ms(1000);
            eng.pump_seat_endpoints();
        }
        CHECK(clients_a() == 1u);  // the call is open
        // It is counted with its request until it is answered, however large that was.
        CHECK(seps->endpoint_held_bytes("51", false) >= kOpenRequestBytes + SEM::kAlwaysQueuedAnswerBytes);
        broker::BrokerInfraResult done;
        done.ok = true;
        done.text = "waited-1201";
        done.capability = "nexus_child_batch.wait";
        CHECK(eng.complete_child_batch_wait(wait_job, done));
        std::string w_rx;
        std::vector<std::string> w_lines;
        for (int i = 0; i < 400 && w_lines.empty(); ++i) {
            (void)eng.drain_async_completions();
            eng.pump_seat_endpoints();
            read_available_lines(w_fd, w_rx, w_lines);
            if (w_lines.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        CHECK(w_lines.size() == 1u && w_lines[0].find("\"id\":1201") != std::string::npos &&
              w_lines[0].find("waited-1201") != std::string::npos);
        for (int p = 0; p < 8 && clients_a() > 0u; ++p) eng.pump_seat_endpoints();
        CHECK(clients_a() == 0u);  // answered, then closed
        ::close(w_fd);

        // A call with no deadline, then the end of the stream: waited for as long as the peer is there.
        const int e_fd = connect_unix_stream(mcp_a->mcp_socket);
        CHECK(e_fd >= 0);
        eng.pump_seat_endpoints();
        CHECK(write_line_fd(e_fd, R"({"jsonrpc":"2.0","id":1202,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})"));
        for (int i = 0; i < 400 && endless_started.load() == 0; ++i) {
            eng.pump_seat_endpoints();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        CHECK(endless_started.load() == 1);
        (void)::shutdown(e_fd, SHUT_WR);
        eng.pump_seat_endpoints();
        for (int s = 0; s < 600; ++s) {
            clock.advance_ms(1000);
            eng.pump_seat_endpoints();
        }
        CHECK(clients_a() == 1u);  // ten minutes, half closed: still waited for
        CHECK(endless_cancelled.load() == 0);
        ::close(e_fd);  // now it has gone: waited for, but not forever
        for (int s = 0; s < 118; ++s) {
            clock.advance_ms(1000);
            eng.pump_seat_endpoints();
        }
        CHECK(clients_a() == 1u);  // 118 s: still waited for
        CHECK(endless_cancelled.load() == 0);
        for (int s = 0; s < 4; ++s) {
            clock.advance_ms(1000);
            eng.pump_seat_endpoints();
        }
        CHECK(clients_a() == 0u);  // past 120 s: closed
        for (int i = 0; i < 400 && endless_cancelled.load() == 0; ++i) {
            (void)eng.drain_async_completions();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        CHECK(endless_cancelled.load() == 1);  // and its call cancelled
    }

    // ---- (n) A request that comes back to the loop (nexus_game_call ticks the bus, which pumps the endpoints): the
    //          pass running it is not entered again. Its client has already closed its writing side and another waits
    //          to be accepted, the two ways a nested pass moved or freed the connection being served ----
    {
        const std::string game =
            R"(,"method":"tools/call","params":{"name":"nexus_game_call","arguments":)"
            R"({"module":"scripts/views/theme.star","fn":"resolve_theme","args":[]}}})";
        for (int round = 0; round < 8; ++round) {
            const int g_fd = connect_unix_stream(mcp_a->mcp_socket);
            CHECK(g_fd >= 0);
            if (g_fd < 0) break;
            eng.pump_seat_endpoints();
            std::string calls;
            for (int i = 0; i < 40; ++i) calls += R"({"jsonrpc":"2.0","id":)" + std::to_string(3000 + i) + game + "\n";
            CHECK(write_line_fd(g_fd, calls));
            (void)::shutdown(g_fd, SHUT_WR);
            std::vector<int> waiting;
            for (int i = 0; i < 12; ++i) waiting.push_back(connect_unix_stream(mcp_a->mcp_socket));
            std::string rx;
            std::vector<std::string> lines;
            pump_until_lines(eng, g_fd, rx, lines, 40, 400);
            CHECK(lines.size() == 40u);
            bool in_order = lines.size() == 40u;
            for (std::size_t i = 0; in_order && i < lines.size(); ++i) {
                in_order = lines[i].find("\"id\":" + std::to_string(3000 + i)) != std::string::npos;
            }
            CHECK(in_order);
            ::close(g_fd);
            for (const int w : waiting) {
                CHECK(w >= 0);
                if (w >= 0) ::close(w);
            }
            for (int p = 0; p < 4; ++p) eng.pump_seat_endpoints();
            CHECK(clients_a() == 0u);
            CHECK(seps->endpoint_held_bytes("51", false) == 0u);  // the count did not drift
        }
    }

    // ---- (o) Every client numbers its requests from its own start: the same id on two connections of a tab, and on
    //          a third after they closed, is answered each time; ping is answered and a notification is not (v1) ----
    {
        const std::string hello = R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{}})";
        int two[2] = {connect_unix_stream(mcp_a->mcp_socket), connect_unix_stream(mcp_a->mcp_socket)};
        for (const int fd : two) {
            CHECK(fd >= 0);
            CHECK(write_line_fd(fd, hello));
            CHECK(write_line_fd(fd, R"({"jsonrpc":"2.0","method":"notifications/cancelled","params":{"requestId":9}})"));
            CHECK(write_line_fd(fd, R"({"jsonrpc":"2.0","id":2,"method":"ping"})"));
            std::string rx;
            std::vector<std::string> lines;
            pump_until_lines(eng, fd, rx, lines, 2, 200);
            CHECK(lines.size() == 2u && lines[0].find("serverInfo") != std::string::npos &&
                  lines[1].find("\"id\":2") != std::string::npos && lines[1].find("\"result\":{}") != std::string::npos);
        }
        for (const int fd : two) ::close(fd);
        for (int p = 0; p < 4; ++p) eng.pump_seat_endpoints();
        const int again = connect_unix_stream(mcp_a->mcp_socket);
        CHECK(write_line_fd(again, hello));
        std::string rx;
        std::vector<std::string> lines;
        pump_until_lines(eng, again, rx, lines, 1, 200);
        CHECK(lines.size() == 1u && lines[0].find("serverInfo") != std::string::npos);
        ::close(again);
        for (int p = 0; p < 4; ++p) eng.pump_seat_endpoints();
    }

    // ---- (p) One pass runs at most kMaxRequestsPerPass requests over all connections, and the next pass goes on where
    //          it stopped: a seat with many connections, each full of requests, does not keep another seat waiting ----
    {
        answer_bytes = 16;
        big_sync_calls = 0;
        std::vector<int> fds;
        std::string many;
        for (int i = 0; i < 48; ++i) many += batch_call(7000 + i) + "\n";
        for (int i = 0; i < 20; ++i) {
            fds.push_back(connect_unix_stream(mcp_a->mcp_socket));
            CHECK(fds.back() >= 0 && write_line_fd(fds.back(), many));
        }
        const int b_fd = connect_unix_stream(mcp_b->mcp_socket);
        CHECK(b_fd >= 0 && write_line_fd(b_fd, R"({"jsonrpc":"2.0","id":5,"method":"tools/list"})"));
        std::string b_rx;
        std::vector<std::string> b_lines;
        std::size_t most = 0;
        std::size_t before = 0;
        int b_passes = 0;
        for (int p = 0; p < 200 && big_sync_calls < 20u * 48u; ++p) {
            eng.pump_seat_endpoints();
            most = std::max(most, big_sync_calls - before);
            before = big_sync_calls;
            if (b_lines.empty()) {
                ++b_passes;
                read_available_lines(b_fd, b_rx, b_lines);
            }
        }
        CHECK(big_sync_calls == 20u * 48u);
        CHECK(most <= SEM::kMaxRequestsPerPass);
        CHECK(b_lines.size() == 1u && b_passes <= 2);
        for (const int fd : fds) ::close(fd);
        ::close(b_fd);
        for (int p = 0; p < 8; ++p) eng.pump_seat_endpoints();
    }

    // ---- (r) An endpoint released, and opened again, by a request running on it (a driver stopped or restarted from
    //          inside a call): the pass goes on, runs nothing more of the old endpoint, and closes it when it ends ----
    {
        drivers::SessionConfig rc = sa;
        rc.session_id = "61";
        drivers::DriverSessionManager::SeatMcpBinding old_ep;
        drivers::DriverSessionManager::SeatMcpBinding new_ep;
        CHECK(seps->acquire(rc, /*admin=*/true, /*is_child=*/false, old_ep).is_ok());
        const int one = connect_unix_stream(old_ep.mcp_socket);
        const int two = connect_unix_stream(old_ep.mcp_socket);
        CHECK(one >= 0 && two >= 0);
        eng.pump_seat_endpoints();
        const std::size_t calls_before = big_sync_calls;
        during_call = [&]() {
            CHECK(seps->acquire(rc, /*admin=*/true, /*is_child=*/false, new_ep).is_ok());  // releases the old one first
            eng.pump_seat_endpoints();
        };
        const std::string calls = batch_call(8001) + "\n" + batch_call(8002) + "\n";
        CHECK(write_line_fd(one, calls) && write_line_fd(two, calls));
        for (int p = 0; p < 8; ++p) eng.pump_seat_endpoints();
        CHECK(big_sync_calls == calls_before + 1u);
        char byte = 0;
        for (const int fd : {one, two}) {
            struct pollfd gone{fd, POLLIN, 0};
            CHECK(::poll(&gone, 1, 1000) == 1);
            ssize_t n = 1;
            struct pollfd until_closed{fd, POLLIN, 0};  // the seat's lane closes it, a moment after the pass
            while (n > 0 && ::poll(&until_closed, 1, 5000) == 1) n = ::recv(fd, &byte, 1, MSG_DONTWAIT);
            CHECK(n == 0 || (n < 0 && errno == ECONNRESET));  // closed by the server
            ::close(fd);
        }
        CHECK(!new_ep.mcp_socket.empty() && new_ep.mcp_socket != old_ep.mcp_socket);
        const int again = connect_unix_stream(new_ep.mcp_socket);
        CHECK(again >= 0 && write_line_fd(again, batch_call(8003)));
        std::string rx;
        std::vector<std::string> lines;
        pump_until_lines(eng, again, rx, lines, 1, 200);
        CHECK(lines.size() == 1u && lines[0].find("\"id\":8003") != std::string::npos);
        ::close(again);
        seps->release("61", false);
    }

    // ---- (q) A descriptor sent with a request, a socket whose close waits minutes: taken and closed at once, whether
    //          it was read with the request or still queued when the connection closed ----
    {
        const int cfd = connect_unix_stream(mcp_a->mcp_socket);
        CHECK(cfd >= 0);
        eng.pump_seat_endpoints();
        int l1 = -1, p1 = -1, l2 = -1, p2 = -1;
        const int first = lingering_tcp(l1, p1);
        CHECK(send_with_fd(cfd, "{\"jsonrpc\":\"2.0\",\"id\":8,\"method\":\"tools/list\"}\n", first));
        const auto t0 = std::chrono::steady_clock::now();
        std::string rx;
        std::vector<std::string> lines;
        pump_until_lines(eng, cfd, rx, lines, 1, 200);
        CHECK(lines.size() == 1u && lines[0].find("\"id\":8") != std::string::npos);
        CHECK(reset_within(p1, 5000));
        const int second = lingering_tcp(l2, p2);
        CHECK(send_with_fd(cfd, "x", second));
        seps->release("51", false);  // the last section that uses this endpoint
        CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(10));
        CHECK(reset_within(p2, 5000));  // taken out of the connection as it closed, for its linger is the AI's choice
        for (const int fd : {p1, p2, l1, l2, cfd}) ::close(fd);
        for (int p = 0; p < 4; ++p) eng.pump_seat_endpoints();
    }

    // ---- (r) The same socket inside the one that is passed, in a connection nobody has accepted yet, and in a socket
    //          inside that one: each is taken out and reset, and nobody waits ----
    {
        drivers::SessionConfig sa;
        sa.session_id = "51";
        sa.ai_name = "seat_a";
        sa.harness = drivers::Harness::Claude;
        drivers::DriverSessionManager::SeatMcpBinding a2, b2;
        CHECK(seps->acquire(sa, /*admin=*/true, /*is_child=*/false, a2).is_ok());
        drivers::SessionConfig sb = sa;
        sb.session_id = "62";
        sb.ai_name = "seat_b";
        CHECK(seps->acquire(sb, /*admin=*/true, /*is_child=*/false, b2).is_ok());
        const int cfd = connect_unix_stream(a2.mcp_socket);
        const int other = connect_unix_stream(b2.mcp_socket);
        CHECK(cfd >= 0 && other >= 0);
        eng.pump_seat_endpoints();
        int l = -1, p = -1, out[2] = {-1, -1};
        CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, out) == 0);
        CHECK(send_with_fd(out[1], "x", lingering_tcp(l, p)));
        CHECK(send_with_fd(cfd, "{\"jsonrpc\":\"2.0\",\"id\":81,\"method\":\"tools/list\"}\n", out[0]));
        ::close(out[1]);
        const auto t0 = std::chrono::steady_clock::now();
        std::string rx_passed;
        std::vector<std::string> lines_passed;
        pump_until_lines(eng, cfd, rx_passed, lines_passed, 1);  // answered: what came with it is taken
        CHECK(lines_passed.size() == 1u && lines_passed[0].find("\"id\":81") != std::string::npos);
        // Closed, and its close waited for nothing: well before the linger's five minutes.
        for (const auto by = t0 + std::chrono::seconds(5);
             seps->passed_closing("51", false) != 0u && std::chrono::steady_clock::now() < by;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        CHECK(seps->passed_closing("51", false) == 0u);
#if !defined(__APPLE__)  // whose kernel may have dropped the inner one itself by then, and waits out its linger apart
        CHECK(reset_within(p, 5000));
#endif
        CHECK(write_line_fd(other, batch_call(82)));
        std::string rx, rx_other;
        std::vector<std::string> lines, lines_other;
        pump_until_lines(eng, other, rx_other, lines_other, 1, 200);
        CHECK(lines_other.size() == 1u && lines_other[0].find("\"id\":82") != std::string::npos);
        // In a socket of messages, behind an empty one: an empty message is not the end there.
        int gl = -1, gp = -1, gram[2] = {-1, -1};
        CHECK(::socketpair(AF_UNIX, SOCK_DGRAM, 0, gram) == 0);
        CHECK(::send(gram[1], "", 0, 0) == 0);
        CHECK(send_with_fd(gram[1], "x", lingering_tcp(gl, gp)));
        CHECK(send_with_fd(cfd, "{\"jsonrpc\":\"2.0\",\"id\":84,\"method\":\"tools/list\"}\n", gram[0]));
        ::close(gram[1]);
        lines_passed.clear();
        pump_until_lines(eng, cfd, rx_passed, lines_passed, 1);
        CHECK(lines_passed.size() == 1u && lines_passed[0].find("\"id\":84") != std::string::npos);
        for (const auto by = std::chrono::steady_clock::now() + std::chrono::seconds(5);
             seps->passed_closing("51", false) != 0u && std::chrono::steady_clock::now() < by;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        CHECK(seps->passed_closing("51", false) == 0u);
#if !defined(__APPLE__)
        CHECK(reset_within(gp, 5000));
#endif
        for (const int fd : {gl, gp}) ::close(fd);
        // The connection that passed it goes away too, and its endpoint with it, and one that was never accepted.
        ::close(cfd);
        eng.pump_seat_endpoints();
        const int late = connect_unix_stream(a2.mcp_socket);
        int ll = -1, lp = -1;
        CHECK(late >= 0);
#if defined(__APPLE__)
        // Not a socket inside a socket here: macOS itself drops what is queued in one that only a connection nobody accepted
        // holds, sometimes before the server closes, and has no program wait for that linger.
        CHECK(send_with_fd(late, "x", lingering_tcp(ll, lp)));
#else
        int deep[2] = {-1, -1};
        CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, deep) == 0);
        CHECK(send_with_fd(deep[1], "x", lingering_tcp(ll, lp)));
        CHECK(send_with_fd(late, "x", deep[0]));
        ::close(deep[1]);
#endif
        seps->release("51", false);
        const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        if (took >= 10.0) std::fprintf(stderr, "the loop waited %.1f s for a nested lingering socket\n", took);
        CHECK(took < 10.0);
        CHECK(reset_within(lp, 5000));
        for (const int fd : {p, l, lp, ll, late}) ::close(fd);
        // The AI's next endpoint is read as before.
        drivers::DriverSessionManager::SeatMcpBinding a3;
        CHECK(seps->acquire(sa, /*admin=*/true, /*is_child=*/false, a3).is_ok());
        const int again = connect_unix_stream(a3.mcp_socket);
        CHECK(again >= 0 && write_line_fd(again, batch_call(83)));
        for (int i = 0; i < 5000 && lines.empty(); ++i) {  // bounded: 5 s for the close to end
            pump_until_lines(eng, again, rx, lines, 1, 1);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(lines.size() == 1u && lines[0].find("\"id\":83") != std::string::npos);
        ::close(again);
        ::close(other);
        seps->release("51", false);
        seps->release("62", false);
    }

    // ---- (s) With no descriptor free but those the server keeps back, none is taken from an AI: a request waits, and is
    //          read when there is one; what is queued in a connection that is closed goes with it, its linger as it was ----
    {
        drivers::SessionConfig sc;
        sc.session_id = "63";
        sc.ai_name = "seat_a";
        sc.harness = drivers::Harness::Claude;
        drivers::DriverSessionManager::SeatMcpBinding bind;
        CHECK(seps->acquire(sc, /*admin=*/true, /*is_child=*/false, bind).is_ok());
        const int cfd = connect_with_the_lane_done(eng, bind.mcp_socket);
        const std::uint64_t real_limit = seps->fd_soft_limit();
        int l = -1, p = -1;
        const int held = lingering_tcp(l, p, 3);
        CHECK(write_line_fd(cfd, batch_call(85)));
        seps->set_fd_limit_for_test(1u, 1u);  // every descriptor is one kept back
        for (int i = 0; i < 8; ++i) eng.pump_seat_endpoints();
        std::string rx;
        std::vector<std::string> lines;
        read_available_lines(cfd, rx, lines);
        CHECK(lines.empty());
        CHECK(!seps->wait_for_io(5));  // nor does the loop spin on it
        seps->set_fd_limit_for_test(real_limit, SEM::kFdReserve);
        pump_until_lines(eng, cfd, rx, lines, 1);
        CHECK(lines.size() == 1u && lines[0].find("\"id\":85") != std::string::npos);
        // A client that has gone is seen even then, whether or not it left a request: its descriptor is the way out.
        const int idle = connect_unix_stream(bind.mcp_socket), asked = connect_unix_stream(bind.mcp_socket);
        for (int i = 0; i < 8 && seps->active_client_count("63", false) < 3u; ++i) eng.pump_seat_endpoints();
        CHECK(seps->active_client_count("63", false) == 3u);
        CHECK(write_line_fd(asked, batch_call(86)));
        seps->set_fd_limit_for_test(1u, 1u);
        ::close(idle);
        ::close(asked);
        for (int i = 0; i < 8; ++i) eng.pump_seat_endpoints();
        CHECK(seps->active_client_count("63", false) == 1u);
        CHECK(send_with_fd(cfd, "x", held));
        seps->release("63", false);
        CHECK(!reset_within(p, 500));
        seps->set_fd_limit_for_test(real_limit, SEM::kFdReserve);
        for (const int fd : {p, l, cfd}) ::close(fd);
    }

    // ---- (t) The last connection of a harness that runs on ends: its AI's nexus tools are gone, and the driver is told ----
    {
        drivers::SessionConfig sc;
        sc.session_id = "64";
        sc.ai_name = "seat_a";
        sc.harness = drivers::Harness::Antigravity;
        sc.account = "fixture-antigravity";
        sc.binary = "/bin/sh";
        sc.account_home = (state_dir / "harness" / "antigravity" / "seat_a").string();
        sc.project_dir = (root / "work" / "seat_a").string();
        sc.include_project_tools = true;
        CHECK(eng.drivers().create_or_update_session(sc).is_ok());
        const auto started = eng.drivers().start_driver("64");
        if (!started.is_ok()) std::fprintf(stderr, "start the silent-end fixture: %s\n", started.message().c_str());
        CHECK(started.is_ok());
        // The driver's own endpoint takes no connection by a path on Linux: one that does, for the same session.
        drivers::DriverSessionManager::SeatMcpBinding bind;
        auto by_path = sc;
        by_path.harness = drivers::Harness::Claude;
        CHECK(seps->acquire(by_path, /*admin=*/true, /*is_child=*/false, bind).is_ok());
        if (started.is_ok()) {
            const int first = connect_with_the_lane_done(eng, bind.mcp_socket), second = connect_unix_stream(bind.mcp_socket);
            for (int i = 0; i < 8 && seps->active_client_count("64", false) < 2u; ++i) eng.pump_seat_endpoints();
            CHECK(seps->active_client_count("64", false) == 2u);
            const auto down = [&] { return eng.drivers().adapter("64")->tool_link().down(); };
            ::close(first);
            for (int i = 0; i < 8; ++i) eng.pump_seat_endpoints();
            CHECK(seps->active_client_count("64", false) == 1u && !down());
            ::close(second);
            for (int i = 0; i < 8; ++i) eng.pump_seat_endpoints();
            CHECK(seps->active_client_count("64", false) == 0u && down());
        }
    }

    // ---- (e) Live Antigravity room MCP configuration uses its child endpoint ----
    [&] {
        const fs::path agy_home = state_dir / "harness" / "antigravity" / "seat_a";
        const fs::path mcp_cfg_file = agy_home / "room" / "tab-53" / ".agents" / "mcp_config.json";
        drivers::SessionConfig s_agy;
        s_agy.session_id = "53";
        s_agy.ai_name = "seat_a";
        s_agy.harness = drivers::Harness::Antigravity;
        s_agy.account = "fixture-antigravity";
        s_agy.binary = "/bin/sh";
        s_agy.account_home = agy_home.string();
        s_agy.project_dir = (root / "work" / "seat_a").string();
        s_agy.include_project_tools = true;
        const auto configured = eng.drivers().create_or_update_session(s_agy);
        if (!configured.is_ok()) std::fprintf(stderr, "configure Antigravity fixture: %s\n", configured.message().c_str());
        CHECK(configured.is_ok());
        if (!configured.is_ok()) return;
#if defined(__linux__)
        host.capture_fds = true;
#endif
        const auto started = eng.drivers().start_driver("53");
        if (!started.is_ok()) std::fprintf(stderr, "start Antigravity fixture: %s\n", started.message().c_str());
        CHECK(started.is_ok());
#if defined(__linux__)
        host.capture_fds = false;
#endif
        if (!started.is_ok()) return;
        host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":2,"result":{"sessionId":"agy-live-53"}})");
        const auto polled = eng.drivers().poll_session("53", 0, clock.now_ms());
        if (!polled.is_ok()) std::fprintf(stderr, "poll Antigravity fixture: %s\n", polled.message().c_str());
        CHECK(polled.is_ok());
        if (!polled.is_ok()) return;

        std::ifstream in(mcp_cfg_file, std::ios::binary);
        CHECK(in.is_open());
        if (!in.is_open()) return;
        std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        drivers::JsonValue doc;
        const auto parsed = drivers::parse_json(raw, doc);
        CHECK(parsed.is_ok());
        if (!parsed.is_ok()) return;
        const auto* servers = doc.get("mcpServers");
        const auto* server = servers ? servers->get("nexus_project") : nullptr;
        CHECK(server != nullptr);
        if (server == nullptr) return;
        const auto* args_field = server->get("args");
        const auto* args = args_field ? args_field->as_array() : nullptr;
        CHECK(args != nullptr);
        if (args == nullptr) return;
        std::vector<std::string> configured_args;
        for (const auto& arg : *args) {
            const auto* value = arg.as_string();
            CHECK(value != nullptr);
            if (value == nullptr) return;
            configured_args.push_back(*value);
        }
        const auto* parent_agy = eng.drivers().active_seat_mcp("53");
        const auto* child_agy = eng.drivers().active_child_seat_mcp("53");
        CHECK(parent_agy != nullptr && child_agy != nullptr);
        int sub_fd = -1;
        if (parent_agy != nullptr && child_agy != nullptr) {
            CHECK(server->get_str("command").value_or("") == child_agy->mcp_command.command);
            CHECK(configured_args == child_agy->mcp_command.args);
            CHECK(configured_args != parent_agy->mcp_command.args);
#if defined(__linux__)
            CHECK(parent_agy->mcp_socket.empty() && child_agy->mcp_socket.empty());
            CHECK(parent_agy->dial_fd.has_value() && child_agy->dial_fd.has_value());
            if (child_agy->dial_fd.has_value()) {
                const std::vector<std::string> dial_args{"dial", "--fd", std::to_string(*child_agy->dial_fd)};
                CHECK(configured_args == dial_args);
                const auto dial = std::find_if(host.inherited.begin(), host.inherited.end(),
                                               [&](const auto& fd) { return fd.first == *child_agy->dial_fd; });
                CHECK(dial != host.inherited.end());
                if (dial != host.inherited.end() && dial->second.valid()) {
                    int streams[2] = {-1, -1};
                    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, streams) == 0) {
                        CHECK(send_with_fd(dial->second.get(), "d", streams[1]));
                        sub_fd = streams[0];
                    }
                }
            }
#else
            CHECK(!child_agy->mcp_socket.empty() && child_agy->mcp_socket != parent_agy->mcp_socket);
            sub_fd = connect_unix_stream(child_agy->mcp_socket);
#endif
        }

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
            CHECK(!rep.empty() && rep.find("child subagents") == std::string::npos);  // answered as its AI is
            ::close(sub_fd);
        }
    }();

    eng.close();
    fs::remove_all(root, ec);
}

void test_live_unix_socket_roundtrip_and_eof_cancels_async_job() {
    const unsigned long pid = static_cast<unsigned long>(::getpid());
    const fs::path root = scratch_dir("nx_seat_ep_live_" + std::to_string(pid));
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
    std::atomic<bool> release_blocks{false};  // ends a blocked call as finished (not cancelled)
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
                plan.work = [&started_blocks, &release_blocks](const std::atomic<bool>& cancelled) {
                    started_blocks.fetch_add(1);
                    while (!cancelled.load() && !release_blocks.load()) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    }
                    broker::BrokerInfraResult r;
                    r.ok = !cancelled.load();
                    r.text = cancelled.load() ? "unwound" : "finished-after-eof";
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
    sc.account = "fixture";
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
    // A line that is not UTF-8 is not JSON, answered as v1 answers one, with its id; the connection stays up. So one
    // seat's broken byte never reaches another AI's answer.
    CHECK(write_line_fd(cfd, "{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"tools/call\",\"params\":{\"name\":"
                             "\"nexus_bus_status\",\"arguments\":{\"action\":\"status\",\"text\":\"half \xC3\"}}}"));
    CHECK(write_line_fd(cfd, R"({"jsonrpc":"2.0","id":5,"method":"ping"})"));
    std::string refused, pong;
    bool got_refused = false, got_pong = false;
    for (int i = 0; i < 400 && !got_pong; ++i) {
        eng.pump_seat_endpoints();
        if (!got_refused) got_refused = try_read_line_nonblocking(cfd, crx, refused);
        if (got_refused) got_pong = try_read_line_nonblocking(cfd, crx, pong);
        if (!got_pong) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(got_refused && refused.find("\"id\":4") != std::string::npos && refused.find("-32700") != std::string::npos);
    CHECK(refused.find("The request is not JSON ('utf-8' codec can't decode byte 0xc3 in position 126: invalid "
                       "continuation byte), so it was not run.") != std::string::npos);
    CHECK(got_pong && pong.find("\"id\":5") != std::string::npos);
    ::close(cfd);

    // 2. As v1 (answer_each): the end of the client's stream does not cancel a call still running. It finishes and
    //    is answered, and only then is the connection closed.
    block_forever_mode.store(true);
    CHECK(write_line_fd(
        pfd, R"({"jsonrpc":"2.0","id":99,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})"));

    for (int i = 0; i < 300 && started_blocks.load() == 0; ++i) {
        eng.pump_seat_endpoints();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(started_blocks.load() == 1);
    CHECK(eng.running_async_job_count() == 1);

    ::shutdown(pfd, SHUT_WR);  // the end of the client's stream, the call still running
    for (int i = 0; i < 60; ++i) {
        eng.pump_seat_endpoints();
        (void)eng.drain_async_completions();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(cancelled_blocks.load() == 0);
    CHECK(eng.running_async_job_count() == 1);
    CHECK(eng.seat_endpoints()->active_client_count("71", false) == 1u);

    release_blocks.store(true);
    std::string last;
    for (int i = 0; i < 400 && last.empty(); ++i) {
        eng.pump_seat_endpoints();
        (void)eng.drain_async_completions();
        eng.pump_seat_endpoints();
        if (!try_read_line_nonblocking(pfd, prx, last)) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(last.find("\"id\":99") != std::string::npos && last.find("finished-after-eof") != std::string::npos);
    CHECK(cancelled_blocks.load() == 0);
    for (int i = 0; i < 100 && eng.seat_endpoints()->active_client_count("71", false) != 0u; ++i) {
        eng.pump_seat_endpoints();
    }
    CHECK(eng.seat_endpoints()->active_client_count("71", false) == 0u);  // closed once answered
    {
        struct pollfd ended{pfd, POLLIN, 0};
        CHECK(::poll(&ended, 1, 1000) == 1);
        CHECK(at_its_end(pfd));
    }
    ::close(pfd);

    // 3. A connection the server closes for its own reason (here its endpoint released) still cancels the calls
    //    running on it.
    release_blocks.store(false);
    const int pfd2 = connect_unix_stream(parent_mcp->mcp_socket);
    CHECK(pfd2 >= 0);
    eng.pump_seat_endpoints();
    CHECK(write_line_fd(
        pfd2, R"({"jsonrpc":"2.0","id":100,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})"));
    for (int i = 0; i < 300 && started_blocks.load() < 2; ++i) {
        eng.pump_seat_endpoints();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(started_blocks.load() == 2);
    eng.seat_endpoints()->release("71", false);
    for (int i = 0; i < 300 && (cancelled_blocks.load() == 0 || !eng.async_drain_refusal().empty()); ++i) {
        eng.pump_seat_endpoints();
        (void)eng.drain_async_completions();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(cancelled_blocks.load() == 1);
    CHECK(eng.running_async_job_count() == 0);
    CHECK(eng.async_drain_refusal().empty());
    if (pfd2 >= 0) ::close(pfd2);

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
    // Nor can a socket be given a linger: whoever drops the last copy of one passed on would wait it out.
    const struct linger hour{1, 3600};
    const bool linger_blocked = ::setsockopt(-1, SOL_SOCKET, SO_LINGER, &hour, sizeof(hour)) != 0 && errno == EPERM;
    int one = 1;
    const bool others_pass =
        ::setsockopt(-1, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one)) != 0 && errno == EBADF;
    out << "LINGER_BLOCKED=" << (linger_blocked && others_pass ? 1 : 0) << "\n";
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
    // The one exception to scratch in the working directory: this test's wall grants the test program's own build
    // directory, and a wall refuses a state dir under a granted directory (it cannot be granted as an ancestor), so
    // the walled seat's state lives in the system's temporary directory, as a real server's lives outside its build.
    const fs::path root = fs::temp_directory_path() / ("nx_seat_ep_wall_" + std::to_string(pid));
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    ::chmod(root.c_str(), 0700);

    const fs::path state_dir = root / "state";
    const fs::path acct_dir = state_dir / "harness" / "claude" / "emma";  // where a walled seat's own home is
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
    other_cfg.account = "fixture";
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
    sc.account = "fixture";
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
        CHECK(res.find("LINGER_BLOCKED=1") != std::string::npos);
#elif defined(__APPLE__)
        CHECK(res.find("OTHER_SOCKET_BLOCKED=1") != std::string::npos);
#endif
        CHECK(res.find("VAULT_BLOCKED=1") != std::string::npos);
        CHECK(res.find("CONFIG_READ_OK=1") != std::string::npos);
        CHECK(res.find("MCP_ROUNDTRIP_OK=1") != std::string::npos);
    }

#if defined(__linux__)
    // The dial socket of a walled seat at the end of its stream: the endpoint stops watching it (as v1's dial.py),
    // rather than being woken by it at every poll. A descriptor dialled that is no Unix stream is closed at once,
    // whatever linger its opener left on it.
    {
        drivers::SessionConfig dc;
        dc.session_id = "73";
        dc.ai_name = "emma";
        dc.harness = drivers::Harness::Claude;
        dc.account = "fixture";
        drivers::DriverSessionManager::SeatMcpBinding dial;
        CHECK(eng.seat_endpoints()->acquire(dc, /*admin=*/false, /*is_child=*/false, dial).is_ok());
        CHECK(dial.owned_child_fd.has_value());
        if (dial.owned_child_fd.has_value()) {
            int l = -1, p = -1;
            const auto t0 = std::chrono::steady_clock::now();
            CHECK(send_with_fd(*dial.owned_child_fd, "d", lingering_tcp(l, p)));
            eng.pump_seat_endpoints();
            CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(10));
            CHECK(eng.seat_endpoints()->active_client_count("73", false) == 0u);
            CHECK(reset_within(p, 5000));
            ::close(*dial.owned_child_fd);
            for (int i = 0; i < 200; ++i) {  // the passed one is closed on the seat's lane, and then the end is read
                eng.pump_seat_endpoints();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            CHECK(eng.seat_endpoints()->passed_closing("73", false) == 0u);
            CHECK(!eng.seat_endpoints()->wait_for_io(20));
            ::close(l);
            ::close(p);
        }
        eng.seat_endpoints()->release("73", false);
    }
#endif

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
    test_per_endpoint_memory_bounds_line_limit_and_stalled_reader();
#endif
#if defined(__linux__) || defined(__APPLE__)
    test_walled_driver_end_to_end_linux_and_macos();
#endif
    return check::finish("app_engine_seat_endpoint_functional_test");
}
