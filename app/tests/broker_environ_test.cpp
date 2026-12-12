// The broker host takes the server's broker HMAC key and its session token from its environment at start. unsetenv
// only drops environ's pointer: the bytes stay in the process's initial environment block, which /proc/<pid>/environ
// (and macOS KERN_PROCARGS2, ps -E) shows to any process of the same user for the broker's whole life. With the HMAC
// key, anyone who reads it mints a session token for any caller, --admin included. This test starts the real
// nexus_broker_host with synthetic values, waits until it has answered a request (so it has run its start), and reads
// its /proc/<pid>/environ: neither value may be there. Linux only (the file it reads); elsewhere it says SKIP.
#include "app/broker/policy.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#if defined(__linux__)
#include <cerrno>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

int main(int argc, char** argv) {
#if !defined(__linux__)
    (void)argc;
    (void)argv;
    std::printf("SKIP broker_environ_test: reads /proc/<pid>/environ (Linux only)\n");
    return 0;
#else
    if (argc < 2) {
        std::fprintf(stderr, "usage: broker_environ_test <nexus_broker_host>\n");
        return 2;
    }
    const std::string hmac = "SYNTH-SECRET-HMAC-7d1f0c2e9a4b55e3c6d8a1b2f3e4d5c6";
    nexus::app::broker::CallerContext caller;
    caller.ai_name = "emma";
    caller.owner = "glenn";
    caller.workspace_org = "mas-bandwidth";
    caller.session_id = "environ-1";
    const std::string token = nexus::app::broker::mint_broker_session_token(hmac, caller);
    const std::string env_hmac = "NEXUS_BROKER_HMAC_KEY=" + hmac;
    const std::string env_token = "NEXUS_BROKER_AUTH_TOKEN=" + token;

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
                                         "--session", "environ-1", "--stdio"};
        std::vector<char*> av;
        for (auto& a : args) av.push_back(a.data());
        av.push_back(nullptr);
        std::string e1 = env_hmac, e2 = env_token, e3 = "PATH=/usr/bin:/bin";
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
    std::string environ_bytes;
    {
        const std::string path = "/proc/" + std::to_string(pid) + "/environ";
        const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0 && (errno == EACCES || errno == EPERM)) {
            // A non-dumpable broker (PR_SET_DUMPABLE 0) shows its environ to root only: nothing for us to read.
            std::printf("%s is closed to this user (errno %d): the values are not readable\n", path.c_str(), errno);
        } else if (fd < 0) {
            std::fprintf(stderr, "FAIL: cannot open %s (errno %d)\n", path.c_str(), errno);
            ++fails;
        } else {
            ssize_t n;
            while ((n = ::read(fd, buf, sizeof buf)) > 0) environ_bytes.append(buf, static_cast<std::size_t>(n));
            ::close(fd);
        }
    }
    ::close(to_child[1]);  // EOF on stdin: the broker's loop ends
    int st = 0;
    ::waitpid(pid, &st, 0);
    ::close(from_child[0]);

    for (std::size_t i = 0; i < environ_bytes.size(); ++i) {
        if (environ_bytes[i] == '\0') environ_bytes[i] = '\n';
    }
    std::printf("broker /proc/<pid>/environ after start (NULs shown as newlines):\n%s\n", environ_bytes.c_str());
    if (environ_bytes.find(hmac) != std::string::npos) {
        std::fprintf(stderr, "FAIL: the broker HMAC key is still readable in /proc/<pid>/environ\n");
        ++fails;
    }
    if (environ_bytes.find(token) != std::string::npos) {
        std::fprintf(stderr, "FAIL: the broker session token is still readable in /proc/<pid>/environ\n");
        ++fails;
    }
    if (fails != 0) return 1;
    std::printf("PASS broker_environ_test\n");
    return 0;
#endif
}
