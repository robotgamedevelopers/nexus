// nexus embed, part B: the argv form of the wall, for callers that spawn the process themselves, and the exec
// helper that carries the Linux wall (embed_wall.h: wrap_argv, run_exec_helper).
#include "embed_wall.h"

#include "plan.h"
#include "spawn_internal.h"

#include <errno.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <climits>
#include <cstdlib>

namespace nexus::app::embed_wall {

namespace {

const char* netns_name(WallConfig::Netns n) {
    switch (n) {
        case WallConfig::Netns::prefer: return "prefer";
        case WallConfig::Netns::require: return "require";
        case WallConfig::Netns::off: return "off";
    }
    return "prefer";
}

std::atomic<pid_t> g_child{-1};

void forward(int sig) {
    const pid_t c = g_child.load();
    if (c > 0) {
        (void)::kill(-c, sig);  // the child leads its own session and group
        (void)::kill(c, sig);
    }
}

}  // namespace

Status wrap_argv(const WallConfig& cfg, const WallHost& host, const std::string& helper_path, const WrapRequest& in,
                 std::vector<std::string>& out_argv) {
    out_argv.clear();
    Status st = wall_available(host);
    if (!st.ok) return st;
    plan::Paths paths;
    std::string cwd;
    st = check_request(cfg, in.argv, in.env, in.cwd, paths, cwd);
    if (!st.ok) return st;
    for (int fd : in.keep_fds) {
        if (fd < 3 || fd >= 64) return Status::refused("bad_pass_fd", "kept descriptors are 3..63");
    }
    if (host.os == WallHost::Os::macos) {
        const std::vector<std::string> rest(in.argv.begin() + 1, in.argv.end());
        out_argv = plan::darwin_plan(paths, cfg.proxy_port, cfg.mcp_port, rest, cfg.harness == Harness::agy).argv;
        return Status::good();
    }
    if (host.os != WallHost::Os::linux_os) return Status::refused("wall_unavailable", "no OS wall on this platform");
    char real[PATH_MAX];
    if (helper_path.empty() || helper_path[0] != '/' || ::realpath(helper_path.c_str(), real) == nullptr ||
        ::access(real, X_OK) != 0) {
        return Status::refused("helper_missing", "the wall's exec helper " + helper_path +
                                                     " is not an executable absolute path (nexus-embed-wall-exec)");
    }
    if (plan::under(real, paths.session_dir)) {
        return Status::refused("helper_in_session", "the exec helper must not live in the session directory");
    }
    if (cfg.netns == WallConfig::Netns::require && !host.private_netns) {
        return Status::refused("netns_unavailable", "a private network namespace was required, but this host refuses "
                                                    "unprivileged user namespaces");
    }
    std::string keep;
    for (int fd : in.keep_fds) keep += (keep.empty() ? "" : ",") + std::to_string(fd);
    out_argv = {real,
                "--harness", harness_name(cfg.harness),
                "--binary", paths.binary,
                "--install", paths.install_dir,
                "--session", paths.session_dir,
                "--proxy-port", std::to_string(cfg.proxy_port),
                "--mcp-port", std::to_string(cfg.mcp_port),
                "--netns", netns_name(cfg.netns),
                "--keep-fds", keep.empty() ? "-" : keep,
                "--"};
    out_argv.insert(out_argv.end(), in.argv.begin(), in.argv.end());
    out_argv[out_argv.size() - in.argv.size()] = paths.binary;
    return Status::good();
}

int run_exec_helper(const WallConfig& cfg, const std::vector<std::string>& argv, const std::vector<std::string>& env,
                    const std::vector<int>& keep_fds, std::string& why) {
    const WallHost host = probe_wall();
    LaunchRequest req;
    req.argv = argv;
    req.env = env;
    char cwd[PATH_MAX];
    if (::getcwd(cwd, sizeof(cwd)) != nullptr) req.cwd = cwd;
    for (int fd : keep_fds) req.pass_fds.push_back({fd, fd});
    req.inherit_stdio = true;
    req.die_with_parent = true;
    WrappedSpawn s;
    const Status st = spawn_walled(cfg, host, req, s);
    if (!st.ok) {
        why = st.code + ": " + st.message;
        return 125;
    }
    for (int fd : keep_fds) ::close(fd);  // the child holds them now; ours would keep the token socket open
    g_child = static_cast<pid_t>(s.pid);
    struct sigaction sa{};
    sa.sa_handler = forward;
    sigemptyset(&sa.sa_mask);
    for (int sig : {SIGTERM, SIGINT, SIGHUP, SIGQUIT}) (void)::sigaction(sig, &sa, nullptr);
    int status = 0;
    while (::waitpid(static_cast<pid_t>(s.pid), &status, 0) < 0 && errno == EINTR) {
    }
    s.guard.reset();
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
}

}  // namespace nexus::app::embed_wall
