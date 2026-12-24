#include "server/one_home.h"

#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>

#include "server/config_repo.h"
#include "server/home.h"
#include "server/server.h"

extern char** environ;

namespace nexus::server {

namespace {

// git run as the person who runs this command, with their environment (their keys and git login): cloning the AI's
// own repository is theirs to do, as by hand. The exit, and false when it cannot start.
bool runPersonGit(const std::vector<std::string>& args, const std::string& cwd, int* code) {
    std::vector<char*> argv;
    std::vector<std::string> all{"git", "-C", cwd};
    all.insert(all.end(), args.begin(), args.end());
    for (std::string& a : all) argv.push_back(a.data());
    argv.push_back(nullptr);
    pid_t pid = -1;
    const int e = posix_spawnp(&pid, "git", nullptr, nullptr, argv.data(), environ);
    if (e != 0) return false;
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    *code = WIFEXITED(status) ? WEXITSTATUS(status) : 128;
    return true;
}

bool writeWorking(const std::string& path, const std::string& text, std::string* why) {
    const std::string tmp = path + ".home-tmp";
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        *why = "cannot write " + tmp + ": " + std::strerror(errno);
        return false;
    }
    const bool ok = ::write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size()) && ::fsync(fd) == 0;
    ::close(fd);
    if (!ok || ::rename(tmp.c_str(), path.c_str()) != 0) {
        *why = "cannot write " + path + ": " + std::strerror(errno);
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

int homeUsage() {
    std::fprintf(stderr,
        "usage: nexus-server home plan <ai> [--repo <url>] [--old <dir>]...   (a dry run: what make would do)\n"
        "       nexus-server home make <ai> [--repo <url>] [--old <dir>]...   (make the home, point ais.json at it)\n"
        "       nexus-server home moved <ai> <old home>                       (the AI has moved out of it)\n"
        "       nexus-server home show [<ai>]\n"
        "Nothing of an AI's is moved, copied or deleted. make and moved write ais.json; `nexus-server config reload`\n"
        "applies it. docs/one-home.md says how to move an AI in.\n");
    return 2;
}

} // namespace

int homeCommand(const Paths& paths, const std::vector<std::string>& args, const std::string& machine) {
    if (args.empty()) return homeUsage();
    const std::string& verb = args[0];
    ConfigRepo repo(paths.dir + "/nexus-config");
    auto fail = [](const std::string& why) {
        std::fprintf(stderr, "nexus-server: home: %s\n", why.c_str());
        return 1;
    };
    accounts::Registry registry;
    std::vector<std::string> errors;
    if (!repo.working(&registry, &errors)) {
        for (const std::string& e : errors) std::fprintf(stderr, "nexus-server: home: %s\n", e.c_str());
        return fail("the accounts and AIs do not read (above); `nexus-server config check` says more");
    }
    auto done = [](const std::string& own) { return readSmallFile(own + "/" + kOldHomesDone); };
    if (verb == "show" && args.size() <= 2) {
        for (const std::string& l : showHomes(registry, paths.home, machine, args.size() == 2 ? args[1] : "", done)) {
            std::printf("%s\n", l.c_str());
        }
        return 0;
    }
    std::string pendingWhy;
    if ((verb == "make" || verb == "moved") && repo.pending(&pendingWhy)) {
        return fail("ais.json holds edits not yet applied, which this would write over: " + pendingWhy);
    }
    if (verb == "moved" && args.size() == 3) {
        std::string why;
        if (!dropOldHome(&registry, args[1], args[2], &why)) return fail(why);
        const std::vector<std::string> problems = accounts::problems(registry);
        if (!problems.empty()) return fail(problems.front());
        if (!writeWorking(repo.aisPath(), accounts::aisText(registry), &why)) return fail(why);
        std::printf("ais.json: %s no longer reads %s (nothing there was touched); `nexus-server config reload` "
                    "applies it\n", args[1].c_str(), args[2].c_str());
        return 0;
    }
    if ((verb != "plan" && verb != "make") || args.size() < 2) return homeUsage();
    std::string url;
    std::vector<std::string> olds;
    for (std::size_t i = 2; i < args.size(); ++i) {
        if (args[i] == "--repo" && i + 1 < args.size()) url = args[++i];
        else if (args[i] == "--old" && i + 1 < args.size()) olds.push_back(args[++i]);
        else return homeUsage();
    }
    const HomePlan plan = planHome(registry, paths.home, machine, args[1], url, olds, realHomeLook(paths.home));
    for (const std::string& r : plan.refusals) std::fprintf(stderr, "nexus-server: home: refused: %s\n", r.c_str());
    if (!plan.refusals.empty()) return 1;
    for (const std::string& s : plan.steps) {
        // The last step says what is never done; every other is done.
        if (s.rfind("nothing of ", 0) == 0) std::printf("%s\n", s.c_str());
        else std::printf("%s %s\n", verb == "plan" ? "would" : "will", s.c_str());
    }
    if (verb == "plan") {
        std::printf("OK a dry run: nothing was made or written; `nexus-server home make %s` does it\n", args[1].c_str());
        return 0;
    }
    auto makeDir = [&](const std::string& d) {
        if (::mkdir(d.c_str(), 0700) == 0) return 0;
        if (errno != EEXIST) return fail("cannot make " + d + ": " + std::strerror(errno));
        // A clone or another maker may have filled this slot since the plan.
        struct stat st {};
        if (::lstat(d.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) return 0;
        return fail(d + " is not a plain directory; check the layout and retry");
    };
    std::size_t next = 0;
    if (next < plan.makeDirs.size() && plan.makeDirs[next] == plan.root) {
        if (const int e = makeDir(plan.root); e != 0) return e;
        ++next;
    }
    if (!plan.clone.empty()) {
        int code = 0;
        // Into the home when it is there and empty (git clones into an empty directory), else making it.
        if (!runPersonGit({"clone", "--", plan.clone, plan.home}, plan.root, &code) || code != 0) {
            return fail("git clone " + plan.clone + " into " + plan.home + " failed (above); nothing else was done");
        }
        ::chmod(plan.home.c_str(), 0700);
    }
    for (; next < plan.makeDirs.size(); ++next) {
        if (const int e = makeDir(plan.makeDirs[next]); e != 0) return e;
    }
    if (::access((plan.home + "/.git/info").c_str(), F_OK) == 0 || ::access((plan.home + "/.git").c_str(), F_OK) == 0) {
        const std::string exclude = plan.home + "/.git/info/exclude";
        ::mkdir((plan.home + "/.git/info").c_str(), 0755);
        const std::string now = readSmallFile(exclude);
        if (now.find("\n" + plan.exclude + "\n") == std::string::npos && now.rfind(plan.exclude + "\n", 0) != 0) {
            std::ofstream out(exclude, std::ios::app);
            out << (now.empty() || now.back() == '\n' ? "" : "\n") << "# nexus: the projects you work on (docs/one-home.md)\n"
                << plan.exclude << "\n";
        }
    }
    std::string why;
    if (registry.ais != plan.after.ais && !writeWorking(repo.aisPath(), accounts::aisText(plan.after), &why)) return fail(why);
    std::printf("OK %s's home is %s; `nexus-server config reload` points it there (its next session starts in it)\n",
                args[1].c_str(), plan.home.c_str());
    return 0;
}

} // namespace nexus::server
