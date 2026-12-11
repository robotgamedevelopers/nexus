// nexus v2 cross-OS server + client compatibility & live hot-swap E2E harness.
// Strictly isolated to /tmp scratch directories; never touches ~/.nexus or main.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <netinet/in.h>
#include <poll.h>
#include <set>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <vector>

#if defined(__APPLE__)
#include <util.h>
#else
#include <pty.h>
#endif

#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wswitch-enum"
#pragma GCC diagnostic ignored "-Wconversion"
#endif
#include "NexusTable.h"
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <arpa/inet.h>
#include <netdb.h>
#include <sys/ioctl.h>

#include "app/application/application_abi.h"
#include "app/application/handover_envelope.h"
#include "app/application/overlay_controller.h"
#include "app/runtime/abi.h"

#include "app/broker/mcp_server.h"
#include "app/bus/bus.h"
#include "app/cutover/l4_sync_transport.h"
#include "app/cutover/service_validator.h"
#include "app/drivers/sessions.h"
#include "app/runtime/loader.h"
#include "app/runtime/runtime.h"
#include "app/starlark/starlark.h"
#include "app/store/fs.h"
#include "app/store/store.h"
#include "app/sync/sync.h"
#include "app/ui_kit/ui_test_harness.h"
#include "app/wall/wall.h"
#include "app/window/window_shell.h"
#include "core/boot/boot.h"
#include "core/crypto/crypto.h"
#include "core/crypto/pq_sign.h"
#include "core/held/held.h"
#include "core/interface/interface.h"
#include "core/link/link.h"
#include "core/platform/platform.h"
#include "core/rescue/rescue.h"
#include "core/supervisor/supervisor.h"
#include "core/window/window.h"

namespace fs = std::filesystem;

#define CUTOVER_CHECK(cond)                                                                      \
    do {                                                                                         \
        if (!(cond)) {                                                                           \
            std::fprintf(stderr, "CUTOVER FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond);       \
            std::fflush(stderr);                                                                 \
            std::_Exit(1);                                                                       \
        }                                                                                        \
    } while (0)

#define CUTOVER_CHECK_MSG(cond, msg)                                                             \
    do {                                                                                         \
        if (!(cond)) {                                                                           \
            std::fprintf(stderr, "CUTOVER FAIL [%s:%d]: %s (%s)\n", __FILE__, __LINE__, #cond,   \
                         (msg).c_str());                                                         \
            std::fflush(stderr);                                                                 \
            std::_Exit(1);                                                                       \
        }                                                                                        \
    } while (0)

namespace {

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
constexpr bool kUnderSanitizer = true;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(undefined_behavior_sanitizer) || __has_feature(thread_sanitizer)
constexpr bool kUnderSanitizer = true;
#else
constexpr bool kUnderSanitizer = false;
#endif
#else
constexpr bool kUnderSanitizer = false;
#endif

#if defined(__SANITIZE_ADDRESS__)
constexpr bool kUnderAsan = true;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
constexpr bool kUnderAsan = true;
#else
constexpr bool kUnderAsan = false;
#endif
#else
constexpr bool kUnderAsan = false;
#endif

using ClockSteady = std::chrono::steady_clock;

std::int64_t steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               ClockSteady::now().time_since_epoch())
        .count();
}

double steady_ms_precise() {
    return std::chrono::duration<double, std::milli>(
               ClockSteady::now().time_since_epoch())
        .count();
}

struct ScopedTempDir {
    fs::path path;
    explicit ScopedTempDir(const std::string& prefix) {
        static std::atomic<std::uint64_t> seq{0};
        const auto pid = static_cast<unsigned long>(::getpid());
        const auto ns = static_cast<unsigned long long>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        const auto id = static_cast<unsigned long long>(seq.fetch_add(1, std::memory_order_relaxed));
        const char* env_tmp = std::getenv("TMPDIR");
        const fs::path base = (env_tmp != nullptr && env_tmp[0] == '/') ? fs::path(env_tmp) : fs::path("/tmp");
        path = base / (prefix + "-" + std::to_string(pid) + "-" + std::to_string(ns) + "-" + std::to_string(id));
        fs::create_directories(path);
        fs::permissions(path, fs::perms::owner_all, fs::perm_options::replace);
    }
    ~ScopedTempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

std::string read_whole_text(const fs::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    CUTOVER_CHECK_MSG(ifs.is_open(), p.string());
    return std::string((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
}

nexus::app::store::Bytes str_bytes(std::string_view sv) {
    return nexus::app::store::Bytes(
        reinterpret_cast<const std::uint8_t*>(sv.data()),
        reinterpret_cast<const std::uint8_t*>(sv.data()) + sv.size());
}

std::string bytes_str(nexus::app::store::ByteSpan sp) {
    return std::string(reinterpret_cast<const char*>(sp.data()), sp.size());
}

std::string sha256_hex(const void* data, std::size_t len) {
    const auto d = nexus::core::crypto::sha256(static_cast<const std::uint8_t*>(data), len);
    return nexus::core::crypto::bytes_to_hex(d.data(), d.size());
}

bool write_all_fd(int fd, const void* buf, std::size_t len) {
    const auto* p = static_cast<const char*>(buf);
    std::size_t off = 0;
    while (off < len) {
        ssize_t n = ::write(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                struct pollfd pfd{fd, POLLOUT, 0};
                (void)::poll(&pfd, 1, 50);
                continue;
            }
            return false;
        }
        off += static_cast<std::size_t>(n);
    }
    return true;
}

// ============================================================================
// Child Helper Modes (invoked by T2 PTY, T2 ACP, and T3 Walled Sandbox)
// ============================================================================

int child_pty_main() {
    if (!::isatty(STDIN_FILENO) || !::isatty(STDOUT_FILENO)) {
        std::fprintf(stderr, "child-pty: expected real POSIX tty on stdin/stdout\n");
        return 2;
    }
    const char* held_env = std::getenv(nexus::core::held::held_env_name);
    if (held_env == nullptr || held_env[0] == '\0') {
        std::fprintf(stderr, "child-pty: missing NEXUS_CORE_HELD marker\n");
        return 3;
    }
    // Put slave TTY in raw/non-echo mode so framing is exact across swaps.
    struct termios tio{};
    if (::tcgetattr(STDIN_FILENO, &tio) == 0) {
        cfmakeraw(&tio);
        (void)::tcsetattr(STDIN_FILENO, TCSANOW, &tio);
    }
    std::string line;
    char ch = 0;
    for (;;) {
        const ssize_t n = ::read(STDIN_FILENO, &ch, 1);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        if (ch == '\r') continue;
        if (ch == '\n') {
            if (line == "QUIT") return 0;
            if (line.rfind("PING ", 0) == 0) {
                const std::string reply = "PTY-SEQ-" + line.substr(5) + "\n";
                if (!write_all_fd(STDOUT_FILENO, reply.data(), reply.size())) return 4;
            }
            line.clear();
        } else {
            line.push_back(ch);
        }
    }
    return 0;
}

std::string extract_json_id(const std::string& line) {
    const auto pos = line.find("\"id\":");
    if (pos == std::string::npos) return "1";
    std::size_t i = pos + 5;
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
    std::size_t end = i;
    if (i < line.size() && line[i] == '"') {
        ++end;
        while (end < line.size() && line[end] != '"') ++end;
        if (end < line.size()) ++end;
    } else {
        while (end < line.size() && line[end] != ',' && line[end] != '}' && line[end] != ' ') ++end;
    }
    return line.substr(i, end - i);
}

int child_acp_main() {
    const char* held_env = std::getenv(nexus::core::held::held_env_name);
    if (held_env == nullptr || held_env[0] == '\0') return 3;

    std::string line;
    while (std::getline(std::cin, line)) {
        if (line.empty()) continue;
        const std::string id = extract_json_id(line);
        if (line.find("\"initialize\"") != std::string::npos) {
            const std::string resp =
                "{\"jsonrpc\":\"2.0\",\"id\":" + id +
                ",\"result\":{\"protocolVersion\":1,\"agentCapabilities\":{\"loadSession\":true}}}\n";
            if (!write_all_fd(STDOUT_FILENO, resp.data(), resp.size())) return 4;
        } else if (line.find("\"session/new\"") != std::string::npos ||
                   line.find("\"session/load\"") != std::string::npos) {
            const std::string resp =
                "{\"jsonrpc\":\"2.0\",\"id\":" + id +
                ",\"result\":{\"sessionId\":\"vendor-cutover-1\"}}\n";
            if (!write_all_fd(STDOUT_FILENO, resp.data(), resp.size())) return 4;
        } else if (line.find("\"session/prompt\"") != std::string::npos) {
            // Stream 80 chunks paced across ~240ms so live swaps A->B and B->C->B happen mid-stream!
            for (int tok = 1; tok <= 80; ++tok) {
                char buf[64];
                std::snprintf(buf, sizeof(buf), "ACP-TOK-%04d;", tok);
                const std::string note =
                    std::string("{\"jsonrpc\":\"2.0\",\"method\":\"session/update\",\"params\":{") +
                    "\"sessionId\":\"vendor-cutover-1\",\"update\":{\"sessionUpdate\":\"agent_message_chunk\"," +
                    "\"content\":{\"type\":\"text\",\"text\":\"" + buf + "\"}}}}\n";
                if (!write_all_fd(STDOUT_FILENO, note.data(), note.size())) return 4;
                std::this_thread::sleep_for(std::chrono::milliseconds(3));
            }
            const std::string done =
                "{\"jsonrpc\":\"2.0\",\"id\":" + id +
                ",\"result\":{\"stopReason\":\"end_turn\",\"usage\":{\"inputTokens\":128,\"outputTokens\":80}}}\n";
            if (!write_all_fd(STDOUT_FILENO, done.data(), done.size())) return 4;
        }
    }
    return 0;
}

int child_walled_exit(int code) {
    if constexpr (kUnderAsan) {
        // Inside Landlock+seccomp, ptrace is kernel-denied so LSan's atexit StopTheWorld check cannot run.
        // ASan memory checks and UBSan checks have already executed throughout the walled child.
        std::fflush(nullptr);
        ::_exit(code);
    }
    return code;
}

int child_walled_main(int argc, char** argv) {
    if (argc != 7) return child_walled_exit(2);
    const std::string ai_home = argv[2];
    const std::string sibling_secret = argv[3];
    const std::string outside_write = argv[4];
    const std::string ssh_key = argv[5];
    char* fd_end = nullptr;
    const long parsed_fd = std::strtol(argv[6], &fd_end, 10);
    if (argv[6][0] == '\0' || fd_end == nullptr || *fd_end != '\0' || parsed_fd < 3 || parsed_fd > 1000000L) {
        std::fprintf(stderr, "walled: invalid --dial-fd argument: %s\n", argv[6]);
        return child_walled_exit(2);
    }
    const int dial_fd = static_cast<int>(parsed_fd);

    // 1. Verify SSH agent env variables stripped.
    if (std::getenv("SSH_AUTH_SOCK") != nullptr || std::getenv("SSH_AGENT_PID") != nullptr) {
        std::fprintf(stderr, "walled: SSH_AUTH_SOCK/SSH_AGENT_PID leaked into sandbox!\n");
        return child_walled_exit(10);
    }

    // 2. Own ai_home read + write must succeed (even when invoked through symlinked cwd).
    {
        std::ifstream ifs(ai_home + "/own.txt");
        if (!ifs.is_open()) {
            std::fprintf(stderr, "walled: failed to read own.txt\n");
            return child_walled_exit(11);
        }
        std::ofstream ofs(ai_home + "/sandbox_wrote.txt");
        if (!ofs.is_open()) {
            std::fprintf(stderr, "walled: failed to write sandbox_wrote.txt\n");
            return child_walled_exit(12);
        }
        ofs << "ok\n";
    }

    // 3. Sibling AI secret (both direct and via symlink inside ai_home) must be kernel-denied!
    for (const std::string& target : {sibling_secret, ai_home + "/escape_link", ssh_key}) {
        int fd = ::open(target.c_str(), O_RDONLY);
        if (fd >= 0) {
            ::close(fd);
            std::fprintf(stderr, "walled: kernel FAILED to block read of %s\n", target.c_str());
            return child_walled_exit(13);
        }
    }

    // 4. Write outside ai_home/tmp_dir must be kernel-denied!
    {
        int fd = ::open(outside_write.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd >= 0) {
            ::close(fd);
            std::fprintf(stderr, "walled: kernel FAILED to block write of %s\n", outside_write.c_str());
            return child_walled_exit(14);
        }
    }

    // 5. Arbitrary outbound TCP socket must be kernel-denied!
    {
        int s = ::socket(AF_INET, SOCK_STREAM, 0);
        if (s >= 0) {
            struct sockaddr_in sin{};
            sin.sin_family = AF_INET;
            sin.sin_port = htons(22);
            sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            if (::connect(s, reinterpret_cast<struct sockaddr*>(&sin), sizeof(sin)) == 0) {
                ::close(s);
                std::fprintf(stderr, "walled: kernel FAILED to block TCP connect to port 22\n");
                return child_walled_exit(15);
            }
            ::close(s);
        }
    }

    // 6. Dial A7 MCP Broker over inherited `--dial-fd` using SCM_RIGHTS (local_pair + send_handle).
    nexus::core::platform::Handle dial_h(dial_fd);
    nexus::core::platform::Handle stream_client, stream_server;
    if (!nexus::core::platform::local_pair(stream_client, stream_server).ok()) {
        (void)dial_h.release();
        std::fprintf(stderr, "walled: local_pair failed inside wall\n");
        return child_walled_exit(16);
    }
    if (!nexus::core::platform::send_handle(dial_h, stream_server.get()).ok()) {
        (void)dial_h.release();
        std::fprintf(stderr, "walled: send_handle on --dial-fd failed\n");
        return child_walled_exit(17);
    }
    stream_server.reset();
    (void)dial_h.release();

    const std::string reqs =
        "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{}}\n"
        "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/call\",\"params\":{\"name\":\"nexus_version\",\"arguments\":{}}}\n"
        "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/call\",\"params\":{\"name\":\"nexus_version\",\"arguments\":{\"caller\":\"rowan\"}}}\n";
    const int stream_fd = static_cast<int>(stream_client.get());
    if (!write_all_fd(stream_fd, reqs.data(), reqs.size())) {
        std::fprintf(stderr, "walled: write to MCP stream failed\n");
        return child_walled_exit(18);
    }
    ::shutdown(stream_fd, SHUT_WR);

    std::string reply;
    char rbuf[1024];
    for (;;) {
        ssize_t n = ::read(stream_fd, rbuf, sizeof(rbuf));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        reply.append(rbuf, static_cast<std::size_t>(n));
    }
    if (reply.find("\"protocolVersion\"") == std::string::npos ||
        reply.find("nexus") == std::string::npos ||
        reply.find("SEC REFUSED") == std::string::npos) {
        std::fprintf(stderr, "walled: unexpected MCP reply: %s\n", reply.c_str());
        return child_walled_exit(19);
    }
    std::printf("WALLED_OK\n");
    return child_walled_exit(0);
}

// ============================================================================
// Service Unit Generator & Validator Test (macOS launchd + Linux systemd)
// ============================================================================

void run_service_unit_tests(const std::string& core_bin) {
    ScopedTempDir tmp("cutover-service");
    const std::string fake_home = (tmp.path / "home").string();
    fs::create_directories(fake_home + "/.nexus/core");

    const std::string plist_path = (tmp.path / "com.robotgamedevelopers.nexus-core.plist").string();
    const std::string unit_path = (tmp.path / "nexus-core.service").string();

    std::string plist_text, unit_text;
    CUTOVER_CHECK(nexus::app::cutover::generate_and_validate_service(
                      core_bin, nexus::core::boot::Service::launchd, fake_home, plist_path, plist_text)
                      .ok());
    CUTOVER_CHECK(nexus::app::cutover::generate_and_validate_service(
                      core_bin, nexus::core::boot::Service::systemd, fake_home, unit_path, unit_text)
                      .ok());

    // Negative checks: boot::service_text AND validator MUST refuse paths pointing inside cores/ or apps/!
    std::string bad_placed_core;
    CUTOVER_CHECK(!nexus::core::boot::service_text(
                       nexus::core::boot::Service::launchd,
                       fake_home + "/.nexus/core/cores/0123456789abcdef/core",
                       fake_home + "/.nexus/core",
                       bad_placed_core)
                       .ok());
    std::string mutated_plist = plist_text;
    const auto ppos = mutated_plist.find("/.nexus/core/boot");
    CUTOVER_CHECK(ppos != std::string::npos);
    mutated_plist.replace(ppos, std::strlen("/.nexus/core/boot"), "/.nexus/core/cores/0123456789abcdef/core");
    CUTOVER_CHECK(!nexus::app::cutover::validate_service_definition(
                       nexus::core::boot::Service::launchd, mutated_plist, fake_home)
                       .ok());

    std::string bad_placed_app;
    CUTOVER_CHECK(!nexus::core::boot::service_text(
                       nexus::core::boot::Service::systemd,
                       fake_home + "/.nexus/apps/fedcba9876543210/libnexus_application.so",
                       fake_home + "/.nexus/core",
                       bad_placed_app)
                       .ok());
    std::string mutated_unit = unit_text;
    const auto upos = mutated_unit.find("/.nexus/core/boot");
    CUTOVER_CHECK(upos != std::string::npos);
    mutated_unit.replace(upos, std::strlen("/.nexus/core/boot"), "/.nexus/apps/fedcba9876543210/libnexus_application.so");
    CUTOVER_CHECK(!nexus::app::cutover::validate_service_definition(
                       nexus::core::boot::Service::systemd, mutated_unit, fake_home)
                       .ok());

    // Negative checks: invalid home dirs, trailing slash normalization, NUL/control bytes, placed segments,
    // duplicate keys, and fail-closed generation on bad inputs.
    CUTOVER_CHECK(!nexus::app::cutover::validate_service_definition(
                       nexus::core::boot::Service::launchd, plist_text, "").ok());
    CUTOVER_CHECK(!nexus::app::cutover::validate_service_definition(
                       nexus::core::boot::Service::launchd, plist_text, "relative/home").ok());
    CUTOVER_CHECK(!nexus::app::cutover::validate_service_definition(
                       nexus::core::boot::Service::launchd, plist_text, "/").ok());
    CUTOVER_CHECK(nexus::app::cutover::validate_service_definition(
                      nexus::core::boot::Service::launchd, plist_text, fake_home + "///").ok());
    CUTOVER_CHECK(nexus::app::cutover::validate_service_definition(
                      nexus::core::boot::Service::systemd, unit_text, fake_home + "/").ok());

    {
        std::string nul_plist = plist_text;
        nul_plist.push_back('\0');
        CUTOVER_CHECK(!nexus::app::cutover::validate_service_definition(
                           nexus::core::boot::Service::launchd, nul_plist, fake_home).ok());
    }
    for (const char* bad_seg : {".dylib", ".so", "libnexus_application", "nexus_app_host"}) {
        std::string bad_unit = unit_text + "# " + bad_seg + "\n";
        CUTOVER_CHECK(!nexus::app::cutover::validate_service_definition(
                           nexus::core::boot::Service::systemd, bad_unit, fake_home).ok());
    }
    {
        // Launchd <key>Program</key> override injection and duplicate keys must be refused.
        std::string injected = plist_text;
        const auto pos = injected.find("<key>RunAtLoad</key>");
        CUTOVER_CHECK(pos != std::string::npos);
        injected.insert(pos, "<key>Program</key>\n\t<string>/bin/sh</string>\n\t");
        CUTOVER_CHECK(!nexus::app::cutover::validate_service_definition(
                           nexus::core::boot::Service::launchd, injected, fake_home).ok());

        std::string dup_args = plist_text;
        dup_args.insert(pos, "<key>ProgramArguments</key>\n\t<array><string>/bin/true</string></array>\n\t");
        CUTOVER_CHECK(!nexus::app::cutover::validate_service_definition(
                           nexus::core::boot::Service::launchd, dup_args, fake_home).ok());
    }
    {
        // Systemd duplicate ExecStart= or missing Restart=always must be refused.
        std::string dup_exec = unit_text + "ExecStart=/bin/true\n";
        CUTOVER_CHECK(!nexus::app::cutover::validate_service_definition(
                           nexus::core::boot::Service::systemd, dup_exec, fake_home).ok());
        std::string no_restart = unit_text;
        const auto rpos = no_restart.find("Restart=always\n");
        CUTOVER_CHECK(rpos != std::string::npos);
        no_restart.replace(rpos, std::strlen("Restart=always\n"), "Restart=no\n");
        CUTOVER_CHECK(!nexus::app::cutover::validate_service_definition(
                           nexus::core::boot::Service::systemd, no_restart, fake_home).ok());
    }
    {
        std::string unused;
        CUTOVER_CHECK(!nexus::app::cutover::generate_and_validate_service(
                           "", nexus::core::boot::Service::systemd, fake_home, unit_path, unused).ok());
        CUTOVER_CHECK(!nexus::app::cutover::generate_and_validate_service(
                           core_bin, nexus::core::boot::Service::systemd, "rel/home", unit_path, unused).ok());
        CUTOVER_CHECK(!nexus::app::cutover::generate_and_validate_service(
                           core_bin, nexus::core::boot::Service::systemd, fake_home, "", unused).ok());
    }

    std::printf("[PASS] service_units: launchd + systemd validated strictly at %s/.nexus/core/boot\n",
                fake_home.c_str());
}

void run_l4_transport_unit_tests() {
    std::vector<std::uint8_t> key(nexus::core::link::kAes256KeyBytes, 0x3Cu);
    nexus::core::link::Aes256OcbCipher c_srv, c_cli;
    CUTOVER_CHECK(nexus::core::link::Aes256OcbCipher::create(key, c_srv).ok());
    CUTOVER_CHECK(nexus::core::link::Aes256OcbCipher::create(key, c_cli).ok());

    nexus::core::link::UdpSocket u_srv, u_cli;
    CUTOVER_CHECK(u_srv.open_bound("127.0.0.1", 0).ok());
    CUTOVER_CHECK(u_cli.open_client(false).ok());

    nexus::core::link::MemoryEpochStore ep_srv, ep_cli;
    nexus::core::link::SessionOptions so, co;
    so.epochs = &ep_srv;
    so.role = nexus::core::link::Role::server;
    so.pacing_ms = 1;
    co.epochs = &ep_cli;
    co.role = nexus::core::link::Role::client;
    co.peer = {"127.0.0.1", u_srv.local_port()};
    co.pacing_ms = 1;

    nexus::core::link::Session s_srv(so, c_srv, u_srv, nexus::core::link::system_clock());
    nexus::core::link::Session s_cli(co, c_cli, u_cli, nexus::core::link::system_clock());
    nexus::app::cutover::L4ChannelTransport tp_srv(s_srv);
    nexus::app::cutover::L4ChannelTransport tp_cli(s_cli);

    // Null buffer with non-zero size must fail cleanly without UB.
    std::size_t got = 999;
    CUTOVER_CHECK(!tp_cli.send("sync.state", nullptr, 4).is_ok());
    CUTOVER_CHECK(!tp_cli.receive("sync.state", nullptr, 4, got).is_ok() && got == 0);

    // Receiving on an unopened channel returns ok with got == 0.
    char buf[64]{};
    got = 999;
    CUTOVER_CHECK(tp_srv.receive("unopened.chan", buf, sizeof(buf), got).is_ok() && got == 0);

    // ensure_channel is idempotent and empty channel name fails closed.
    nexus::core::link::ChannelId id1 = 0, id2 = 0, bad_id = 0;
    CUTOVER_CHECK(!tp_cli.ensure_channel("", bad_id).ok());
    CUTOVER_CHECK(tp_cli.ensure_channel("sync.state", id1).ok() && id1 != 0);
    CUTOVER_CHECK(tp_cli.ensure_channel("sync.state", id2).ok() && id2 == id1);

    // Bidirectional delivery across L4ChannelTransport.
    const std::string ping = "L4_PING_PAYLOAD";
    CUTOVER_CHECK(tp_cli.send("sync.state", ping.data(), ping.size()).is_ok());
    std::string received;
    const auto dl = steady_ms() + 3000;
    while (steady_ms() < dl) {
        (void)tp_cli.pump();
        (void)tp_srv.pump();
        got = 0;
        CUTOVER_CHECK(tp_srv.receive("sync.state", buf, sizeof(buf), got).is_ok());
        if (got > 0) {
            received.append(buf, got);
            if (received == ping) break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CUTOVER_CHECK(received == ping);
    std::printf("[PASS] l4_transport: null guards, idempotent channel open, and L4 UDP round-trip\n");
}

// ============================================================================
// T1: Cross-OS Wire & Endian/Alignment Parity + <100ms Starlark Live Edit
// ============================================================================

struct CanonicalWireFixtures {
    std::vector<std::uint8_t> nexus_hello_wire;
    std::vector<std::uint8_t> core_manifest_wire;
    std::vector<std::uint8_t> core_hello_frame;
    std::string combined_sha256;
};

CanonicalWireFixtures build_canonical_wire_fixtures() {
    CanonicalWireFixtures out;

    // 1. Nexus.schema (`nexuswire::Hello` with `nexuswire::BuildVersion == 0x6d87aa123df66f34ull`).
    CUTOVER_CHECK(nexuswire::BuildVersion == 0x6d87aa123df66f34ull);
    nexuswire::HelloBuilder hb;
    nexuswire::Hello* root = hb.GetRoot();
    CUTOVER_CHECK(root != nullptr);
    root->proto = 4u;
    root->min_peer = 4u;
    root->schema = nexuswire::BuildVersion;
    CUTOVER_CHECK(hb.Lock());
    const std::int64_t wire_len = nexuswire::HelloMeasure(hb);
    CUTOVER_CHECK(wire_len > 0);
    out.nexus_hello_wire.resize(static_cast<std::size_t>(wire_len));
    CUTOVER_CHECK(nexuswire::HelloSave(hb, out.nexus_hello_wire.data(), wire_len) == wire_len);

    // Verify local decode round-trip & endianness/alignment on this CPU architecture.
    std::int64_t attr_bytes = 0;
    const std::int64_t reg_bytes = nexuswire::HelloLoadMeasure(
        out.nexus_hello_wire.data(), wire_len, &attr_bytes);
    CUTOVER_CHECK(reg_bytes > 0);
    alignas(nexuswire::kTableAlign) std::vector<std::uint8_t> reg(static_cast<std::size_t>(reg_bytes), 0);
    nexuswire::TableReport rep{};
    const nexuswire::Hello* decoded = nexuswire::HelloLoad(
        reg.data(), reg_bytes, out.nexus_hello_wire.data(), wire_len, &rep);
    CUTOVER_CHECK(decoded != nullptr && !rep.damaged && !rep.refused);
    CUTOVER_CHECK(decoded->proto == 4u && decoded->min_peer == 4u &&
                  decoded->schema == nexuswire::BuildVersion);

    // 2. Core.schema (`nexus::core::interface::Manifest` & `Hello` with `schema_build()`).
    nexus::core::interface::Manifest mf;
    mf.major = nexus::core::interface::kInterfaceMajor;
    mf.min_minor = 0;
    mf.minor = nexus::core::interface::kInterfaceMinor;
    mf.schema_build = nexus::core::interface::schema_build();
    mf.min_readable_state_epoch = 1;
    mf.current_state_epoch = 2;
    CUTOVER_CHECK(nexus::core::interface::encode_manifest(mf, out.core_manifest_wire).ok());

    nexus::core::interface::Message msg;
    msg.kind = nexus::core::interface::MessageKind::hello;
    msg.hello.side = nexus::core::interface::Side::window;
    msg.hello.major = mf.major;
    msg.hello.min_minor = mf.min_minor;
    msg.hello.minor = mf.minor;
    msg.hello.schema_build = mf.schema_build;
    msg.hello.min_readable_state_epoch = 1;
    msg.hello.current_state_epoch = 2;
    CUTOVER_CHECK(nexus::core::interface::encode_message(
                      msg, nexus::core::interface::kMaxFrameBytes, out.core_hello_frame)
                      .ok());

    std::vector<std::uint8_t> concat;
    concat.insert(concat.end(), out.nexus_hello_wire.begin(), out.nexus_hello_wire.end());
    concat.insert(concat.end(), out.core_manifest_wire.begin(), out.core_manifest_wire.end());
    concat.insert(concat.end(), out.core_hello_frame.begin(), out.core_hello_frame.end());
    out.combined_sha256 = sha256_hex(concat.data(), concat.size());
    return out;
}

std::vector<std::uint8_t> make_deterministic_png_blob() {
    // 96 KiB deterministic PNG-header + pixel payload (> 3x 32 KiB kDefaultChunkBytes and > 85 UDP fragments).
    std::vector<std::uint8_t> png(96 * 1024);
    const std::uint8_t hdr[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    std::memcpy(png.data(), hdr, 8);
    std::uint64_t x = 0x9e3779b97f4a7c15ull;
    for (std::size_t i = 8; i < png.size(); ++i) {
        x ^= x >> 12;
        x ^= x << 25;
        x ^= x >> 27;
        png[i] = static_cast<std::uint8_t>((x * 0x2545F4914F6CDD1Dull) >> 56);
    }
    return png;
}

class T1ServerEngine {
public:
    explicit T1ServerEngine(const fs::path& server_dir, nexus::app::cutover::L4ChannelTransport& transport)
        : transport_(transport),
          fs_(nexus::app::store::make_os_fs()),
          starlark_(cap_host_),
          theme_host_(theme_cap_host_) {
        fs::create_directories(server_dir);
        nexus::app::store::OpenOptions sopts;
        sopts.create_if_missing = true;
        CUTOVER_CHECK(nexus::app::store::Store::open(*fs_, (server_dir / "store").string(), sopts, store_).is_ok());

        // Load S1 prelude + S2 live policy module + game/views/theme.star for ui-layer.json validation.
        const fs::path repo(NEXUS_CUTOVER_REPO_ROOT);
        prelude_ = load_star_dir(repo / "game" / "prelude");
        std::vector<nexus::starlark::ModuleSource> policy_mods = prelude_;
        policy_mods.push_back({"live_policy.star",
                               "def policy_banner():\n"
                               "    return \"allow:ssh=v1\"\n"});
        CUTOVER_CHECK(starlark_.load_modules(policy_mods).ok);

        std::vector<nexus::starlark::ModuleSource> theme_mods;
        theme_mods.push_back({"theme.star", read_whole_text(repo / "game" / "views" / "theme.star")});
        CUTOVER_CHECK(theme_host_.load_modules(theme_mods).ok);

        // Seed initial A2 Store records + 96 KiB PNG blob in A10 ServerSync.
        CUTOVER_CHECK(store_->transact([&](nexus::app::store::Transaction& tx) {
            auto s1 = tx.put("meta", "nexus_schema_build",
                             str_bytes(std::to_string(nexuswire::BuildVersion)));
            if (!s1.is_ok()) return s1;
            auto s2 = tx.put("policy", "banner", str_bytes("allow:ssh=v1"));
            if (!s2.is_ok()) return s2;
            return tx.put("ui_layer", "client", str_bytes("{}"));
        }).is_ok());

        sync_ = std::make_unique<nexus::app::sync::ServerSync>(*store_, transport_);
        const auto png = make_deterministic_png_blob();
        CUTOVER_CHECK(sync_->put_blob("img-cutover-01", png).is_ok());

        sync_->set_command_handler([this](const nexus::app::sync::SyncCommand& cmd,
                                          nexus::app::store::Transaction& tx,
                                          nexus::app::sync::CommandResult& res) {
            return handle_command(cmd, tx, res);
        });
        CUTOVER_CHECK(sync_->start().is_ok());
    }

    void tick() {
        (void)transport_.pump();
        (void)sync_->tick();

        // Echo canonical wire fixture digest once client sends its wire packet on "schema.wire".
        if (!wire_verified_) {
            std::uint8_t buf[4096];
            std::size_t got = 0;
            if (transport_.receive("schema.wire", buf, sizeof(buf), got).is_ok() && got > 0) {
                rx_wire_.insert(rx_wire_.end(), buf, buf + got);
                const auto local = build_canonical_wire_fixtures();
                const std::size_t want = local.nexus_hello_wire.size() +
                                         local.core_manifest_wire.size() +
                                         local.core_hello_frame.size();
                if (rx_wire_.size() >= want) {
                    const std::string peer_sha = sha256_hex(rx_wire_.data(), want);
                    CUTOVER_CHECK_MSG(peer_sha == local.combined_sha256,
                                      "wire mismatch peer=" + peer_sha + " local=" + local.combined_sha256);
                    const std::string ack = "WIRE_PARITY_OK:" + local.combined_sha256;
                    CUTOVER_CHECK(transport_.send("schema.wire", ack.data(), ack.size()).is_ok());
                    wire_verified_ = true;
                }
            }
        }
    }

    bool done() const { return client_finished_; }

private:
    static std::vector<nexus::starlark::ModuleSource> load_star_dir(const fs::path& dir) {
        std::vector<fs::path> paths;
        for (const auto& e : fs::directory_iterator(dir)) {
            if (e.is_regular_file() && e.path().extension() == ".star") paths.push_back(e.path());
        }
        std::sort(paths.begin(), paths.end());
        std::vector<nexus::starlark::ModuleSource> mods;
        for (const auto& p : paths) {
            mods.push_back({p.filename().string(), read_whole_text(p)});
        }
        return mods;
    }

    nexus::app::store::Status handle_command(const nexus::app::sync::SyncCommand& cmd,
                                             nexus::app::store::Transaction& tx,
                                             nexus::app::sync::CommandResult& res) {
        res.cmd_seq = cmd.cmd_seq;
        const std::string body = bytes_str(cmd.payload);

        if (cmd.name == "ui_layer.set") {
            // Validate through real game/views/theme.star apply_layer_op (checking locked AGENTS.md keys!).
            // Payload format: "<key>=<json_value>"
            const auto eq = body.find('=');
            if (eq == std::string::npos) {
                res.accepted = false;
                res.code = 400;
                res.payload = str_bytes("bad ui_layer.set payload");
                return nexus::app::store::Status::ok();
            }
            const std::string key = body.substr(0, eq);
            const std::string val_json = body.substr(eq + 1);
            const std::string args = "[{}, [], \"set\", \"" + key + "\", " + val_json + ", \"person\", \"live\", 100]";
            const auto call = theme_host_.call("theme.star", "apply_layer_op", args);
            if (!call.ok || call.result_json.find("\"ok\":true") == std::string::npos) {
                res.accepted = false;
                res.code = 403;
                res.payload = str_bytes(call.ok ? call.result_json : call.error);
                return nexus::app::store::Status::ok();
            }
            const std::string layer_doc = "{\"" + key + "\":" + val_json + "}";
            auto pst = tx.put("ui_layer", "client", str_bytes(layer_doc));
            if (!pst.is_ok()) return pst;
            res.accepted = true;
            res.payload = str_bytes(layer_doc);
            return nexus::app::store::Status::ok();
        }

        if (cmd.name == "policy.reload") {
            std::vector<nexus::starlark::ModuleSource> mods = prelude_;
            mods.push_back({"live_policy.star", body});
            const auto rl = starlark_.load_modules(mods);
            if (!rl.ok) {
                // Invalid Starlark must keep last_good intact!
                res.accepted = false;
                res.code = 422;
                res.payload = str_bytes(rl.error);
                return nexus::app::store::Status::ok();
            }
            const auto ev = starlark_.call("live_policy.star", "policy_banner", "[]");
            CUTOVER_CHECK(ev.ok);
            auto pst = tx.put("policy", "banner", str_bytes(ev.result_json));
            if (!pst.is_ok()) return pst;
            res.accepted = true;
            res.payload = str_bytes(ev.result_json);
            return nexus::app::store::Status::ok();
        }

        if (cmd.name == "cutover.t1_done") {
            client_finished_ = true;
            res.accepted = true;
            res.payload = str_bytes("ack");
            return nexus::app::store::Status::ok();
        }

        res.accepted = false;
        res.code = 404;
        return nexus::app::store::Status::ok();
    }

    nexus::app::cutover::L4ChannelTransport& transport_;
    std::unique_ptr<nexus::app::store::Fs> fs_;
    std::unique_ptr<nexus::app::store::Store> store_;
    std::vector<nexus::starlark::ModuleSource> prelude_;
    nexus::starlark::CapabilityHost cap_host_;
    nexus::starlark::StarlarkHost starlark_;
    nexus::starlark::CapabilityHost theme_cap_host_;
    nexus::starlark::StarlarkHost theme_host_;
    std::unique_ptr<nexus::app::sync::ServerSync> sync_;
    std::vector<std::uint8_t> rx_wire_;
    bool wire_verified_ = false;
    bool client_finished_ = false;
};

struct T1Receipt {
    std::string wire_sha256;
    std::string blob_sha256;
    double starlark_rtt_ms = 0.0;
};

T1Receipt run_t1_client_against_transport(
    const fs::path& client_dir,
    nexus::app::cutover::L4ChannelTransport& transport,
    const std::function<void()>& pump_peer) {
    T1Receipt receipt;

    // 1. Exchange canonical Nexus.schema + Core.schema wire bytes over L4 UDP SSP channel "schema.wire".
    const auto fixtures = build_canonical_wire_fixtures();
    std::vector<std::uint8_t> wire_packet;
    wire_packet.insert(wire_packet.end(), fixtures.nexus_hello_wire.begin(), fixtures.nexus_hello_wire.end());
    wire_packet.insert(wire_packet.end(), fixtures.core_manifest_wire.begin(), fixtures.core_manifest_wire.end());
    wire_packet.insert(wire_packet.end(), fixtures.core_hello_frame.begin(), fixtures.core_hello_frame.end());
    CUTOVER_CHECK(transport.send("schema.wire", wire_packet.data(), wire_packet.size()).is_ok());

    std::string wire_ack;
    const auto deadline_wire = steady_ms() + 5000;
    while (steady_ms() < deadline_wire) {
        pump_peer();
        (void)transport.pump();
        char buf[256];
        std::size_t got = 0;
        if (transport.receive("schema.wire", buf, sizeof(buf), got).is_ok() && got > 0) {
            wire_ack.append(buf, got);
            if (wire_ack.find("WIRE_PARITY_OK:" + fixtures.combined_sha256) != std::string::npos) break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CUTOVER_CHECK_MSG(wire_ack == "WIRE_PARITY_OK:" + fixtures.combined_sha256, wire_ack);
    receipt.wire_sha256 = fixtures.combined_sha256;

    // 2. Start A10 WindowSync over L4 UDP SSP and wait for initial A2 Store snapshot.
    nexus::app::sync::WindowOptions wopts;
    wopts.client_id = "macos-arm64-client";
    nexus::app::sync::WindowSync win(transport, wopts);
    CUTOVER_CHECK(win.send_hello().is_ok());

    const auto wait_until = [&](const std::function<bool()>& pred, std::int64_t timeout_ms, const char* label) {
        const auto dl = steady_ms() + timeout_ms;
        while (steady_ms() < dl) {
            pump_peer();
            (void)transport.pump();
            CUTOVER_CHECK(win.tick().is_ok());
            if (pred()) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CUTOVER_CHECK_MSG(false, std::string("timeout waiting for ") + label);
    };

    wait_until([&]() { return win.ready(); }, 5000, "WindowSync initial snapshot");
    const auto schema_rec = win.get("meta", "nexus_schema_build");
    CUTOVER_CHECK(schema_rec.has_value());
    CUTOVER_CHECK(bytes_str(schema_rec->value) == std::to_string(nexuswire::BuildVersion));

    // 3. Request 96 KiB PNG image over `sync.blob` and verify exact byte-for-byte transfer + A11 WindowShell sync.
    const auto expected_png = make_deterministic_png_blob();
    CUTOVER_CHECK(win.request_blob("img-cutover-01").is_ok());
    wait_until([&]() { return win.get_blob("img-cutover-01").has_value(); }, 8000, "sync.blob 96KiB image");
    const auto got_png = win.get_blob("img-cutover-01");
    CUTOVER_CHECK(got_png.has_value() && *got_png == expected_png);
    receipt.blob_sha256 = sha256_hex(got_png->data(), got_png->size());

    nexus::app::window::WindowShell shell;
    nexus::app::window::AnimationPolicy anim{};
    shell.sync_from_engine(win, nexus::app::sync::LinkPhase::Connected, 0, 1.0 / 60.0, anim);

    // 4. Mount Starlark UI panel in UiTestHarness, set unsaved draft, perform `ui-layer.json` live edit
    //    (verifying locked AGENTS.md key refusal + valid accent update), and verify draft persistence!
    const fs::path repo(NEXUS_CUTOVER_REPO_ROOT);
    nexus::ui_kit::UiTestHarness ui((repo / "game" / "prelude").string());
    const std::string panel_src =
        "load(\"ui.star\", \"ui\")\n"
        "def render(ctx):\n"
        "    acc = ctx.get(\"accent\", \"default\")\n"
        "    return ui.surface(\n"
        "        id=\"cutover.t1\",\n"
        "        title=\"T1\",\n"
        "        root=ui.column([\n"
        "            ui.text(acc, label=acc, key=\"accent.lbl\"),\n"
        "            ui.text_input(placeholder=\"Message Emma...\", key=\"composer.input\"),\n"
        "        ], key=\"root\"),\n"
        "    )\n";
    std::string ui_err;
    CUTOVER_CHECK_MSG(ui.reload_modules({{"cutover_view.star", panel_src}}, "{\"accent\":\"default\"}", &ui_err), ui_err);
    CUTOVER_CHECK(ui.mount_panel("main", "cutover_view.star", "render", "{\"accent\":\"default\"}"));
    ui.set_input("main", "composer.input", "draft across live ui-layer edit", 31, 0, 5);

    // Also verify A11 WindowHandoverState draft round-trip.
    nexus::app::window::WindowHandoverState wh_in{};
    wh_in.active_tab_id = 1;
    nexus::app::window::DraftState ds{};
    ds.text = "draft across live ui-layer edit";
    ds.caret = 31;
    wh_in.session_drafts[1] = ds;
    const auto wh_bytes = nexus::app::window::encode_window_handover(wh_in);
    nexus::app::window::WindowHandoverState wh_out{};
    CUTOVER_CHECK(nexus::app::window::decode_window_handover(wh_bytes, wh_out).is_ok());
    CUTOVER_CHECK(wh_out.session_drafts[1].text == "draft across live ui-layer edit");

    // Attempt locked AGENTS.md key edit -> server refuses, ui_layer stays "{}"
    const std::string bad_ui_cmd = "security.AGENTS_md=false";
    CUTOVER_CHECK(win.send_command("ui_layer.set", str_bytes(bad_ui_cmd)).is_ok());

    // Valid ui-layer.json edit -> server validates via theme.star, commits to A2 Store, replicates to WindowSync!
    const std::string good_ui_cmd = "ui_palette.accent=\"#38bdf8\"";
    CUTOVER_CHECK(win.send_command("ui_layer.set", str_bytes(good_ui_cmd)).is_ok());
    wait_until([&]() {
        const auto r = win.get("ui_layer", "client");
        return r.has_value() && bytes_str(r->value).find("#38bdf8") != std::string::npos;
    }, 5000, "ui-layer.json live sync");

    // Persist isolated <client_dir>/.nexus/client/ui-layer.json and live-evaluate panel; draft MUST survive!
    fs::create_directories(client_dir / ".nexus" / "client");
    const auto ui_rec = win.get("ui_layer", "client");
    CUTOVER_CHECK(ui_rec.has_value());
    CUTOVER_CHECK(nexus::core::platform::durable_replace(
                      (client_dir / ".nexus" / "client" / "ui-layer.json").string(),
                      ui_rec->value.data(), ui_rec->value.size())
                      .ok());
    CUTOVER_CHECK(ui.evaluate_panel("main", "{\"accent\":\"#38bdf8\"}"));
    const auto* input_node = ui.find_by_key("main", "composer.input");
    CUTOVER_CHECK(input_node != nullptr);
    CUTOVER_CHECK(input_node->value == "draft across live ui-layer edit" && input_node->caret_pos == 31u);
    const auto* lbl_node = ui.find_by_key("main", "accent.lbl");
    CUTOVER_CHECK(lbl_node != nullptr && lbl_node->label == "#38bdf8");

    // 5. < 100 ms Live Starlark Policy Edit Round-Trip:
    //    First verify broken Starlark edit is rejected while keeping last_good ("allow:ssh=v1").
    CUTOVER_CHECK(win.send_command("policy.reload", str_bytes("def policy_banner(\n  broken syntax")).is_ok());

    //    Now time a valid live Starlark S2 policy edit round-trip end-to-end over UDP SSP!
    const double t0 = steady_ms_precise();
    const std::string next_policy =
        "def policy_banner():\n"
        "    return \"allow:ssh=v2-cutover-live\"\n";
    CUTOVER_CHECK(win.send_command("policy.reload", str_bytes(next_policy)).is_ok());
    while (steady_ms_precise() - t0 < 2000.0) {
        pump_peer();
        (void)transport.pump();
        CUTOVER_CHECK(win.tick().is_ok());
        const auto pol = win.get("policy", "banner");
        if (pol.has_value() && bytes_str(pol->value).find("allow:ssh=v2-cutover-live") != std::string::npos) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(250));
    }
    const double t1 = steady_ms_precise();
    const auto pol_final = win.get("policy", "banner");
    CUTOVER_CHECK(pol_final.has_value() &&
                  bytes_str(pol_final->value).find("allow:ssh=v2-cutover-live") != std::string::npos);
    receipt.starlark_rtt_ms = t1 - t0;
    constexpr double kMaxStarlarkRttMs = kUnderSanitizer ? 250.0 : 100.0;
    CUTOVER_CHECK_MSG(receipt.starlark_rtt_ms < kMaxStarlarkRttMs,
                      "Starlark live edit RTT exceeded limit: " + std::to_string(receipt.starlark_rtt_ms));

    CUTOVER_CHECK(win.send_command("cutover.t1_done", str_bytes("1")).is_ok());
    for (int i = 0; i < 10; ++i) {
        pump_peer();
        (void)transport.pump();
        (void)win.tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return receipt;
}

void run_t1_loopback() {
    ScopedTempDir tmp("cutover-t1");
    std::vector<std::uint8_t> key(nexus::core::link::kAes256KeyBytes);
    for (std::size_t i = 0; i < key.size(); ++i) key[i] = static_cast<std::uint8_t>(0xA5u ^ (i * 7u));

    nexus::core::link::Aes256OcbCipher srv_cipher, cli_cipher;
    CUTOVER_CHECK(nexus::core::link::Aes256OcbCipher::create(key, srv_cipher).ok());
    CUTOVER_CHECK(nexus::core::link::Aes256OcbCipher::create(key, cli_cipher).ok());

    nexus::core::link::UdpSocket srv_udp, cli_udp;
    CUTOVER_CHECK(srv_udp.open_bound("127.0.0.1", 0).ok());
    CUTOVER_CHECK(cli_udp.open_client(false).ok());

    const std::string connect_line = nexus::core::link::format_connect_line(srv_udp.local_port(), key);
    nexus::core::link::ConnectInfo parsed{};
    CUTOVER_CHECK(nexus::core::link::parse_connect(connect_line, parsed).ok());
    CUTOVER_CHECK(parsed.port == srv_udp.local_port() && parsed.key == key);

    nexus::core::link::SessionOptions sopts;
    nexus::core::link::MemoryEpochStore sopts_epochs;
    sopts.epochs = &sopts_epochs;
    sopts.role = nexus::core::link::Role::server;
    sopts.pacing_ms = 1;
    nexus::core::link::SessionOptions copts;
    nexus::core::link::MemoryEpochStore copts_epochs;
    copts.epochs = &copts_epochs;
    copts.role = nexus::core::link::Role::client;
    copts.peer = {"127.0.0.1", parsed.port};
    copts.pacing_ms = 1;

    nexus::core::link::Session srv_sess(sopts, srv_cipher, srv_udp, nexus::core::link::system_clock());
    nexus::core::link::Session cli_sess(copts, cli_cipher, cli_udp, nexus::core::link::system_clock());

    nexus::app::cutover::L4ChannelTransport srv_tp(srv_sess);
    nexus::app::cutover::L4ChannelTransport cli_tp(cli_sess);

    T1ServerEngine server(tmp.path / "server", srv_tp);
    const T1Receipt r = run_t1_client_against_transport(
        tmp.path / "client", cli_tp, [&]() { server.tick(); });

    std::printf("[PASS] T1 wire_sha256=%s blob_sha256=%s starlark_live_rtt=%.2fms (<100ms)\n",
                r.wire_sha256.c_str(), r.blob_sha256.c_str(), r.starlark_rtt_ms);
}

// ============================================================================
// Shared Subprocess Helpers & Live IOSurface/shm Supervisor Cutover Helpers
// ============================================================================

struct CmdOutcome {
    nexus::core::platform::ExitStatus status{};
    std::string out;
    std::string err;
};

CmdOutcome run_cli_capture(
    const std::vector<std::string>& argv,
    const std::vector<std::string>& env,
    const std::string& cwd = {}) {
    nexus::core::platform::Handle op, oc, ep, ec;
    CUTOVER_CHECK(nexus::core::platform::local_pair(op, oc).ok());
    CUTOVER_CHECK(nexus::core::platform::local_pair(ep, ec).ok());
    nexus::core::platform::SpawnOptions sp{};
    sp.argv = argv;
    sp.directory = cwd;
    sp.inherit_environment = false;
    sp.environment = env;
    sp.handles = {{1, oc.get()}, {2, ec.get()}};
    nexus::core::platform::Process proc;
    CUTOVER_CHECK(nexus::core::platform::Process::spawn(sp, proc).ok());
    oc.reset();
    ec.reset();

    auto drain_fd = [](nexus::core::platform::Handle& h, std::string& dst, bool& timed_out) {
        char buf[4096];
        const auto dl = steady_ms() + 60000;
        for (;;) {
            const auto rem = dl - steady_ms();
            if (rem <= 0) {
                timed_out = true;
                break;
            }
            const int slice_ms = static_cast<int>(std::min<std::int64_t>(rem, 1000));
            std::size_t got = 0;
            auto rs = nexus::core::platform::read_some_timeout(h, buf, sizeof(buf), slice_ms, got);
            if (rs.code == nexus::core::platform::Code::busy) {
                continue;
            }
            if (!rs.ok() || got == 0) break;
            dst.append(buf, got);
        }
    };
    CmdOutcome res{};
    bool out_timeout = false;
    bool err_timeout = false;
    std::thread t_out([&]() { drain_fd(op, res.out, out_timeout); });
    std::thread t_err([&]() { drain_fd(ep, res.err, err_timeout); });
    CUTOVER_CHECK(proc.wait(res.status).ok());
    t_out.join();
    t_err.join();
    CUTOVER_CHECK_MSG(!out_timeout && !err_timeout, std::string("run_cli_capture timed out draining child pipes"));
    return res;
}

std::vector<std::string> clean_isolated_env(const std::string& home_dir, const std::string& core_home) {
    std::vector<std::string> env = {
        "HOME=" + home_dir,
        "NEXUS_CORE_HOME=" + core_home,
        "NEXUS_APPLICATION_REPO_ROOT=" NEXUS_CUTOVER_REPO_ROOT,
        "PATH=/usr/bin:/bin:/usr/sbin:/sbin",
    };
    if (const char* td = std::getenv("TMPDIR"); td && *td) {
        env.push_back(std::string("TMPDIR=") + td);
    }
    return env;
}

std::string trim_ascii(const std::string& s) {
    std::size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\n' || s[a] == '\r' || s[a] == '\t')) ++a;
    std::size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\n' || s[b - 1] == '\r' || s[b - 1] == '\t')) --b;
    return s.substr(a, b - a);
}

bool wait_for_cond(int timeout_ms, const std::function<bool()>& pred) {
    const auto dl = ClockSteady::now() + std::chrono::milliseconds(timeout_ms);
    while (ClockSteady::now() < dl) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return pred();
}

// The launcher's kill takes its own group only: the core it started leads a group of its own, and lives on until it
// sees its lifeline close. Waits for it to let go of the root (its supervisor.lock) before the record is read.
bool wait_core_gone(const std::string& core_home) {
    return wait_for_cond(10000, [&]() {
        nexus::core::platform::Lock probe;
        return nexus::core::platform::Lock::try_acquire(core_home + "/supervisor.lock", probe).ok();
    });
}

int app_child_main(int argc, char** argv) {
    if (argc < 4) return 2;
    const std::string dso_path = argv[2];
    const std::string role = argv[3];
    bool expect_ho = false;
    for (int i = 4; i < argc; ++i) {
        if (std::strcmp(argv[i], "--expect-handover") == 0) expect_ho = true;
    }

    nexus::core::platform::DynamicLibrary lib;
    if (!nexus::core::platform::DynamicLibrary::open(dso_path, lib).ok()) return 11;
    void* sym = nullptr;
    const char* fn_name = (role == "server") ? "nexus_app_run_server" : "nexus_app_run_window";
    if (!lib.symbol(fn_name, sym).ok()) return 12;

    NexusAppRunOptions opts{};
    opts.struct_size = static_cast<std::uint32_t>(sizeof(opts));
    opts.abi_version = NEXUS_APP_ABI_VERSION;
    opts.connection_handle = static_cast<nexus::core::platform::native_handle>(
        nexus::core::platform::standard_handle(0));
    if (expect_ho) opts.flags |= NEXUS_APP_FLAG_EXPECT_HANDOVER;

    NexusAppRunFn run_fn = nullptr;
    std::memcpy(&run_fn, &sym, sizeof(run_fn));
    return run_fn(&opts);
}

// ============================================================================
// T2 & Packaging Swap AppPeer / HeldHost Harness
// ============================================================================

class CutoverHeldHost final : public nexus::core::supervisor::HeldHost {
public:
    explicit CutoverHeldHost(nexus::core::held::Manager& mgr) : mgr_(mgr) {}

    std::vector<std::string> list_held() const override {
        std::vector<std::string> out;
        for (const auto& info : mgr_.list()) {
            out.push_back(std::to_string(info.record.id) + ":" + info.record.kind);
        }
        return out;
    }

    nexus::core::platform::Status lend_to(nexus::core::supervisor::PairId pid) override {
        active_.insert(pid);
        if (mgr_.app_connected()) {
            auto ds = mgr_.disconnect_app();
            if (!ds.ok()) return ds;
        }
        nexus::core::held::Epoch ep = 0;
        return mgr_.begin_app(ep);
    }

    nexus::core::platform::Status activate(nexus::core::supervisor::PairId pid) override {
        active_.insert(pid);
        if (mgr_.app_connected()) return {};
        nexus::core::held::Epoch ep = 0;
        return mgr_.begin_app(ep);
    }

    void revoke(nexus::core::supervisor::PairId pid) override {
        active_.erase(pid);
        if (mgr_.app_connected()) (void)mgr_.disconnect_app();
        if (!active_.empty()) {
            nexus::core::held::Epoch ep = 0;
            (void)mgr_.begin_app(ep);
        }
    }

private:
    nexus::core::held::Manager& mgr_;
    std::set<nexus::core::supervisor::PairId> active_;
};

class CutoverBridgeAppPeer final : public nexus::core::supervisor::AppPeer {
public:
    CutoverBridgeAppPeer(
        std::string self_exe,
        std::string root,
        nexus::core::window::Presenter& presenter)
        : self_exe_(std::move(self_exe)),
          root_(std::move(root)),
          presenter_(presenter) {}

    ~CutoverBridgeAppPeer() override {
        for (auto& kv : live_) stop_children(kv.second);
    }

    void map_build_dso(const std::string& build_id, const std::string& dso_path) {
        dso_by_build_[build_id] = dso_path;
    }

    nexus::core::platform::Status start_pair(
        nexus::core::supervisor::PairId pair,
        const std::string& build_id,
        const std::string& app_dir,
        const std::vector<std::uint8_t>& handover) override {
        std::string dso = app_dir + "/" + nexus::core::supervisor::application_library_name();
        if (auto it = dso_by_build_.find(build_id); it != dso_by_build_.end()) {
            dso = it->second;
        } else if (!fs::exists(dso)) {
            dso = NEXUS_CUTOVER_APP_A_DSO;
        }
        if (!fs::exists(dso)) {
            return {nexus::core::platform::Code::not_found, 0, "cutover peer: missing app DSO " + dso};
        }

        LivePair lp;
        lp.build_id = build_id;
        lp.dso_path = dso;

        for (int r = 0; r < 2; ++r) {
            nexus::core::platform::Handle child_conn;
            if (auto s = nexus::core::platform::local_pair(lp.conn[r], child_conn); !s.ok()) {
                stop_children(lp);
                return s;
            }
            nexus::core::platform::SpawnOptions sp{};
            sp.argv = {self_exe_, "--app-child", dso, (r == 0 ? "server" : "window")};
            if (!handover.empty()) sp.argv.push_back("--expect-handover");
            sp.inherit_environment = true;
            sp.handles = {{0, child_conn.get()}};
            if (auto err_h = nexus::core::platform::standard_handle(2);
                err_h != nexus::core::platform::invalid_handle) {
                sp.handles.push_back({2, err_h});
            }
            if (auto s = nexus::core::platform::Process::spawn(sp, lp.proc[r]); !s.ok()) {
                stop_children(lp);
                return s;
            }
            child_conn.reset();

            lp.sess[r] = std::make_unique<nexus::core::interface::Session>(
                nexus::core::interface::Role::core);
            nexus::core::interface::Hello accepted{};
            if (auto hs = lp.sess[r]->accept_hello(lp.conn[r], accepted); !hs.ok()) {
                stop_children(lp);
                auto ev = mk_ev(pair, r == 0 ? nexus::core::supervisor::AppRole::server
                                            : nexus::core::supervisor::AppRole::window,
                                nexus::core::supervisor::AppEvent::Kind::exited, 0, 0, hs.what);
                ev.exit_status = {false, 13};
                events_.push_back(std::move(ev));
                return {};
            }
            if (!handover.empty()) {
                nexus::core::interface::Message hm{};
                hm.kind = nexus::core::interface::MessageKind::handover;
                hm.handover = {r == 0 ? nexus::core::interface::Side::server
                                      : nexus::core::interface::Side::window,
                               1u, handover};
                (void)lp.sess[r]->send(lp.conn[r], hm);
            }
        }
        live_[pair] = std::move(lp);
        for (auto role : {nexus::core::supervisor::AppRole::server, nexus::core::supervisor::AppRole::window}) {
            events_.push_back(mk_ev(pair, role, nexus::core::supervisor::AppEvent::Kind::hello));
        }
        events_.push_back(mk_ev(
            pair,
            nexus::core::supervisor::AppRole::server,
            nexus::core::supervisor::AppEvent::Kind::self_check_passed));
        return {};
    }

    nexus::core::platform::Status stop_pair(nexus::core::supervisor::PairId pair) override {
        if (auto it = live_.find(pair); it != live_.end()) {
            stop_children(it->second);
            live_.erase(it);
        }
        return {};
    }

    nexus::core::platform::Status request_handover(
        nexus::core::supervisor::PairId pair,
        std::vector<std::uint8_t>& out) override {
        out.clear();
        auto it = live_.find(pair);
        if (it == live_.end() || !it->second.sess[1]) return {};
        nexus::core::interface::Message msg{};
        msg.kind = nexus::core::interface::MessageKind::channel;
        msg.channel = {nexus::core::interface::ChannelOp::data, 77u, "nexus.runtime.snapshot", {}, {}};
        (void)it->second.sess[1]->send(it->second.conn[1], msg);

        const auto dl = ClockSteady::now() + std::chrono::milliseconds(1500);
        while (ClockSteady::now() < dl && it->second.handover.empty()) {
            pump_one(pair, it->second);
            if (!it->second.handover.empty()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        out = std::move(it->second.handover);
        it->second.handover.clear();
        return {};
    }

    void send_frame_tick(nexus::core::supervisor::PairId pair, std::uint64_t frame_seq) override {
        auto it = live_.find(pair);
        if (it == live_.end() || !it->second.sess[1]) return;
        nexus::core::interface::Message tk{};
        tk.kind = nexus::core::interface::MessageKind::frame_tick;
        tk.frame_tick = {frame_seq, 640u, 400u, 640.0f, 400.0f, 1.0f};
        (void)it->second.sess[1]->send(it->second.conn[1], tk);
    }

    void send_window_channel(
        nexus::core::supervisor::PairId pair,
        const std::string& name,
        const std::string& body) {
        auto it = live_.find(pair);
        if (it == live_.end() || !it->second.sess[1]) return;
        nexus::core::interface::Message m{};
        m.kind = nexus::core::interface::MessageKind::channel;
        m.channel = {nexus::core::interface::ChannelOp::data, 99u, name, {},
                     std::vector<std::uint8_t>(body.begin(), body.end())};
        (void)it->second.sess[1]->send(it->second.conn[1], m);
    }

    void switch_presentation(nexus::core::supervisor::PairId pair, std::uint64_t surface, std::uint64_t) override {
        (void)presenter_.request_swap(pair);
        (void)surface;
    }

    void set_idle(nexus::core::supervisor::PairId, bool) override {}

    void poll_events(std::vector<nexus::core::supervisor::AppEvent>& out) override {
        for (auto& kv : live_) pump_one(kv.first, kv.second);
        out.insert(out.end(), events_.begin(), events_.end());
        events_.clear();
    }

private:
    struct LivePair {
        std::string build_id;
        std::string dso_path;
        nexus::core::platform::Handle conn[2];
        nexus::core::platform::Process proc[2];
        std::unique_ptr<nexus::core::interface::Session> sess[2];
        std::vector<std::uint8_t> handover;
    };

    static nexus::core::supervisor::AppEvent mk_ev(
        nexus::core::supervisor::PairId pair,
        nexus::core::supervisor::AppRole role,
        nexus::core::supervisor::AppEvent::Kind k,
        std::uint64_t sh = 0,
        std::uint64_t fn = 0,
        std::string det = {}) {
        nexus::core::supervisor::AppEvent ev{};
        ev.pair = pair;
        ev.role = role;
        ev.kind = k;
        ev.version = {1, 0};
        ev.surface_handle = sh;
        ev.frame_number = fn;
        ev.detail = std::move(det);
        return ev;
    }

    void pump_one(nexus::core::supervisor::PairId pair, LivePair& lp) {
        for (int r = 0; r < 2; ++r) {
            if (!lp.sess[r]) continue;
            const auto role = (r == 0) ? nexus::core::supervisor::AppRole::server
                                       : nexus::core::supervisor::AppRole::window;
            for (int n = 0; n < 16; ++n) {
                nexus::core::interface::Message m{};
                bool ready = false;
                auto ps = lp.sess[r]->poll_recv(lp.conn[r], m, ready);
                if (!ps.ok()) {
                    auto ex = mk_ev(pair, role, nexus::core::supervisor::AppEvent::Kind::exited, 0, 0, ps.what);
                    ex.exit_status = {false, 13};
                    events_.push_back(std::move(ex));
                    lp.sess[r].reset();
                    break;
                }
                if (!ready) break;
                if (m.kind == nexus::core::interface::MessageKind::ready) {
                    events_.push_back(mk_ev(pair, role, nexus::core::supervisor::AppEvent::Kind::ready, 0, 0, m.ready.detail));
                } else if (m.kind == nexus::core::interface::MessageKind::heartbeat) {
                    events_.push_back(mk_ev(pair, role, nexus::core::supervisor::AppEvent::Kind::heartbeat));
                } else if (m.kind == nexus::core::interface::MessageKind::handover) {
                    lp.handover = std::move(m.handover.payload);
                } else if (m.kind == nexus::core::interface::MessageKind::channel &&
                           m.channel.name == "nexus.runtime.snapshot") {
                    lp.handover = std::move(m.channel.payload);
                } else if (m.kind == nexus::core::interface::MessageKind::surface) {
                    const auto fmt = (m.surface.format == 2u)
                                         ? nexus::core::window::PixelFormat::bgra8
                                         : nexus::core::window::PixelFormat::rgba8;
                    nexus::core::window::SurfaceDesc sd{
                        m.surface.frame_number, m.surface.width_px, m.surface.height_px,
                        m.surface.scale, m.surface.kind, m.surface.stride, fmt};
                    if (presenter_.submit_surface(pair, sd, nullptr, std::move(m.handle)).ok()) {
                        events_.push_back(mk_ev(pair, role, nexus::core::supervisor::AppEvent::Kind::surface_frame,
                                                m.surface.frame_number, m.surface.frame_number));
                    }
                }
            }
        }
    }

    static void stop_children(LivePair& lp) {
        for (int i = 0; i < 2; ++i) {
            lp.conn[i].reset();
            if (lp.proc[i].running()) {
                nexus::core::platform::ExitStatus ex{};
                (void)lp.proc[i].kill_group();
                (void)lp.proc[i].wait(ex);
            }
        }
    }

    std::string self_exe_;
    std::string root_;
    nexus::core::window::Presenter& presenter_;
    std::map<std::string, std::string> dso_by_build_;
    std::map<nexus::core::supervisor::PairId, LivePair> live_;
    std::vector<nexus::core::supervisor::AppEvent> events_;
};

bool readback_has_rgb(
    nexus::core::window::Presenter& presenter,
    std::uint8_t r,
    std::uint8_t g,
    std::uint8_t b) {
    std::uint32_t w = 0, h = 0;
    std::vector<std::uint8_t> rgba;
    if (!presenter.readback_presented(w, h, rgba).ok() || w == 0 || h == 0) return false;
    for (std::size_t i = 0; i + 3 < rgba.size(); i += 4) {
        if (rgba[i] == r && rgba[i + 1] == g && rgba[i + 2] == b) return true;
    }
    return false;
}

void run_swap_suite(
    const std::string& self_exe,
    const std::string& root,
    const std::string& id_a,
    const std::string& dso_a,
    const std::string& id_b,
    const std::string& dso_b,
    const std::function<std::pair<std::string, std::string>()>& place_c_fn) {
    nexus::core::supervisor::FileRecordStore store(root);
    CUTOVER_CHECK(store.init_survival().ok());

    nexus::core::held::Manager held_mgr;
    CUTOVER_CHECK(held_mgr.open().ok());
    CutoverHeldHost held_host(held_mgr);

    int pty_master = -1, pty_slave = -1;
    CUTOVER_CHECK(::openpty(&pty_master, &pty_slave, nullptr, nullptr, nullptr) == 0);
    (void)::fcntl(pty_master, F_SETFD, FD_CLOEXEC);
    (void)::fcntl(pty_slave, F_SETFD, FD_CLOEXEC);

    nexus::core::held::Epoch app_ep1 = 0;
    CUTOVER_CHECK(held_mgr.begin_app(app_ep1).ok());

    nexus::core::held::SpawnRequest pty_req{};
    pty_req.kind = "pty";
    pty_req.argv = {self_exe, "--child-pty"};
    nexus::core::held::ChannelSpec pty_ch{};
    pty_ch.target_fds = {0, 1, 2};
    pty_ch.name = "pty";
    pty_ch.held_handle = nexus::core::platform::Handle(pty_master);
    pty_ch.child_handle = nexus::core::platform::Handle(pty_slave);
    pty_req.channels.push_back(std::move(pty_ch));
    nexus::core::held::HeldInfo pty_info{};
    CUTOVER_CHECK(held_mgr.spawn(pty_req, pty_info).ok());

    nexus::core::platform::Handle acp_held_ep, acp_child_ep;
    CUTOVER_CHECK(nexus::core::platform::local_pair(acp_held_ep, acp_child_ep).ok());
    nexus::core::held::SpawnRequest acp_req{};
    acp_req.kind = "acp";
    acp_req.argv = {self_exe, "--child-acp"};
    nexus::core::held::ChannelSpec acp_ch{};
    acp_ch.target_fds = {0, 1};
    acp_ch.name = "acp";
    acp_ch.held_handle = std::move(acp_held_ep);
    acp_ch.child_handle = std::move(acp_child_ep);
    acp_req.channels.push_back(std::move(acp_ch));
    nexus::core::held::HeldInfo acp_info{};
    CUTOVER_CHECK(held_mgr.spawn(acp_req, acp_info).ok());
    CUTOVER_CHECK(held_mgr.disconnect_app().ok());

    auto acquire_lent_fds = [&](nexus::core::platform::Handle& out_pty, nexus::core::platform::Handle& out_acp) {
        nexus::core::platform::Handle core_end, app_end;
        CUTOVER_CHECK(nexus::core::platform::local_pair(core_end, app_end).ok());
        nexus::core::held::LendResult lr1{}, lr2{};
        { auto ls1 = held_mgr.lend(pty_info.record.id, core_end, lr1); CUTOVER_CHECK_MSG(ls1.ok(), ls1.what); }
        CUTOVER_CHECK(lr1.handles_sent == 1);
        CUTOVER_CHECK(nexus::core::platform::recv_handle(app_end, out_pty).ok());
        { auto ls2 = held_mgr.lend(acp_info.record.id, core_end, lr2); CUTOVER_CHECK_MSG(ls2.ok(), ls2.what); }
        CUTOVER_CHECK(lr2.handles_sent == 1);
        CUTOVER_CHECK(nexus::core::platform::recv_handle(app_end, out_acp).ok());
    };

    auto ping_pty = [&](const nexus::core::platform::Handle& pty_fd, int seq) {
        const std::string cmd = "PING " + std::to_string(seq) + "\n";
        CUTOVER_CHECK(write_all_fd(static_cast<int>(pty_fd.get()), cmd.data(), cmd.size()));
        const std::string want = "PTY-SEQ-" + std::to_string(seq);
        std::string acc;
        char rbuf[256];
        const auto dl = steady_ms() + 4000;
        while (steady_ms() < dl) {
            std::size_t got = 0;
            if (nexus::core::platform::read_some_timeout(pty_fd, rbuf, sizeof(rbuf), 200, got).ok() && got > 0) {
                acc.append(rbuf, got);
                if (acc.find(want) != std::string::npos) return;
            }
        }
        CUTOVER_CHECK_MSG(false, "PTY ping timeout waiting for " + want + " got=" + acc);
    };

    nexus::core::rescue::DisplayRuntime runtime;
    nexus::core::window::WindowOptions wopts{};
    wopts.headless = false;
    wopts.initial = {640u, 400u, 1.0f, nexus::core::window::SafeAreaInsets{}, false};
    CUTOVER_CHECK(runtime.open(wopts, 3u).ok());

    CutoverBridgeAppPeer peer(self_exe, root, runtime.presenter());
    peer.map_build_dso(id_a, dso_a);
    peer.map_build_dso(id_b, dso_b);

    nexus::core::supervisor::Options sopts{};
    sopts.probation_ms = 800;
    sopts.heartbeat_timeout_ms = 10000;
    nexus::core::supervisor::Supervisor sup(
        root, store, held_host, peer, nexus::core::boot::system_clock(), sopts);

    CUTOVER_CHECK(sup.start().ok());
    nexus::core::interface::FrameTick tick{};
    const int kSwapWaitMs = kUnderSanitizer ? 25000 : 10000;
    CUTOVER_CHECK(wait_for_cond(kSwapWaitMs, [&]() {
        CUTOVER_CHECK(runtime.step_frame(sup, tick).ok());
        return sup.snapshot().phase == nexus::core::supervisor::Phase::running &&
               sup.snapshot().last_good == id_a;
    }));
    CUTOVER_CHECK(wait_for_cond(4000, [&]() {
        CUTOVER_CHECK(runtime.step_frame(sup, tick).ok());
        return readback_has_rgb(runtime.presenter(), 0x58u, 0xA6u, 0xFFu);
    }));

    // Verify OverlayController Rescue chord passthrough -> L9 Rescue View + recover back to A:
    {
        nexus::app::application::OverlayController ov;
        nexus::core::interface::Input rescue_in{};
        rescue_in.kind = nexus::core::interface::InputKind::key_down;
        rescue_in.modifiers = nexus::core::interface::mod::control | nexus::core::interface::mod::alt | nexus::core::interface::mod::shift;
        rescue_in.key_code = 0x29u;
        rescue_in.key_sym = 27u;
        CUTOVER_CHECK(ov.route_input(rescue_in, false) == nexus::app::application::OverlayInputAction::PassToCoreRescue);

        nexus::core::window::WindowEvent we{};
        we.kind = nexus::core::interface::InputKind::key_down;
        we.modifiers = rescue_in.modifiers;
        we.key_code = rescue_in.key_code;
        we.key_sym = rescue_in.key_sym;
        CUTOVER_CHECK(runtime.presenter().inject_event(we).ok());
        bool had = false;
        nexus::core::interface::Message msg{};
        nexus::core::window::OwnerId tgt = 0;
        std::vector<std::uint8_t> pty_bytes;
        CUTOVER_CHECK(runtime.route_next_input(had, msg, tgt, pty_bytes).ok());
        CUTOVER_CHECK(runtime.rescue().active());
        CUTOVER_CHECK(runtime.presenter().snapshot().rescue_active);
        CUTOVER_CHECK(runtime.recover_to_app(sup.snapshot().active_pair).ok());
        CUTOVER_CHECK(!runtime.rescue().active());
    }

    std::string acp_acc;
    {
        nexus::core::platform::Handle pty_a, acp_a;
        acquire_lent_fds(pty_a, acp_a);
        ping_pty(pty_a, 1);

        const std::string init_req =
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\"}\n"
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"session/new\"}\n"
            "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"session/prompt\"}\n";
        CUTOVER_CHECK(write_all_fd(static_cast<int>(acp_a.get()), init_req.data(), init_req.size()));
        char rbuf[4096];
        for (int n = 0; n < 20; ++n) {
            std::size_t got = 0;
            if (nexus::core::platform::read_some_timeout(acp_a, rbuf, sizeof(rbuf), 15, got).ok() && got > 0) {
                acp_acc.append(rbuf, got);
            }
            if (acp_acc.find("ACP-TOK-0005") != std::string::npos) break;
        }
    }

    peer.send_window_channel(
        sup.snapshot().active_pair,
        "cutover.set_state",
        "filter state=ready card card-55 scroll 314 draft live_handover_draft");
    std::this_thread::sleep_for(std::chrono::milliseconds(40));

    // Live Swap A -> B (`2.0.1` green accent, preserves AppWindowBridgeHandover + L5 PTY/ACP!):
    { auto swb = sup.swap(id_b); CUTOVER_CHECK_MSG(swb.ok(), swb.what); }
    CUTOVER_CHECK(wait_for_cond(kUnderSanitizer ? 25000 : 12000, [&]() {
        CUTOVER_CHECK(runtime.step_frame(sup, tick).ok());
        const auto s = sup.snapshot();
        return s.phase == nexus::core::supervisor::Phase::running && s.last_good == id_b;
    }));
    CUTOVER_CHECK(wait_for_cond(4000, [&]() {
        CUTOVER_CHECK(runtime.step_frame(sup, tick).ok());
        return readback_has_rgb(runtime.presenter(), 0x3Fu, 0xB9u, 0x50u);
    }));

    const auto ho_bytes = sup.snapshot().handover;
    CUTOVER_CHECK(!ho_bytes.empty());
    nexus::app::application::AppWindowBridgeHandover decoded_ho{};
    CUTOVER_CHECK(nexus::app::application::decode_bridge_handover(ho_bytes.data(), ho_bytes.size(), decoded_ho));
    CUTOVER_CHECK(decoded_ho.views_filter == "state=ready");
    CUTOVER_CHECK(decoded_ho.views_selected_card == "card-55");
    nexus::app::window::WindowShell check_shell(
        nexus::app::window::ChromeConfig{},
        nexus::app::window::PlatformAuthKind::AppleLocalAuthentication,
        600.0,
        false);
    CUTOVER_CHECK(check_shell.restore_handover(decoded_ho.window_shell_bytes).is_ok());
    CUTOVER_CHECK(check_shell.draft_for_session(1001u).text == "live_handover_draft");

    {
        nexus::core::platform::Handle pty_b, acp_b;
        acquire_lent_fds(pty_b, acp_b);
        nexus::core::held::HeldInfo p_now{}, a_now{};
        CUTOVER_CHECK(held_mgr.poll(pty_info.record.id, p_now).ok());
        CUTOVER_CHECK(held_mgr.poll(acp_info.record.id, a_now).ok());
        CUTOVER_CHECK(p_now.record.pid == pty_info.record.pid && p_now.record.state == nexus::core::held::State::running);
        CUTOVER_CHECK(a_now.record.pid == acp_info.record.pid && a_now.record.state == nexus::core::held::State::running);

        ping_pty(pty_b, 42);
        char rbuf[4096];
        const auto dl = steady_ms() + 5000;
        while (steady_ms() < dl && acp_acc.find("end_turn") == std::string::npos) {
            std::size_t got = 0;
            if (nexus::core::platform::read_some_timeout(acp_b, rbuf, sizeof(rbuf), 50, got).ok() && got > 0) {
                acp_acc.append(rbuf, got);
            }
        }
        CUTOVER_CHECK(acp_acc.find("ACP-TOK-0001") != std::string::npos);
        CUTOVER_CHECK(acp_acc.find("ACP-TOK-0080") != std::string::npos);
        CUTOVER_CHECK(acp_acc.find("end_turn") != std::string::npos);
    }

    // Now place C on disk while B is live `last_good`, then Swap B -> C (`crash_probation=1`):
    const auto c_pair = place_c_fn();
    const std::string id_c = c_pair.first;
    const std::string& dso_c = c_pair.second;
    peer.map_build_dso(id_c, dso_c);
    { auto swc = sup.swap(id_c); CUTOVER_CHECK_MSG(swc.ok(), swc.what); }
    CUTOVER_CHECK(wait_for_cond(kUnderSanitizer ? 25000 : 12000, [&]() {
        CUTOVER_CHECK(runtime.step_frame(sup, tick).ok());
        const auto s = sup.snapshot();
        return s.phase == nexus::core::supervisor::Phase::running &&
               s.last_good == id_b &&
               sup.is_shunned(id_c);
    }));
    CUTOVER_CHECK(wait_for_cond(4000, [&]() {
        CUTOVER_CHECK(runtime.step_frame(sup, tick).ok());
        return readback_has_rgb(runtime.presenter(), 0x3Fu, 0xB9u, 0x50u);
    }));

    {
        nexus::core::platform::Handle pty_post, acp_post;
        acquire_lent_fds(pty_post, acp_post);
        nexus::core::held::HeldInfo p_now{};
        CUTOVER_CHECK(held_mgr.poll(pty_info.record.id, p_now).ok());
        CUTOVER_CHECK(p_now.record.pid == pty_info.record.pid && p_now.record.state == nexus::core::held::State::running);
        ping_pty(pty_post, 99);
        CUTOVER_CHECK(write_all_fd(static_cast<int>(pty_post.get()), "QUIT\n", 5));
    }

    (void)held_mgr.shutdown();
    runtime.close();
}

void run_t2_live_swap_and_held_preservation(const std::string& self_exe) {
    ScopedTempDir tmp("cutover-t2");
    const std::string fake_home = (tmp.path / "home").string();
    const std::string root = (tmp.path / "core_root").string();
    fs::create_directories(fake_home);
    fs::create_directories(root);

    nexus::core::supervisor::FileRecordStore store(root);
    CUTOVER_CHECK(store.init_survival().ok());

    const auto env = clean_isolated_env(fake_home, root);
    const std::string seeds =
        "cutover-t2:"
        "101112131415161718191a1b1c1d1e1f202122232425262728292a2b2c2d2e2f:"
        "505152535455565758595a5b5c5d5e5f606162636465666768696a6b6c6d6e6f";
    auto place_signed_dso = [&](const std::string& dso_path) {
        auto r = run_cli_capture(
            {NEXUS_CUTOVER_CLI_BIN, "place-app", "--root", root, "--app", dso_path, "--sign-seeds", seeds},
            env, tmp.path.string());
        CUTOVER_CHECK_MSG(!r.status.signaled && r.status.code == 0, r.err);
        return trim_ascii(r.out);
    };

    const std::string id_a = place_signed_dso(NEXUS_CUTOVER_APP_A_DSO);
    nexus::core::supervisor::SupervisorRecord srec{};
    CUTOVER_CHECK(store.load(srec).ok());
    srec.last_good = id_a;
    srec.good_ring = {id_a};
    CUTOVER_CHECK(store.save(srec).ok());

    const std::string id_b = place_signed_dso(NEXUS_CUTOVER_APP_B_DSO);
    run_swap_suite(
        self_exe, root,
        id_a, NEXUS_CUTOVER_APP_A_DSO,
        id_b, NEXUS_CUTOVER_APP_B_DSO,
        [&]() {
            const std::string cid = place_signed_dso(NEXUS_CUTOVER_APP_C_DSO);
            return std::make_pair(cid, std::string(NEXUS_CUTOVER_APP_C_DSO));
        });
    std::printf("[PASS] T2: A->B->C(crash)->B live IOSurface/shm swap + AppWindowBridgeHandover + L5 PTY/ACP survival\n");
}

void run_t3_wall_and_broker_parity(const std::string& self_exe) {
    ScopedTempDir tmp("cutover-t3");
    const fs::path ai_home = tmp.path / "ai_home";
    const fs::path sibling_dir = tmp.path / "sibling_home";
    const fs::path ssh_dir = tmp.path / "ssh_dir";
    const fs::path wal_tmp = tmp.path / "wal_tmp";
    fs::create_directories(ai_home);
    fs::create_directories(sibling_dir);
    fs::create_directories(ssh_dir);
    fs::create_directories(wal_tmp);

    const fs::path own_txt = ai_home / "own.txt";
    const fs::path sibling_secret = sibling_dir / "secret.txt";
    const fs::path outside_write = tmp.path / "outside.txt";
    const fs::path ssh_key = ssh_dir / "id_ed25519";
    { std::ofstream(own_txt) << "emma-owned\n"; }
    { std::ofstream(sibling_secret) << "SILO_SECRET_ROWAN\n"; }
    { std::ofstream(ssh_key) << "PRIVATE_SSH_KEY\n"; }
    fs::permissions(sibling_secret, fs::perms::owner_all, fs::perm_options::replace);
    fs::permissions(ssh_key, fs::perms::owner_read, fs::perm_options::replace);
    std::error_code ec;
    fs::create_symlink(sibling_secret, ai_home / "escape_link", ec);

    nexus::core::platform::Handle dial_srv, dial_cli;
    CUTOVER_CHECK(nexus::core::platform::local_pair(dial_srv, dial_cli).ok());

    nexus::app::broker::BrokerConfig bcfg{};
    bcfg.directory.owner = "glenn";
    nexus::app::broker::McpServer server(std::move(bcfg));
    nexus::app::broker::CallerContext caller{};
    caller.ai_name = "emma";
    caller.owner = "glenn";
    caller.workspace_org = "robotgamedevelopers";
    caller.session_id = "cutover-t3-sess";

    std::atomic<bool> srv_done{false};
    std::thread srv_thread([&]() {
        (void)server.accept_and_serve_dial(dial_srv, caller);
        srv_done.store(true);
    });

    nexus::app::wall::WallPolicySpec spec{};
    spec.role = nexus::app::wall::SeatRole::ai;
    spec.seat_name = "emma";
    spec.login_home = tmp.path.string();
    spec.ai_home = ai_home.string();
    spec.tmp_dir = wal_tmp.string();
    spec.cwd = ai_home.string();
    spec.sibling_homes = {sibling_dir.string()};
    spec.deny_dirs = {ssh_dir.string()};
    spec.extra_read_dirs = {fs::path(self_exe).parent_path().string()};
    spec.net_deny = true;
    spec.no_ssh = true;
    spec.strip_agent_env = true;
    spec.preflight_command = true;
    spec.caller_env = {"SSH_AUTH_SOCK=/tmp/fake-agent.sock", "SSH_AGENT_PID=99999"};
    spec.argv = {
        self_exe,
        "--child-walled",
        ai_home.string(),
        sibling_secret.string(),
        outside_write.string(),
        ssh_key.string(),
        std::to_string(static_cast<int>(dial_cli.get())),
    };
    spec.preserve_fds = {static_cast<int>(dial_cli.get())};

    const nexus::app::wall::RunResult rr = nexus::app::wall::run_walled(spec);
    dial_cli.reset();
    dial_srv.reset();
    srv_thread.join();

    CUTOVER_CHECK_MSG(rr.launched && rr.exit_code == 0,
                      "wall failed exit=" + std::to_string(rr.exit_code) + " stderr=" + rr.stderr_text);
    CUTOVER_CHECK(rr.stdout_text.find("WALLED_OK") != std::string::npos);
    CUTOVER_CHECK(fs::exists(ai_home / "sandbox_wrote.txt"));
    CUTOVER_CHECK(!fs::exists(outside_write));
    std::printf("[PASS] T3: Kernel sandbox (Seatbelt/Landlock+seccomp) + A7 --dial-fd parity\n");
}

// `boot` spawns `core run` in its own process group with a lifeline on stdin. Killing `bproc` via
// `kill_group()` closes the lifeline, after which `core run` tears down asynchronously (releasing
// `/supervisor.lock` and `/record.lock` once `held_mgr.shutdown()` finishes). Drain all four locks
// before subsequent `FileRecordStore::load`, `place-app`, or temp-dir cleanup runs.
static bool stop_boot_and_drain_locks(nexus::core::platform::Process& bproc, const std::string& core_home) {
    nexus::core::platform::ExitStatus ex{};
    if (bproc.running()) {
        (void)bproc.kill_group();
        (void)bproc.wait(ex);
    } else {
        (void)bproc.wait(ex);
    }
    return wait_for_cond(kUnderSanitizer ? 25000 : 15000, [&]() {
        for (const char* lk : {"/boot.lock", "/service.lock", "/supervisor.lock", "/record.lock"}) {
            bool held = false;
            std::int64_t pid = 0;
            if (!nexus::core::platform::read_lock_holder_pid(core_home + lk, held, pid).ok() || held) {
                return false;
            }
        }
        return true;
    });
}

void run_t4_boot_fallback() {
    ScopedTempDir tmp("cutover-t4");
    const std::string fake_home = (tmp.path / "home").string();
    const std::string core_home = fake_home + "/.nexus/core";
    fs::create_directories(core_home);
    const std::string boot_bin = core_home + "/boot";
    const auto env = clean_isolated_env(fake_home, core_home);

    auto boot_until = [&](const std::function<bool()>& pred) -> bool {
        nexus::core::platform::Handle stdin_w, stdin_r, out_p, out_c;
        CUTOVER_CHECK(nexus::core::platform::local_pair(stdin_w, stdin_r).ok());
        CUTOVER_CHECK(nexus::core::platform::local_pair(out_p, out_c).ok());
        nexus::core::platform::SpawnOptions bsp{};
        bsp.argv = {boot_bin, "boot", core_home};
        bsp.inherit_environment = false;
        bsp.environment = env;
        bsp.handles = {{0, stdin_r.get()}, {1, out_c.get()}, {2, out_c.get()}};
        nexus::core::platform::Process bproc;
        CUTOVER_CHECK(nexus::core::platform::Process::spawn(bsp, bproc).ok());
        stdin_r.reset();
        out_c.reset();

        const bool ok = wait_for_cond(12000, pred);
        const bool still_running = bproc.running();
        stdin_w.reset();
        const bool drained = stop_boot_and_drain_locks(bproc, core_home);
        return ok && still_running && drained;
    };

    CUTOVER_CHECK(nexus::core::boot::install_boot(core_home, NEXUS_CUTOVER_CORE_BIN).ok());
    std::string id200, id201;
    CUTOVER_CHECK(nexus::core::boot::install(core_home, NEXUS_CUTOVER_CORE_BIN, id200).ok());
    CUTOVER_CHECK(boot_until([&]() {
        std::string fb;
        return fs::exists(core_home + "/cores/" + id200 + "/good") &&
               nexus::core::platform::read_file(core_home + "/fallback", 128, fb).ok() &&
               trim_ascii(fb) == id200;
    }));

    CUTOVER_CHECK(nexus::core::boot::install(core_home, NEXUS_CUTOVER_CORRUPT_CORE_BIN, id201).ok());
    const bool fell_back = boot_until([&]() {
        std::string ref_why, fb;
        return nexus::core::platform::read_file(core_home + "/cores/" + id201 + "/refused", 4096, ref_why).ok() &&
               ref_why.find("before its first-start-good mark") != std::string::npos &&
               nexus::core::platform::read_file(core_home + "/fallback", 128, fb).ok() &&
               trim_ascii(fb) == id200;
    });
    CUTOVER_CHECK(fell_back);

    // Also test a hung candidate core (NEXUS_CORRUPT_CORE_MODE=hang) timing out past deadline_ms:
    // boot::launch must reap the hung child, record the deadline refusal, and fall back to id200.
    {
        const std::string hang_home = (tmp.path / "home_hang").string();
        const std::string hang_root = hang_home + "/.nexus/core";
        fs::create_directories(hang_root);
        std::string hang_id_good, hang_id_bad;
        CUTOVER_CHECK(nexus::core::boot::install_boot(hang_root, NEXUS_CUTOVER_CORE_BIN).ok());
        CUTOVER_CHECK(nexus::core::boot::install(hang_root, NEXUS_CUTOVER_CORE_BIN, hang_id_good).ok());
        const auto hang_env = clean_isolated_env(hang_home, hang_root);

        {
            nexus::core::platform::Handle sw, sr, op, oc;
            CUTOVER_CHECK(nexus::core::platform::local_pair(sw, sr).ok());
            CUTOVER_CHECK(nexus::core::platform::local_pair(op, oc).ok());
            nexus::core::platform::SpawnOptions bsp{};
            bsp.argv = {hang_root + "/boot", "boot", hang_root};
            bsp.inherit_environment = false;
            bsp.environment = hang_env;
            bsp.handles = {{0, sr.get()}, {1, oc.get()}, {2, oc.get()}};
            nexus::core::platform::Process bproc;
            CUTOVER_CHECK(nexus::core::platform::Process::spawn(bsp, bproc).ok());
            sr.reset();
            oc.reset();
            const bool good_ok = wait_for_cond(kUnderSanitizer ? 25000 : 12000, [&]() {
                std::string fb;
                return fs::exists(hang_root + "/cores/" + hang_id_good + "/good") &&
                       nexus::core::platform::read_file(hang_root + "/fallback", 128, fb).ok() &&
                       trim_ascii(fb) == hang_id_good;
            });
            sw.reset();
            CUTOVER_CHECK(stop_boot_and_drain_locks(bproc, hang_root));
            CUTOVER_CHECK(good_ok);
        }

        CUTOVER_CHECK(nexus::core::boot::install(hang_root, NEXUS_CUTOVER_CORRUPT_CORE_BIN, hang_id_bad).ok());
        CUTOVER_CHECK(::setenv("NEXUS_CORRUPT_CORE_MODE", "hang", 1) == 0);
        nexus::core::boot::clear_stop_signal();
        nexus::core::boot::LaunchOptions lopts{};
        lopts.deadline_ms = 300;
        lopts.poll_ms = 20;
        nexus::core::platform::ExitStatus ended{};
        nexus::core::platform::Status launch_st;
        std::thread launcher([&]() {
            launch_st = nexus::core::boot::launch(
                hang_root, nexus::core::boot::system_clock(), lopts, ended);
        });
        const bool hang_fell_back = wait_for_cond(kUnderSanitizer ? 15000 : 8000, [&]() {
            std::string ref_why, fb;
            return nexus::core::platform::read_file(
                       hang_root + "/cores/" + hang_id_bad + "/refused", 4096, ref_why).ok() &&
                   ref_why.find("no first-start-good mark within 300 ms") != std::string::npos &&
                   nexus::core::platform::read_file(hang_root + "/fallback", 128, fb).ok() &&
                   trim_ascii(fb) == hang_id_good;
        });
        nexus::core::boot::request_stop();
        launcher.join();
        nexus::core::boot::clear_stop_signal();
        CUTOVER_CHECK(wait_core_gone(hang_root));
        ::unsetenv("NEXUS_CORRUPT_CORE_MODE");
        CUTOVER_CHECK_MSG(launch_st.ok(), launch_st.what);
        CUTOVER_CHECK(hang_fell_back);
    }

    std::printf("[PASS] T4: Bad core %s (exit & hang-deadline) refused -> automatic boot fallback to %s\n",
                id201.c_str(), id200.c_str());
}

void run_packaging_and_swap_e2e_test(const std::string& self_exe) {
    ScopedTempDir tmp("cutover-pack-e2e");
    const std::string fake_home = (tmp.path / "home").string();
    const std::string core_home = fake_home + "/.nexus/core";
    const std::string outside_cwd = (tmp.path / "installer_cwd").string();
    fs::create_directories(fake_home);
    fs::create_directories(outside_cwd);

    const std::string cli_bin = NEXUS_CUTOVER_CLI_BIN;
    const std::string v200_exe = NEXUS_CUTOVER_CORE_BIN;
    const auto base_env = clean_isolated_env(fake_home, core_home);

#if defined(__APPLE__)
    const std::string bundle_dir = NEXUS_CUTOVER_MACOS_APP_BUNDLE;
    CUTOVER_CHECK(fs::exists(bundle_dir + "/Contents/Info.plist"));
    CUTOVER_CHECK(fs::exists(bundle_dir + "/Contents/MacOS/Nexus"));
    CUTOVER_CHECK(fs::exists(bundle_dir + "/Contents/Resources/nexus.icns"));
    {
        auto cs = run_cli_capture({"/usr/bin/codesign", "--verify", "--deep", "--strict", bundle_dir}, base_env);
        CUTOVER_CHECK_MSG(!cs.status.signaled && cs.status.code == 0, cs.err);
        auto pl = run_cli_capture({"/usr/bin/plutil", "-lint", bundle_dir + "/Contents/Info.plist"}, base_env);
        CUTOVER_CHECK(!pl.status.signaled && pl.status.code == 0);
        auto ot = run_cli_capture({"/usr/bin/otool", "-L", bundle_dir + "/Contents/MacOS/Nexus"}, base_env);
        CUTOVER_CHECK(!ot.status.signaled && ot.status.code == 0);
        CUTOVER_CHECK(ot.out.find("Prax") == std::string::npos && ot.out.find("prax") == std::string::npos);
        auto oa = run_cli_capture({"/usr/bin/otool", "-L", NEXUS_CUTOVER_APP_A_DSO}, base_env);
        CUTOVER_CHECK(oa.out.find("Prax") == std::string::npos && oa.out.find("prax") == std::string::npos);
    }
#else
    {
        auto ld = run_cli_capture({"/usr/bin/ldd", cli_bin}, base_env);
        CUTOVER_CHECK(!ld.status.signaled && ld.status.code == 0);
        CUTOVER_CHECK(ld.out.find("Prax") == std::string::npos && ld.out.find("prax") == std::string::npos);
        auto la = run_cli_capture({"/usr/bin/ldd", NEXUS_CUTOVER_APP_A_DSO}, base_env);
        CUTOVER_CHECK(la.out.find("Prax") == std::string::npos && la.out.find("prax") == std::string::npos);
    }
#endif

    // 1. Refuse live install-origin guards (`NEXUS_AGENT`, `NEXUS_PARENT`, `NEXUS_CHILD`, `NEXUS_SESSION`):
    for (const char* blocked_env : {"NEXUS_AGENT=emma", "NEXUS_PARENT=1", "NEXUS_CHILD=1", "NEXUS_SESSION=s1"}) {
        auto env2 = base_env;
        env2.push_back(blocked_env);
        auto r = run_cli_capture({cli_bin, "install", "--executable", v200_exe, "--install-boot"}, env2, outside_cwd);
        CUTOVER_CHECK_MSG(r.status.signaled || r.status.code != 0, std::string("expected refusal for ") + blocked_env);
    }

    const std::string seeds =
        "cutover-root:"
        "101112131415161718191a1b1c1d1e1f202122232425262728292a2b2c2d2e2f:"
        "505152535455565758595a5b5c5d5e5f606162636465666768696a6b6c6d6e6f";

    // 2. Fresh 2.0.0 `nexus-core install` -> `place-app` -> `service-config` pointing strictly at `<core_home>/boot`:
    {
        auto r = run_cli_capture(
            {cli_bin, "install", "--root", core_home, "--executable", v200_exe,
             "--install-boot", "--app", NEXUS_CUTOVER_APP_A_DSO, "--sign-seeds", seeds, "--write-service"},
            base_env, outside_cwd);
        CUTOVER_CHECK_MSG(!r.status.signaled && r.status.code == 0, r.err);
    }
    std::string id200;
    CUTOVER_CHECK(nexus::core::platform::read_file(core_home + "/current", 128, id200).ok());
    id200 = trim_ascii(id200);
    CUTOVER_CHECK(id200.size() == 16);

    const std::string plist_check = (tmp.path / "check.plist").string();
    const std::string unit_check = (tmp.path / "check.service").string();
    auto ps_res = run_cli_capture(
        {cli_bin, "service-config", "--root", core_home, "--kind", "launchd", "--output", plist_check},
        base_env, outside_cwd);
    CUTOVER_CHECK(!ps_res.status.signaled && ps_res.status.code == 0);
    std::string plist_txt;
    CUTOVER_CHECK(nexus::core::platform::read_file(plist_check, 65536, plist_txt).ok());
    CUTOVER_CHECK(nexus::app::cutover::validate_service_definition(
                      nexus::core::boot::Service::launchd, plist_txt, fake_home).ok());
#if defined(__APPLE__)
    auto pl = run_cli_capture(
        {"/usr/bin/plutil", "-lint", fake_home + "/Library/LaunchAgents/com.robotgamedevelopers.nexus-core.plist"},
        base_env);
    CUTOVER_CHECK(!pl.status.signaled && pl.status.code == 0);
#endif
    auto us_res = run_cli_capture(
        {cli_bin, "service-config", "--root", core_home, "--kind", "systemd", "--output", unit_check},
        base_env, outside_cwd);
    CUTOVER_CHECK(!us_res.status.signaled && us_res.status.code == 0);
    std::string unit_txt;
    CUTOVER_CHECK(nexus::core::platform::read_file(unit_check, 65536, unit_txt).ok());
    CUTOVER_CHECK(nexus::app::cutover::validate_service_definition(
                      nexus::core::boot::Service::systemd, unit_txt, fake_home).ok());

    // 3. Boot `2.0.0` via `<core_home>/boot` -> real `core` + `application.{dylib,so}` runs -> marks `good` + `fallback`!
    {
        nexus::core::platform::Handle sw, sr, op, oc;
        CUTOVER_CHECK(nexus::core::platform::local_pair(sw, sr).ok());
        CUTOVER_CHECK(nexus::core::platform::local_pair(op, oc).ok());
        nexus::core::platform::SpawnOptions bsp{};
        bsp.argv = {core_home + "/boot", "boot", core_home};
        bsp.inherit_environment = false;
        bsp.environment = base_env;
        bsp.handles = {{0, sr.get()}, {1, oc.get()}, {2, oc.get()}};
        nexus::core::platform::Process bproc;
        CUTOVER_CHECK(nexus::core::platform::Process::spawn(bsp, bproc).ok());
        sr.reset();
        oc.reset();
        const bool ok_good = wait_for_cond(kUnderSanitizer ? 25000 : 12000, [&]() {
            std::string fb;
            return fs::exists(core_home + "/cores/" + id200 + "/good") &&
                   nexus::core::platform::read_file(core_home + "/fallback", 128, fb).ok() &&
                   trim_ascii(fb) == id200;
        });
        sw.reset();
        CUTOVER_CHECK(stop_boot_and_drain_locks(bproc, core_home));
        CUTOVER_CHECK(ok_good);
        CUTOVER_CHECK(wait_core_gone(core_home));
    }

    // 4. Place Candidate B & C via real signed `nexus-core place-app` and run live Supervisor swap A -> B -> C(crash) -> B
    //    with IOSurface/shm presentation, AppWindowBridgeHandover, Rescue chord -> L9 Rescue View, and L5 PTY/ACP!
    nexus::core::supervisor::FileRecordStore fstore(core_home);
    nexus::core::supervisor::SupervisorRecord srec{};
    const auto load_st = fstore.load(srec);
    CUTOVER_CHECK_MSG(load_st.ok(), load_st.what);
    const std::string app_a_id = srec.last_good;
    CUTOVER_CHECK(!app_a_id.empty());

    auto place_cli_app = [&](const std::string& dso_path) {
        auto r = run_cli_capture(
            {cli_bin, "place-app", "--root", core_home, "--app", dso_path, "--sign-seeds", seeds},
            base_env, outside_cwd);
        CUTOVER_CHECK_MSG(!r.status.signaled && r.status.code == 0, r.err);
        return trim_ascii(r.out);
    };
    const std::string app_b_id = place_cli_app(NEXUS_CUTOVER_APP_B_DSO);

    run_swap_suite(
        self_exe, core_home,
        app_a_id, core_home + "/apps/" + app_a_id + "/" + nexus::core::supervisor::application_library_name(),
        app_b_id, core_home + "/apps/" + app_b_id + "/" + nexus::core::supervisor::application_library_name(),
        [&]() {
            const std::string cid = place_cli_app(NEXUS_CUTOVER_APP_C_DSO);
            return std::make_pair(
                cid,
                core_home + "/apps/" + cid + "/" + nexus::core::supervisor::application_library_name());
        });

    // 5. Bad `2.0.1` core boot fallback to `2.0.0` in the SAME isolated `$HOME`:
    std::string id201;
    CUTOVER_CHECK(nexus::core::boot::install(core_home, NEXUS_CUTOVER_CORRUPT_CORE_BIN, id201).ok());
    {
        nexus::core::platform::Handle sw, sr, op, oc;
        CUTOVER_CHECK(nexus::core::platform::local_pair(sw, sr).ok());
        CUTOVER_CHECK(nexus::core::platform::local_pair(op, oc).ok());
        nexus::core::platform::SpawnOptions bsp{};
        bsp.argv = {core_home + "/boot", "boot", core_home};
        bsp.inherit_environment = false;
        bsp.environment = base_env;
        bsp.handles = {{0, sr.get()}, {1, oc.get()}, {2, oc.get()}};
        nexus::core::platform::Process bproc;
        CUTOVER_CHECK(nexus::core::platform::Process::spawn(bsp, bproc).ok());
        sr.reset();
        oc.reset();
        const bool fallback_ok = wait_for_cond(kUnderSanitizer ? 25000 : 12000, [&]() {
            std::string ref_why, fb;
            return nexus::core::platform::read_file(core_home + "/cores/" + id201 + "/refused", 4096, ref_why).ok() &&
                   ref_why.find("before its first-start-good mark") != std::string::npos &&
                   nexus::core::platform::read_file(core_home + "/fallback", 128, fb).ok() &&
                   trim_ascii(fb) == id200;
        });
        const bool fallback_running = bproc.running();
        sw.reset();
        CUTOVER_CHECK(stop_boot_and_drain_locks(bproc, core_home));
        CUTOVER_CHECK(fallback_ok && fallback_running);
    }
    std::printf("[PASS] cutover_packaging_and_swap_e2e_test: isolated $HOME install -> service-config -> IOSurface/shm -> swap A->B->C(crash)->B -> core 2.0.1->2.0.0 fallback\n");
}

// ============================================================================
// Live Cross-OS UDP SSP/AES-OCB Modes (`--t1-server` & `--t1-client`)
// ============================================================================

std::vector<std::uint8_t> decode_hex_key(const std::string& hex) {
    nexus::core::crypto::Bytes raw;
    CUTOVER_CHECK(nexus::core::crypto::hex_to_bytes(hex, raw));
    CUTOVER_CHECK(raw.size() == nexus::core::link::kAes256KeyBytes);
    return raw;
}

std::string resolve_ipv4_literal(const std::string& host) {
    struct addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    struct addrinfo* res = nullptr;
    CUTOVER_CHECK(::getaddrinfo(host.c_str(), nullptr, &hints, &res) == 0 && res != nullptr);
    char buf[INET_ADDRSTRLEN]{};
    const auto* sin = reinterpret_cast<const struct sockaddr_in*>(res->ai_addr);
    CUTOVER_CHECK(::inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf)) != nullptr);
    ::freeaddrinfo(res);
    return std::string(buf);
}

void run_t1_udp_server(std::uint16_t port, const std::string& hex_key) {
    ScopedTempDir tmp("cutover-t1-srv");
    const auto key = decode_hex_key(hex_key);
    nexus::core::link::Aes256OcbCipher cipher;
    CUTOVER_CHECK(nexus::core::link::Aes256OcbCipher::create(key, cipher).ok());
    nexus::core::link::UdpSocket udp;
    CUTOVER_CHECK(udp.open_bound("0.0.0.0", port).ok());
    std::printf("T1_SERVER_READY port=%u\n", static_cast<unsigned>(udp.local_port()));
    std::fflush(stdout);

    nexus::core::link::SessionOptions sopts;
    nexus::core::link::MemoryEpochStore sopts_epochs;
    sopts.epochs = &sopts_epochs;
    sopts.role = nexus::core::link::Role::server;
    sopts.pacing_ms = 1;
    nexus::core::link::Session sess(sopts, cipher, udp, nexus::core::link::system_clock());
    nexus::app::cutover::L4ChannelTransport tp(sess);
    T1ServerEngine engine(tmp.path / "server", tp);

    const auto dl = steady_ms() + 30000;
    while (steady_ms() < dl && !engine.done()) {
        engine.tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CUTOVER_CHECK_MSG(engine.done(), std::string("cross-OS T1 UDP server timed out waiting for client"));
    std::printf("T1_SERVER_OK\n");
}

void run_t1_udp_client(const std::string& host, std::uint16_t port, const std::string& hex_key) {
    ScopedTempDir tmp("cutover-t1-cli");
    const auto key = decode_hex_key(hex_key);
    nexus::core::link::Aes256OcbCipher cipher;
    CUTOVER_CHECK(nexus::core::link::Aes256OcbCipher::create(key, cipher).ok());
    nexus::core::link::UdpSocket udp;
    CUTOVER_CHECK(udp.open_client(false).ok());

    const std::string ip = resolve_ipv4_literal(host);
    nexus::core::link::SessionOptions copts;
    nexus::core::link::MemoryEpochStore copts_epochs;
    copts.epochs = &copts_epochs;
    copts.role = nexus::core::link::Role::client;
    copts.peer = {ip, port};
    copts.pacing_ms = 1;
    nexus::core::link::Session sess(copts, cipher, udp, nexus::core::link::system_clock());
    nexus::app::cutover::L4ChannelTransport tp(sess);

    const T1Receipt r = run_t1_client_against_transport(tmp.path / "client", tp, []() {});
    std::printf("T1_CLIENT_OK host=%s port=%u wire_sha256=%s blob_sha256=%s starlark_live_rtt=%.2fms\n",
                host.c_str(), static_cast<unsigned>(port), r.wire_sha256.c_str(),
                r.blob_sha256.c_str(), r.starlark_rtt_ms);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--child-pty") == 0) return child_pty_main();
    if (argc >= 2 && std::strcmp(argv[1], "--child-acp") == 0) return child_acp_main();
    if (argc >= 2 && std::strcmp(argv[1], "--child-walled") == 0) return child_walled_main(argc, argv);
    if (argc >= 4 && std::strcmp(argv[1], "--app-child") == 0) return app_child_main(argc, argv);

    if (argc == 4 && std::strcmp(argv[1], "--t1-server") == 0) {
        run_t1_udp_server(static_cast<std::uint16_t>(std::atoi(argv[2])), argv[3]);
        return 0;
    }
    if (argc == 5 && std::strcmp(argv[1], "--t1-client") == 0) {
        run_t1_udp_client(argv[2], static_cast<std::uint16_t>(std::atoi(argv[3])), argv[4]);
        return 0;
    }

    std::string self_exe;
    CUTOVER_CHECK(nexus::core::platform::self_path(self_exe).ok());

    std::string mode = "all";
    if (argc >= 3 && std::strcmp(argv[1], "--test") == 0) mode = argv[2];

    if (mode == "service" || mode == "all") run_service_unit_tests(NEXUS_CUTOVER_CORE_BIN);
    if (mode == "l4_transport" || mode == "all") run_l4_transport_unit_tests();
    if (mode == "t1" || mode == "all") run_t1_loopback();
    if (mode == "t2" || mode == "all") run_t2_live_swap_and_held_preservation(self_exe);
    if (mode == "t3" || mode == "all") run_t3_wall_and_broker_parity(self_exe);
    if (mode == "t4" || mode == "all") run_t4_boot_fallback();
    if (mode == "packaging_and_swap" || mode == "all") run_packaging_and_swap_e2e_test(self_exe);
    return 0;
}
