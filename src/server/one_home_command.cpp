#include "server/one_home.h"

#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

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

// Opens name under dir (a directory fd) without following a link at it: a directory when dir is true, else a regular
// file for reading. -1, with why, when it is a link, not that kind, not this user's, a file with a second hard link
// (O_NOFOLLOW stops a symbolic link only: a hard link the AI made to a file of this user's it cannot read would be
// read here and its bytes copied into the AI's exclude), or cannot be opened; -2 when it is not there.
int openOwn(int dir, const char* name, bool directory, const std::string& shown, std::string* why) {
    const int flags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | (directory ? O_DIRECTORY : 0);
    const int fd = ::openat(dir, name, flags);
    if (fd < 0) {
        if (errno == ENOENT) return -2;
        *why = shown + (errno == ELOOP || errno == ENOTDIR || errno == EMLINK
                            ? " is a link or not a " + std::string(directory ? "directory" : "file") + ": refused, not followed"
                            : ": " + std::string(std::strerror(errno)));
        return -1;
    }
    struct stat st {};
    const bool kind = ::fstat(fd, &st) == 0 && (directory ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode));
    if (!kind || st.st_uid != ::geteuid() || (!directory && st.st_nlink != 1)) {
        *why = shown + (!kind                         ? " is not a " + std::string(directory ? "directory" : "file") + ": refused"
                        : st.st_uid != ::geteuid()    ? std::string(" is not this user's: refused")
                                                      : " has " + std::to_string(st.st_nlink) +
                                                            " hard links (a link to another file): refused, not read");
        ::close(fd);
        return -1;
    }
    return fd;
}

} // namespace

bool addExcludeLine(const std::string& home, const std::string& line, std::string* why) {
    struct Fds {
        int home = -1, git = -1, info = -1, file = -1;
        ~Fds() {
            for (int fd : {home, git, info, file}) {
                if (fd >= 0) ::close(fd);
            }
        }
    } fd;
    // The home itself is opened without following a link at it either: a home that is a link (to a checkout
    // elsewhere) is refused, as each step below it is.
    fd.home = ::open(home.c_str(), O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
    if (fd.home < 0) {
        *why = errno == ELOOP || errno == ENOTDIR ? home + " is a link or not a directory: refused, not followed"
                                                  : "cannot open " + home + ": " + std::strerror(errno);
        return false;
    }
    fd.git = openOwn(fd.home, ".git", true, home + "/.git", why);
    if (fd.git == -2) return true;  // not a checkout: nothing to keep out
    if (fd.git < 0) return false;
    const std::string infoShown = home + "/.git/info", shown = infoShown + "/exclude";
    fd.info = openOwn(fd.git, "info", true, infoShown, why);
    if (fd.info == -2) {
        if (::mkdirat(fd.git, "info", 0755) != 0 && errno != EEXIST) {
            *why = "cannot make " + infoShown + ": " + std::strerror(errno);
            return false;
        }
        fd.info = openOwn(fd.git, "info", true, infoShown, why);
    }
    if (fd.info < 0) {
        if (fd.info == -2) *why = infoShown + " went away while it was made";
        return false;
    }
    std::string now;
    mode_t mode = 0644;
    fd.file = openOwn(fd.info, "exclude", false, shown, why);
    if (fd.file == -1) return false;
    if (fd.file >= 0) {
        struct stat st {};
        if (::fstat(fd.file, &st) != 0 || st.st_size > (1 << 20)) {
            *why = shown + " is over 1 MiB or cannot be read: left as it is";
            return false;
        }
        mode = st.st_mode & 0755;
        char buf[8192];
        for (;;) {
            const ssize_t n = ::read(fd.file, buf, sizeof buf);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) {
                *why = "cannot read " + shown + ": " + std::strerror(errno);
                return false;
            }
            if (n == 0) break;
            now.append(buf, static_cast<std::size_t>(n));
        }
    }
    if (now.find("\n" + line + "\n") != std::string::npos || now.rfind(line + "\n", 0) == 0) return true;
    const std::string text = now + (now.empty() || now.back() == '\n' ? "" : "\n") +
                             "# nexus: the projects you work on (docs/one-home.md)\n" + line + "\n";
    const std::string tmp = ".exclude.nexus-" + std::to_string(::getpid());
    ::unlinkat(fd.info, tmp.c_str(), 0);  // a stale one of ours, or a link planted at the name: removed, never followed
    const int out = ::openat(fd.info, tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (out < 0) {
        *why = "cannot write " + infoShown + "/" + tmp + ": " + std::strerror(errno);
        return false;
    }
    std::size_t done = 0;
    bool ok = true;
    while (ok && done < text.size()) {
        const ssize_t n = ::write(out, text.data() + done, text.size() - done);
        if (n < 0 && errno == EINTR) continue;
        ok = n > 0;
        if (ok) done += static_cast<std::size_t>(n);
    }
    ok = ok && ::fchmod(out, mode) == 0 && ::fsync(out) == 0;
    ::close(out);
    if (!ok || ::renameat(fd.info, tmp.c_str(), fd.info, "exclude") != 0) {
        *why = "cannot write " + shown + ": " + std::strerror(errno);
        ::unlinkat(fd.info, tmp.c_str(), 0);
        return false;
    }
    return true;
}

namespace {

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
        if (::mkdir(d.c_str(), 0700) != 0 && errno != EEXIST) {
            return fail("cannot make " + d + ": " + std::strerror(errno));
        }
        return 0;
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
    // A home that is a checkout keeps work/ out of the AI's repository. The AI can write its own .git, so a link there
    // is refused, never followed: said, and make goes on (the line is only a convenience).
    if (std::string why; !addExcludeLine(plan.home, plan.exclude, &why)) {
        std::fprintf(stderr, "nexus-server: home: %s not added to %s/.git/info/exclude: %s\n", plan.exclude.c_str(),
                     plan.home.c_str(), why.c_str());
    }
    std::string why;
    if (!writeWorking(repo.aisPath(), accounts::aisText(plan.after), &why)) return fail(why);
    std::printf("OK %s's home is %s; `nexus-server config reload` points it there (its next session starts in it)\n",
                args[1].c_str(), plan.home.c_str());
    return 0;
}

} // namespace nexus::server
