// The broker host holds the server's broker HMAC key for its whole life: with it anyone mints a session token for any
// caller, --admin included. It must leave no core file when it crashes, and (Linux) no other non-root process may read
// its memory. This test starts the real nexus_broker_host, waits for its answer to a request (so its start has run),
// then, as its parent (which Yama ptrace_scope 1 would otherwise let in), tries /proc/<pid>/mem and reads the soft core
// limit from /proc/<pid>/limits: mem must be refused and the soft limit 0. Linux only; elsewhere it says SKIP.
#include "app/broker/policy.h"

#include <cstdio>
#include <string>
#include <vector>

#if defined(__linux__)
#include <cerrno>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

int main(int argc, char** argv) {
#if !defined(__linux__)
    (void)argc;
    (void)argv;
    std::printf("SKIP broker_dumpable_test: reads /proc/<pid>/mem (Linux only)\n");
    return 0;
#else
    if (argc < 2) {
        std::fprintf(stderr, "usage: broker_dumpable_test <nexus_broker_host>\n");
        return 2;
    }
    const std::string hmac = "SYNTH-SECRET-HMAC-0b5e8c1d2f3a4e5b6c7d8e9f0a1b2c3d";
    nexus::app::broker::CallerContext caller;
    caller.ai_name = "emma";
    caller.owner = "glenn";
    caller.workspace_org = "mas-bandwidth";
    caller.session_id = "dump-1";
    const std::string token = nexus::app::broker::mint_broker_session_token(hmac, caller);

    int to_child[2], from_child[2];
    if (::pipe(to_child) != 0 || ::pipe(from_child) != 0) return 2;
    const pid_t pid = ::fork();
    if (pid < 0) return 2;
    if (pid == 0) {
        ::dup2(to_child[0], 0);
        ::dup2(from_child[1], 1);
        ::close(to_child[0]); ::close(to_child[1]);
        ::close(from_child[0]); ::close(from_child[1]);
        std::vector<std::string> args = {argv[1], "--ai", "emma", "--owner", "glenn", "--org", "mas-bandwidth",
                                         "--session", "dump-1", "--stdio"};
        std::vector<char*> av;
        for (auto& a : args) av.push_back(a.data());
        av.push_back(nullptr);
        std::string e1 = "NEXUS_BROKER_HMAC_KEY=" + hmac, e2 = "NEXUS_BROKER_AUTH_TOKEN=" + token,
                    e3 = "PATH=/usr/bin:/bin";
        char* ev[] = {e1.data(), e2.data(), e3.data(), nullptr};
        ::execve(av[0], av.data(), ev);
        ::_exit(127);
    }
    ::close(to_child[0]);
    ::close(from_child[1]);
    const std::string req = R"({"jsonrpc":"2.0","id":1,"method":"initialize"})" "\n";
    if (::write(to_child[1], req.data(), req.size()) != static_cast<ssize_t>(req.size())) return 2;
    std::string reply;
    char buf[4096];
    while (reply.find('\n') == std::string::npos) {
        const ssize_t n = ::read(from_child[0], buf, sizeof buf);
        if (n <= 0) break;
        reply.append(buf, static_cast<std::size_t>(n));
    }
    int fails = 0;
    if (reply.find("\"result\"") == std::string::npos) {
        std::fprintf(stderr, "FAIL: broker host did not answer initialize: %s\n", reply.c_str());
        ++fails;
    }
    const std::string proc = "/proc/" + std::to_string(pid);
    const int mem_fd = ::open((proc + "/mem").c_str(), O_RDONLY | O_CLOEXEC);
    const int mem_errno = errno;
    if (mem_fd >= 0) {
        std::fprintf(stderr, "FAIL: %s/mem is open to the broker's parent: its memory (the HMAC key) is readable\n",
                     proc.c_str());
        ++fails;
        ::close(mem_fd);
    } else {
        std::printf("%s/mem refused (errno %d)\n", proc.c_str(), mem_errno);
    }
    std::string limits;
    if (const int lfd = ::open((proc + "/limits").c_str(), O_RDONLY | O_CLOEXEC); lfd >= 0) {
        ssize_t n;
        while ((n = ::read(lfd, buf, sizeof buf)) > 0) limits.append(buf, static_cast<std::size_t>(n));
        ::close(lfd);
    }
    const std::size_t at = limits.find("Max core file size");
    const std::string line = at == std::string::npos ? std::string() : limits.substr(at, limits.find('\n', at) - at);
    std::printf("%s\n", line.c_str());
    // "Max core file size        <soft>  <hard>  bytes"
    std::string soft;
    if (!line.empty()) {
        std::size_t i = std::string("Max core file size").size();
        while (i < line.size() && line[i] == ' ') ++i;
        while (i < line.size() && line[i] != ' ') soft.push_back(line[i++]);
    }
    if (soft != "0") {
        std::fprintf(stderr, "FAIL: the broker's soft core limit is '%s', not 0\n", soft.c_str());
        ++fails;
    }
    ::close(to_child[1]);
    int st = 0;
    ::waitpid(pid, &st, 0);
    ::close(from_child[0]);
    if (fails != 0) return 1;
    std::printf("PASS broker_dumpable_test\n");
    return 0;
#endif
}
