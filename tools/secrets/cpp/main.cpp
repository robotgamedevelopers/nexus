#include "secrets_cli.h"

#include <cstdlib>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <cerrno>
#include <cstring>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace {

std::map<std::string, std::string> read_ambient_env() {
    std::map<std::string, std::string> env;
#if !defined(_WIN32)
    if (environ != nullptr) {
        for (char** p = environ; *p != nullptr; ++p) {
            std::string_view entry(*p);
            const std::size_t eq = entry.find('=');
            if (eq != std::string_view::npos && eq > 0) {
                env[std::string(entry.substr(0, eq))] = std::string(entry.substr(eq + 1));
            }
        }
    }
#endif
    return env;
}

nexus::tools::secrets::ExecOutcome posix_exec_runner(const nexus::tools::secrets::ExecInvocation& inv) {
    nexus::tools::secrets::ExecOutcome res;
    if (inv.argv.empty()) {
        res.exit_code = nexus::tools::secrets::kExitExecRefused;
        return res;
    }
#if !defined(_WIN32)
    std::vector<std::string> env_storage;
    env_storage.reserve(inv.child_env.size());
    for (const auto& kv : inv.child_env) {
        env_storage.push_back(kv.first + "=" + kv.second);
    }
    std::vector<char*> envp;
    envp.reserve(env_storage.size() + 1);
    for (auto& s : env_storage) envp.push_back(s.data());
    envp.push_back(nullptr);

    std::vector<std::string> arg_storage = inv.argv;
    std::vector<char*> argv_ptrs;
    argv_ptrs.reserve(arg_storage.size() + 1);
    for (auto& a : arg_storage) argv_ptrs.push_back(a.data());
    argv_ptrs.push_back(nullptr);

    const pid_t pid = ::fork();
    if (pid < 0) {
        res.exit_code = nexus::tools::secrets::kExitExecRefused;
        res.captured_stderr = std::string("fork failed: ") + std::strerror(errno);
        return res;
    }
    if (pid == 0) {
        if (!inv.cwd.empty() && ::chdir(inv.cwd.c_str()) != 0) {
            _exit(nexus::tools::secrets::kExitExecRefused);
        }
        environ = envp.data();
        ::execvp(argv_ptrs[0], argv_ptrs.data());
        _exit(nexus::tools::secrets::kExitExecRefused);
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            res.exit_code = nexus::tools::secrets::kExitExecRefused;
            return res;
        }
    }
    if (WIFEXITED(status)) {
        res.exit_code = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        res.exit_code = 128 + WTERMSIG(status);
    } else {
        res.exit_code = nexus::tools::secrets::kExitExecRefused;
    }
#else
    res.exit_code = nexus::tools::secrets::kExitExecRefused;
    res.captured_stderr = "exec not supported on this platform";
#endif
    return res;
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args;
    args.reserve(static_cast<std::size_t>(argc > 1 ? argc - 1 : 0));
    for (int i = 1; i < argc; ++i) {
        args.emplace_back(argv[i]);
    }
    nexus::tools::secrets::CliContext ctx;
    ctx.in = &std::cin;
    ctx.out = &std::cout;
    ctx.err = &std::cerr;
    ctx.env = read_ambient_env();
    ctx.exec_runner = posix_exec_runner;
    return nexus::tools::secrets::run_cli(args, ctx);
}
