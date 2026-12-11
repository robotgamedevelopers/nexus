#include "nova.h"
#include "capabilities.h"
#include "path_util.h"
#include "roots.h"
#include "wall.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <sys/wait.h>
#include <unistd.h>

namespace nexus::nova {
namespace {

bool isKeepEnvName(std::string_view name) {
    return name == "HOME" || name == "USER" || name == "LOGNAME" || name == "PATH" || name == "LANG" ||
           name == "LC_ALL" || name == "TMPDIR" || name == "SSH_AUTH_SOCK" || name == "TERM";
}

std::string joinColon(const std::vector<std::string>& items) {
    std::string out;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i > 0) {
            out.push_back(':');
        }
        out.append(items[i]);
    }
    return out;
}

bool splitKV(std::string_view kv, std::string_view& name, std::string_view& value) {
    const std::size_t eq = kv.find('=');
    if (eq == std::string_view::npos) {
        name = kv;
        value = {};
        return false;
    }
    name = kv.substr(0, eq);
    value = kv.substr(eq + 1);
    return true;
}

void writeAllFd(int fd, const void* data, std::size_t len) {
    const char* p = static_cast<const char*>(data);
    std::size_t sent = 0;
    while (sent < len) {
        const ssize_t n = ::write(fd, p + sent, len - sent);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return;
        }
        sent += static_cast<std::size_t>(n);
    }
}

void setCloexec(int fd) {
    const int flags = ::fcntl(fd, F_GETFD);
    if (flags >= 0) {
        ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
    }
}

}  // namespace

std::vector<std::string> commandEnv(const std::vector<std::string>& from, const std::vector<std::string>& extra) {
    std::string standIns;
    for (const auto& kv : from) {
        std::string_view name;
        std::string_view value;
        splitKV(kv, name, value);
        if (name == "NEXUS_NOVA_STAND_INS") {
            standIns.assign(value);
        }
    }
    std::vector<std::string> env;
    for (const auto& kv : from) {
        std::string_view name;
        std::string_view value;
        splitKV(kv, name, value);
        std::string entry = kv;
        if (name == "PATH" && !standIns.empty()) {
            std::vector<std::string> kept;
            for (const auto& d : splitPathList(value)) {
                if (d != standIns) {
                    kept.push_back(d);
                }
            }
            entry = "PATH=" + joinColon(kept);
        }
        if (isKeepEnvName(name) || startsWith(name, "NOVA_")) {
            env.push_back(std::move(entry));
        }
    }
    env.insert(env.end(), extra.begin(), extra.end());
    return env;
}

std::vector<std::string> sandboxEnv(const std::vector<std::string>& env) {
    std::vector<std::string> out;
    for (const auto& kv : env) {
        std::string_view name;
        std::string_view value;
        splitKV(kv, name, value);
        if (name != "SSH_AUTH_SOCK" && !startsWith(name, "NOVA_")) {
            out.push_back(kv);
        }
    }
    return out;
}

bool resolveProgram(const std::string& program, const std::string& self, const std::vector<std::string>& env,
                    std::string& outPath, std::string& errOut) {
    outPath.clear();
    errOut.clear();
    auto get = [&](std::string_view key) -> std::string {
        for (const auto& kv : env) {
            std::string_view k;
            std::string_view v;
            if (splitKV(kv, k, v) && k == key) {
                return std::string(v);
            }
        }
        return {};
    };
    std::vector<std::string> dirs;
    if (!self.empty()) {
        dirs.push_back(dirName(self));
    }
    if (const std::string home = get("HOME"); isAbs(home)) {
        dirs.push_back(joinPath(home, ".local/bin"));
    }
    const std::string standIns = get("NEXUS_NOVA_STAND_INS");
    for (const auto& d : splitPathList(get("PATH"))) {
        if (isAbs(d) && d != standIns) {
            dirs.push_back(d);
        }
    }
    for (const auto& d : dirs) {
        const std::string p = joinPath(d, program);
        if (executableFile(p)) {
            outPath = p;
            return true;
        }
    }
    errOut = "no " + program + " on this host (looked beside nexus-nova, in ~/.local/bin and on the PATH)";
    return false;
}

bool fleetAllowed(const Command& cmd, const std::vector<std::string>& context, std::string& errOut) {
    errOut.clear();
    bool admin = false;
    std::size_t start = 0;
    if (!context.empty() && context[0] == "--admin") {
        admin = true;
        start = 1;
    }
    const std::size_t rem = context.size() - start;
    if (rem == 0) {
        // ok
    } else if (rem == 2 && isAbs(context[start]) && baseName(context[start]) == "fleet-config" &&
               !context[start + 1].empty()) {
        // ok
    } else {
        errOut = "context: [--admin] [<fleet-config directory> <AI>]";
        return false;
    }
    if (cmd.readOnly || admin) {
        return true;
    }
    constexpr std::string_view kFleetCap = "fleet.run";
    if (rem == 2 && granted(dirName(context[start]), context[start + 1], std::string(kFleetCap))) {
        return true;
    }
    std::string grantsDir = "<server-dir>";
    std::string principal;
    if (rem == 2) {
        grantsDir = dirName(context[start]);
        principal = context[start + 1];
    }
    errOut = "only plays, show, check, rented and help, with their own arguments, run without the admin mark; this call " +
             refusal(grantsDir, principal, std::string(kFleetCap));
    return false;
}

int execRunner(const std::string& path, const std::string& dir, const std::vector<std::string>& args,
               const std::vector<std::string>& env, const OutputSink& out, std::string& errOut) {
    errOut.clear();
    int outPipe[2] = {-1, -1};
    int errPipe[2] = {-1, -1};
    if (::pipe(outPipe) != 0) {
        errOut = std::strerror(errno);
        return -1;
    }
    if (::pipe(errPipe) != 0) {
        errOut = std::strerror(errno);
        ::close(outPipe[0]);
        ::close(outPipe[1]);
        return -1;
    }
    setCloexec(errPipe[0]);
    setCloexec(errPipe[1]);

    std::string arg0 = baseName(path);
    std::vector<char*> argv;
    argv.reserve(args.size() + 2);
    argv.push_back(const_cast<char*>(arg0.c_str()));
    for (const auto& a : args) {
        argv.push_back(const_cast<char*>(a.c_str()));
    }
    argv.push_back(nullptr);

    std::vector<char*> envp;
    envp.reserve(env.size() + 1);
    for (const auto& e : env) {
        envp.push_back(const_cast<char*>(e.c_str()));
    }
    envp.push_back(nullptr);

    const pid_t pid = ::fork();
    if (pid < 0) {
        errOut = std::strerror(errno);
        ::close(outPipe[0]);
        ::close(outPipe[1]);
        ::close(errPipe[0]);
        ::close(errPipe[1]);
        return -1;
    }
    if (pid == 0) {
        ::close(outPipe[0]);
        ::close(errPipe[0]);
        const int devnull = ::open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            ::dup2(devnull, STDIN_FILENO);
            if (devnull > 2) {
                ::close(devnull);
            }
        }
        ::dup2(outPipe[1], STDOUT_FILENO);
        ::dup2(outPipe[1], STDERR_FILENO);
        if (outPipe[1] > 2) {
            ::close(outPipe[1]);
        }
        if (!dir.empty() && ::chdir(dir.c_str()) != 0) {
            const int e = errno;
            writeAllFd(errPipe[1], &e, sizeof(e));
            ::_exit(127);
        }
        ::execve(path.c_str(), argv.data(), envp.data());
        const int e = errno;
        writeAllFd(errPipe[1], &e, sizeof(e));
        ::_exit(127);
    }

    ::close(outPipe[1]);
    ::close(errPipe[1]);

    int childErrno = 0;
    std::size_t gotErr = 0;
    while (gotErr < sizeof(childErrno)) {
        const ssize_t n = ::read(errPipe[0], reinterpret_cast<char*>(&childErrno) + gotErr, sizeof(childErrno) - gotErr);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (n == 0) {
            break;
        }
        gotErr += static_cast<std::size_t>(n);
    }
    ::close(errPipe[0]);

    if (gotErr == sizeof(childErrno)) {
        ::close(outPipe[0]);
        int status = 0;
        while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
        errOut = std::strerror(childErrno);
        return -1;
    }

    char buf[4096];
    while (true) {
        const ssize_t n = ::read(outPipe[0], buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (n == 0) {
            break;
        }
        if (out) {
            out(std::string_view(buf, static_cast<std::size_t>(n)));
        }
    }
    ::close(outPipe[0]);

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            errOut = std::strerror(errno);
            return -1;
        }
    }
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    if (WIFSIGNALED(status)) {
        return 128 + WTERMSIG(status);
    }
    return 1;
}

int mcpCall(std::string_view tool, const std::vector<std::string>& context, std::string_view raw,
            const std::string& self, const std::vector<std::string>& env, const RunnerFn& run, const OutputSink& out) {
    auto refuse = [&](const std::string& msg) -> int {
        out("nexus-nova: " + std::string(tool) + ": " + msg + "\n");
        return 2;
    };

    Command cmd;
    std::string err;
    if (!buildToolCommand(tool, raw, cmd, err)) {
        return refuse(err);
    }

    std::string path;
    if (tool == "sandbox") {
        if (context.size() != 1 || !isAbs(context[0])) {
            return refuse("this server has no packaged nexus-sandbox");
        }
        path = context[0];
        if (!wallHolds(cmd.reads, cmd.writes, env, diskRealpath, err)) {
            return refuse(err);
        }
        cmd.args = withDenies(resolvedGrants(cmd.args, diskRealpath), env);
        const auto wEnv = wallEnv(env);
        cmd.env.insert(cmd.env.end(), wEnv.begin(), wEnv.end());
        cmd.dir = grantedDir(cmd.args);
        if (const std::string why =
                argvRefusal(runArgv(cmd.args), runDir(cmd.dir), runDir(cmd.dir), homeOf(env), diskRealpath);
            !why.empty()) {
            return refuse(why);
        }
    } else if (tool == "fleet") {
        if (!fleetAllowed(cmd, context, err)) {
            return refuse(err);
        }
    } else if (!context.empty()) {
        return refuse("takes no context");
    }

    if (path.empty()) {
        if (!resolveProgram(cmd.program, self, env, path, err)) {
            return refuse(err);
        }
    }

    std::vector<std::string> cmdEnv = commandEnv(env, cmd.env);
    if (tool != "sandbox") {
        cmdEnv.emplace_back("TZ=UTC");
    }

    HintFilter hints(out);
    OutputSink sink = [&](std::string_view chunk) { hints.write(chunk); };

    if (tool == "sandbox") {
        cmdEnv = sandboxEnv(cmdEnv);
    }

    std::unique_ptr<StartedFilter> started;
    if (tool == "fleet" && readsRecord(cmd)) {
        std::string server;
        std::string ai;
        if (fleetServer(context, server, ai)) {
            std::string regPath;
            std::vector<std::string> regArgs;
            std::vector<std::string> regEnv;
            if (!withRegistry(server, ai, self, path, cmd.args, cmdEnv, regPath, regArgs, regEnv, err)) {
                hints.flush();
                return refuse(err);
            }
            path = std::move(regPath);
            cmd.args = std::move(regArgs);
            cmdEnv = std::move(regEnv);
            started = std::make_unique<StartedFilter>(sink);
            sink = [&](std::string_view chunk) { started->write(chunk); };
        }
    }

    std::string runErr;
    const int code = run(path, cmd.dir, cmd.args, cmdEnv, sink, runErr);
    if (started) {
        started->flush();
    }
    hints.flush();

    if (code < 0 || !runErr.empty()) {
        return refuse("could not run " + cmd.program + ": " + runErr);
    }
    return code;
}

}  // namespace nexus::nova
