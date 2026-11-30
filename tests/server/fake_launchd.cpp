// A stand-in for launchctl and plutil in handover_functional's launch-agent case (server/launch_agent.h). Its state
// directory is $NEXUS_FAKE_LAUNCHD (a test's own; this program is never installed):
//   fake_launchd -convert json -o - <file>   as plutil: prints <file> (the test writes the plist as JSON)
//   fake_launchd print gui/<uid>/<label>     as launchctl: exit 0 when <state>/loaded names <label>
//   fake_launchd kickstart [-k] gui/<uid>/<label>
//                                            as launchctl: appends the call to <state>/calls, then starts
//                                            `<state>/program serve --dir <state>/dir` (or, when <state>/job says
//                                            `supervise`, `<state>/program supervise --launchd --dir <state>/dir` with
//                                            XPC_SERVICE_NAME=<label>, as launchd sets for its job) in a session of its
//                                            own, its output to <dir>/server.log, and exits 0 without waiting, as
//                                            launchd does
// Anything else exits 64.

#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <iterator>
#include <spawn.h>
#include <sstream>
#include <string>
#include <unistd.h>
#include <vector>

extern char** environ;

namespace {

std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::string firstLine(const std::string& path) {
    std::string s = slurp(path);
    const std::size_t nl = s.find('\n');
    return nl == std::string::npos ? s : s.substr(0, nl);
}

} // namespace

int main(int argc, char** argv) {
    const char* stateEnv = std::getenv("NEXUS_FAKE_LAUNCHD");
    if (stateEnv == nullptr) {
        return 64;
    }
    const std::string state = stateEnv;
    std::vector<std::string> a(argv + 1, argv + argc);
    if (a.size() == 5 && a[0] == "-convert" && a[1] == "json" && a[2] == "-o" && a[3] == "-") {
        std::ifstream in(a[4], std::ios::binary);
        if (!in) {
            return 1;
        }
        std::fputs(slurp(a[4]).c_str(), stdout);
        return 0;
    }
    if (a.size() == 2 && a[0] == "print") {
        const std::string label = a[1].substr(a[1].rfind('/') + 1);
        std::istringstream loaded(slurp(state + "/loaded"));
        for (std::string line; std::getline(loaded, line);) {
            if (line == label) {
                return 0;
            }
        }
        return 113;   // launchctl's "Could not find service"
    }
    if ((a.size() == 3 && a[0] == "kickstart" && a[1] == "-k") || (a.size() == 2 && a[0] == "kickstart")) {
        {
            std::ofstream calls(state + "/calls", std::ios::app);
            calls << (a.size() == 3 ? "kickstart -k " : "kickstart ") << a.back() << "\n";
        }
        std::string program = firstLine(state + "/program");
        std::string dir = firstLine(state + "/dir");
        std::string log = dir + "/server.log";
        const bool supervise = firstLine(state + "/job") == "supervise";
        std::string serve = supervise ? "supervise" : "serve";
        std::string launchdFlag = "--launchd";
        std::string dirFlag = "--dir";
        const std::string label = a.back().substr(a.back().rfind('/') + 1);
        if (supervise) {
            ::setenv("XPC_SERVICE_NAME", label.c_str(), 1);
        }
        posix_spawn_file_actions_t files;
        posix_spawn_file_actions_init(&files);
        posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_addopen(&files, 1, log.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
        posix_spawn_file_actions_adddup2(&files, 1, 2);
        posix_spawnattr_t attr;
        posix_spawnattr_init(&attr);
        posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID);
        char* serveArgs[] = {program.data(), serve.data(), dirFlag.data(), dir.data(), nullptr};
        char* superviseArgs[] = {program.data(), serve.data(), launchdFlag.data(), dirFlag.data(), dir.data(), nullptr};
        char** args = supervise ? superviseArgs : serveArgs;
        pid_t pid = -1;
        const int rc = ::posix_spawn(&pid, program.c_str(), &files, &attr, args, environ);
        posix_spawn_file_actions_destroy(&files);
        posix_spawnattr_destroy(&attr);
        return rc == 0 ? 0 : 1;
    }
    return 64;
}
