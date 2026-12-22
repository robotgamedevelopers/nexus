// Compiled C++ helper probe binary copied into pinned_helper_dir as `nova-cairn`,
// `nova-sprint`, and `nova-reserve` by `app_helper_bridge_functional_test` to prove
// real non-admin OS-walled helper execution (Linux Landlock+seccomp & macOS Seatbelt).
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#if !defined(_WIN32)
// Inside Linux Landlock + seccomp (`PR_SET_NO_NEW_PRIVS`), LSan's exit-time ptrace stop-the-world cannot attach.
extern "C" int __lsan_is_turned_off();
extern "C" int __lsan_is_turned_off() { return 1; }
#endif

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {

#if !defined(_WIN32)
std::vector<std::string> split_bar(const std::string& s) {
    std::vector<std::string> out;
    std::size_t pos = 0;
    while (pos <= s.size()) {
        const std::size_t bar = s.find('|', pos);
        if (bar == std::string::npos) {
            out.push_back(s.substr(pos));
            break;
        }
        out.push_back(s.substr(pos, bar - pos));
        pos = bar + 1;
    }
    return out;
}

bool can_open_readonly(const std::string& p) {
    const int fd = ::open(p.c_str(), O_RDONLY);
    if (fd >= 0) {
        ::close(fd);
        return true;
    }
    return false;
}

int tcp_ping_loopback(int port, std::string& out_reply) {
    const int s = ::socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<std::uint16_t>(port));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        const int err = errno;
        ::close(s);
        errno = err;
        return -2;
    }
    const char* msg = "PING\n";
    (void)::send(s, msg, 5, 0);
    char buf[128]{};
    const ssize_t n = ::recv(s, buf, sizeof(buf) - 1, 0);
    ::close(s);
    if (n > 0) {
        out_reply.assign(buf, static_cast<std::size_t>(n));
        while (!out_reply.empty() && (out_reply.back() == '\n' || out_reply.back() == '\r')) {
            out_reply.pop_back();
        }
        return 0;
    }
    return -3;
}

int parse_host_port(const char* env_val) {
    if (env_val == nullptr) return 0;
    const std::string s(env_val);
    const std::size_t col = s.rfind(':');
    if (col == std::string::npos) return 0;
    return std::atoi(s.c_str() + col + 1);
}
#endif

}  // namespace

int main(int argc, char** argv) {
#if defined(_WIN32)
    (void)argc;
    (void)argv;
    return 0;
#else
    const std::string prog = (argc > 0 && argv[0] != nullptr) ? fs::path(argv[0]).filename().string() : "";
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);

    for (const std::string& a : args) {
        if ((prog == "nova-cairn" || prog == "nova-reserve") && a == "--as") {
            std::fprintf(stderr, "PROBE_FAIL: unexpected --as passed to %s\n", prog.c_str());
            return 10;
        }
    }

    if (prog == "nova-cairn") {
        // Expects: append --store <dir> --session <id> --entry <id> --file -
        std::string store_dir;
        for (std::size_t i = 0; i + 1 < args.size(); ++i) {
            if (args[i] == "--store") store_dir = args[i + 1];
        }
        if (store_dir.empty()) {
            std::fprintf(stderr, "PROBE_FAIL: missing --store\n");
            return 11;
        }
        std::ostringstream ss;
        ss << std::cin.rdbuf();
        const auto parts = split_bar(ss.str());
        if (parts.size() != 4) {
            std::fprintf(stderr, "PROBE_FAIL: expected 4 stdin parts\n");
            return 12;
        }
        const std::string& note_body = parts[0];
        const std::string& bus_secret_file = parts[1];
        const std::string& vault_file = parts[2];
        const int blocked_port = std::atoi(parts[3].c_str());

        if (can_open_readonly(bus_secret_file)) {
            std::fprintf(stderr, "PROBE_FAIL: nova-cairn leaked ~/.config/nova-bus!\n");
            return 13;
        }
        if (can_open_readonly(vault_file)) {
            std::fprintf(stderr, "PROBE_FAIL: nova-cairn leaked <state>/vault!\n");
            return 14;
        }

        // Write and read back inside <seat_project_dir>/cairns
        std::error_code ec;
        fs::create_directories(store_dir, ec);
        const fs::path target = fs::path(store_dir) / "saved.txt";
        {
            std::ofstream ofs(target, std::ios::binary | std::ios::trunc);
            ofs << note_body;
        }
        std::ifstream ifs(target, std::ios::binary);
        std::string read_back((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        if (read_back != note_body) {
            std::fprintf(stderr, "PROBE_FAIL: could not write/read store_dir %s\n", store_dir.c_str());
            return 15;
        }

        // Network MUST be blocked (0 TCP egress ports for nova-cairn!)
        std::string dummy_reply;
        if (tcp_ping_loopback(blocked_port, dummy_reply) == 0) {
            std::fprintf(stderr, "PROBE_FAIL: nova-cairn unexpectedly connected over TCP!\n");
            return 16;
        }

        std::printf("CAIRN_PROBE_OK stored=%s net_blocked=1\n", read_back.c_str());
        return 0;
    }

    if (prog == "nova-sprint") {
        // Expects: take card-1 --note <bus_file>|<vault_file>|<unallowed_port> --as emma
        if (args.size() < 2 || args[args.size() - 2] != "--as" || args[args.size() - 1] != "emma") {
            std::fprintf(stderr, "PROBE_FAIL: nova-sprint missing trailing --as emma\n");
            return 20;
        }
        std::string note;
        for (std::size_t i = 0; i + 1 < args.size(); ++i) {
            if (args[i] == "--note") note = args[i + 1];
        }
        const auto parts = split_bar(note);
        if (parts.size() != 3) {
            std::fprintf(stderr, "PROBE_FAIL: nova-sprint bad --note\n");
            return 21;
        }
        if (can_open_readonly(parts[0]) || can_open_readonly(parts[1])) {
            std::fprintf(stderr, "PROBE_FAIL: nova-sprint leaked ~/.config/nova-bus or vault!\n");
            return 22;
        }
        const int unallowed_port = std::atoi(parts[2].c_str());
        std::string unallowed_reply;
        if (tcp_ping_loopback(unallowed_port, unallowed_reply) == 0) {
            std::fprintf(stderr, "PROBE_FAIL: nova-sprint connected to unallowed TCP port %d!\n", unallowed_port);
            return 23;
        }

        const int sprint_port = parse_host_port(std::getenv("NOVA_SPRINT_ADDR"));
        std::string reply;
        if (sprint_port <= 0 || tcp_ping_loopback(sprint_port, reply) != 0) {
            std::fprintf(stderr, "PROBE_FAIL: nova-sprint could not connect to allowed port %d\n", sprint_port);
            return 24;
        }
        const char* pg_pw = std::getenv("NOVA_PG_PASSWORD");
        const char* bus_pw = std::getenv("NOVA_BUS_PASSWORD");
        if (pg_pw == nullptr || pg_pw[0] == '\0' || bus_pw == nullptr || bus_pw[0] == '\0') {
            std::fprintf(stderr, "PROBE_FAIL: nova-sprint missing injected PG/BUS secrets\n");
            return 25;
        }
        std::printf("SPRINT_PROBE_OK tcp=%s pg=%s bus=%s\n", reply.c_str(), pg_pw, bus_pw);
        std::fprintf(stderr, "sprint_diag=%s\n", pg_pw);
        return 0;
    }

    if (prog == "nova-reserve") {
        // Expects: release <bus_file>--<vault_file> (encoded without spaces) -> use env/file in cwd!
        if (args.size() != 2 || args[0] != "release") {
            std::fprintf(stderr, "PROBE_FAIL: nova-reserve unexpected argv\n");
            return 30;
        }
        std::ifstream pfile(fs::current_path() / "reserve_probe_paths.txt");
        std::string line;
        std::getline(pfile, line);
        const auto parts = split_bar(line);
        if (parts.size() != 3) {
            std::fprintf(stderr, "PROBE_FAIL: nova-reserve missing reserve_probe_paths.txt\n");
            return 31;
        }
        if (can_open_readonly(parts[0]) || can_open_readonly(parts[1])) {
            std::fprintf(stderr, "PROBE_FAIL: nova-reserve leaked ~/.config/nova-bus or vault!\n");
            return 32;
        }
        const int unallowed_port = std::atoi(parts[2].c_str());
        std::string dummy_reply;
        if (tcp_ping_loopback(unallowed_port, dummy_reply) == 0) {
            std::fprintf(stderr, "PROBE_FAIL: nova-reserve connected to unallowed port!\n");
            return 33;
        }

        const int redis_port = parse_host_port(std::getenv("NOVA_BUS_REDIS"));
        std::string reply;
        if (redis_port <= 0 || tcp_ping_loopback(redis_port, reply) != 0) {
            std::fprintf(stderr, "PROBE_FAIL: nova-reserve could not connect to Redis port %d\n", redis_port);
            return 34;
        }
        const char* bus_pw = std::getenv("NOVA_BUS_PASSWORD");
        if (bus_pw == nullptr || bus_pw[0] == '\0') {
            std::fprintf(stderr, "PROBE_FAIL: nova-reserve missing NOVA_BUS_PASSWORD\n");
            return 35;
        }
        std::printf("RESERVE_PROBE_OK tcp=%s bus=%s\n", reply.c_str(), bus_pw);
        return 0;
    }

    std::fprintf(stderr, "PROBE_FAIL: unknown argv[0] %s\n", prog.c_str());
    return 99;
#endif
}
