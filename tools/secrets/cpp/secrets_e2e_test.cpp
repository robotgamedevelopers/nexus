#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {

int g_checks = 0;
int g_fails = 0;

void check_impl(bool ok, const char* expr, int line) {
    ++g_checks;
    if (!ok) {
        ++g_fails;
        std::fprintf(stderr, "E2E CHECK FAILED at line %d: %s\n", line, expr);
    }
}

#define CHECK(expr) check_impl((expr), #expr, __LINE__)

struct ProcResult {
    int exit_code = -1;
    std::string out;
    std::string err;
};

ProcResult run_binary(const std::string& bin, const std::vector<std::string>& args,
                      const std::string& stdin_data = {}) {
    ProcResult res;
    int in_p[2] = {-1, -1};
    int out_p[2] = {-1, -1};
    int err_p[2] = {-1, -1};
    if (::pipe(in_p) != 0 || ::pipe(out_p) != 0 || ::pipe(err_p) != 0) {
        return res;
    }

    const pid_t pid = ::fork();
    if (pid < 0) return res;
    if (pid == 0) {
        (void)::dup2(in_p[0], STDIN_FILENO);
        (void)::dup2(out_p[1], STDOUT_FILENO);
        (void)::dup2(err_p[1], STDERR_FILENO);
        ::close(in_p[0]); ::close(in_p[1]);
        ::close(out_p[0]); ::close(out_p[1]);
        ::close(err_p[0]); ::close(err_p[1]);

        std::vector<std::string> storage;
        storage.push_back(bin);
        for (const auto& a : args) storage.push_back(a);
        std::vector<char*> argv;
        for (auto& s : storage) argv.push_back(s.data());
        argv.push_back(nullptr);
        ::execv(bin.c_str(), argv.data());
        _exit(127);
    }

    ::close(in_p[0]);
    ::close(out_p[1]);
    ::close(err_p[1]);

    // Write stdin
    std::size_t off = 0;
    while (off < stdin_data.size()) {
        const ssize_t n = ::write(in_p[1], stdin_data.data() + off, stdin_data.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        off += static_cast<std::size_t>(n);
    }
    ::close(in_p[1]);

    // Drain stdout and stderr concurrently with poll()
    int fds[2] = {out_p[0], err_p[0]};
    bool open[2] = {true, true};
    char buf[4096];
    while (open[0] || open[1]) {
        struct pollfd pfds[2]{};
        int nfds = 0;
        int map_idx[2] = {-1, -1};
        for (int i = 0; i < 2; ++i) {
            if (open[i]) {
                pfds[nfds].fd = fds[i];
                pfds[nfds].events = POLLIN;
                map_idx[nfds] = i;
                ++nfds;
            }
        }
        if (nfds == 0) break;
        const int pr = ::poll(pfds, static_cast<nfds_t>(nfds), 5000);
        if (pr <= 0) {
            if (pr < 0 && errno == EINTR) continue;
            break;
        }
        for (int k = 0; k < nfds; ++k) {
            if ((pfds[k].revents & (POLLIN | POLLHUP | POLLERR)) == 0) continue;
            const int which = map_idx[k];
            const ssize_t n = ::read(fds[which], buf, sizeof(buf));
            if (n > 0) {
                if (which == 0) res.out.append(buf, static_cast<std::size_t>(n));
                else res.err.append(buf, static_cast<std::size_t>(n));
            } else {
                ::close(fds[which]);
                open[which] = false;
            }
        }
    }
    if (open[0]) ::close(fds[0]);
    if (open[1]) ::close(fds[1]);

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (WIFEXITED(status)) res.exit_code = WEXITSTATUS(status);
    else if (WIFSIGNALED(status)) res.exit_code = 128 + WTERMSIG(status);
    return res;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: nexus_secrets_e2e_test <path-to-nexus-secrets>\n");
        return 2;
    }
    const std::string bin = argv[1];
    const fs::path root = fs::temp_directory_path() / ("nexus_secrets_e2e_" + std::to_string(::getpid()));
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    const std::string store_dir = (root / "store").string();

    const std::string secret_foo = "SUPER_SECRET_E2E_TOKEN_9876543210_XYZZY";

    // 1. Initialize store, add seat emma, and set FOO via the real binary
    {
        const ProcResult r1 = run_binary(bin, {"init", "--store", store_dir});
        CHECK(r1.exit_code == 0);
        const ProcResult r2 = run_binary(bin, {"seat", "add", "emma", "--store", store_dir, "--admin"});
        CHECK(r2.exit_code == 0);
        const ProcResult r3 = run_binary(bin, {"set", "FOO", "--store", store_dir, "--as", "emma"}, secret_foo + "\n");
        CHECK(r3.exit_code == 0);
        CHECK(r3.out.find(secret_foo) == std::string::npos);
        CHECK(r3.err.find(secret_foo) == std::string::npos);
    }

    // 2. End-to-end REAL secret redaction test:
    //    Invoke real nexus-secrets binary with mcp-call exec running:
    //      sh -c 'echo leaked=$FOO; echo err=$FOO >&2'
    //    Prove the plaintext secret NEVER appears in stdout OR stderr!
    {
        const std::string req =
            R"({"action":"exec","only":["FOO"],"command":["/bin/sh","-c","echo leaked=$FOO; echo err=$FOO >&2"]})";
        const ProcResult r = run_binary(bin, {"mcp-call", "--store", store_dir, "--as", "emma"}, req);
        CHECK(r.exit_code == 0);
        CHECK(r.out.find("\"ok\":true") != std::string::npos);
        CHECK(r.out.find(secret_foo) == std::string::npos);
        CHECK(r.err.find(secret_foo) == std::string::npos);
        CHECK(r.out.find("leaked=<FOO>") != std::string::npos);
        CHECK(r.out.find("err=<FOO>") != std::string::npos);
    }

    // 3. End-to-end timeout + process-group kill test
    {
        const auto t0 = std::chrono::steady_clock::now();
        const std::string req =
            R"({"action":"exec","only":["FOO"],"timeoutSeconds":1,"command":["/bin/sh","-c","sleep 30"]})";
        const ProcResult r = run_binary(bin, {"mcp-call", "--store", store_dir, "--as", "emma"}, req);
        const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - t0).count();
        CHECK(r.exit_code != 0);
        CHECK(elapsed <= 5);
        CHECK(r.out.find("stopped after 1 s (timeoutSeconds)") != std::string::npos);
        CHECK(r.out.find(secret_foo) == std::string::npos);
        CHECK(r.err.find(secret_foo) == std::string::npos);
    }

    fs::remove_all(root, ec);
    std::printf("nexus_secrets_e2e_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
