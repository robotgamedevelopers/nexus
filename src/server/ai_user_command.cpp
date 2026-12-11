// `nexus-server ai-user` (server/ai_user.h, docs/ai-users.md): switch one AI to run as its own Unix user, or back.

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <spawn.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <functional>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "server/ai_launch.h"
#include "server/ai_user.h"
#include "server/config_repo.h"
#include "server/server.h"

extern char** environ;

namespace nexus::server {

namespace {

#if defined(__APPLE__)
constexpr bool kMacos = true;
#else
constexpr bool kMacos = false;
#endif

int usage() {
    std::fprintf(stderr,
        "usage: nexus-server ai-user plan <ai> <user> [--memory <dir>]   (a dry run: what switch would do)\n"
        "       nexus-server ai-user switch <ai> <user> [--memory <dir>] (run <ai>'s harness as the Unix user <user>)\n"
        "       nexus-server ai-user back <ai> [--plan] [--finish <user>] (run it as you again; --finish: a back that\n"
        "                                                                stopped half way)\n"
        "       nexus-server ai-user show [<ai>]                         (the user each AI runs as)\n"
        "       nexus-server ai-user sudoers [<user>...]                 (the sudo rule to install, as text)\n"
        "       nexus-server ai-user publish [--force]                   (this build, where the AI users run it from)\n"
        "docs/ai-users.md says what each step does and why.\n");
    return 2;
}

bool writeWorking(const std::string& path, const std::string& text, std::string* why) {
    const std::string tmp = path + ".ai-user-tmp";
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

// Run argv with this process's terminal; its exit. Every sudo here is `sudo -n`, which never asks for a password: the
// person runs `sudo -v` first (the command checks, and says so).
int run(const std::vector<std::string>& argv) {
    std::vector<std::string> args = argv;
    std::vector<char*> raw;
    for (std::string& a : args) raw.push_back(a.data());
    raw.push_back(nullptr);
    pid_t pid = -1;
    if (posix_spawnp(&pid, raw[0], nullptr, nullptr, raw.data(), environ) != 0) return 127;
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128;
}

// Run a folder walk: `in` written to its standard input, its standard output kept in *out, its standard error this
// process's. Every kRenewMs while it runs, renew() is asked; when it answers false (the AI's hold is gone) the walk is
// stopped (SIGTERM to sudo, which hands it on) and kStoppedUnheld returned.
constexpr int kStoppedUnheld = 250;
constexpr int kRenewMs = 30'000;
int runWalk(const std::vector<std::string>& argv, const std::string& in, std::string* out,
            const std::function<bool()>& renew) {
    int toChild[2] = {-1, -1}, fromChild[2] = {-1, -1};
    if (::pipe(toChild) != 0 || ::pipe(fromChild) != 0) return 127;
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_adddup2(&files, toChild[0], 0);
    posix_spawn_file_actions_adddup2(&files, fromChild[1], 1);
    for (int fd : {toChild[0], toChild[1], fromChild[0], fromChild[1]}) posix_spawn_file_actions_addclose(&files, fd);
    std::vector<std::string> args = argv;
    std::vector<char*> raw;
    for (std::string& a : args) raw.push_back(a.data());
    raw.push_back(nullptr);
    pid_t pid = -1;
    const int spawned = posix_spawnp(&pid, raw[0], &files, nullptr, raw.data(), environ);
    posix_spawn_file_actions_destroy(&files);
    ::close(toChild[0]);
    ::close(fromChild[1]);
    if (spawned != 0) {
        ::close(toChild[1]);
        ::close(fromChild[0]);
        return 127;
    }
    std::size_t at = 0;
    while (at < in.size()) {
        const ssize_t n = ::write(toChild[1], in.data() + at, in.size() - at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        at += static_cast<std::size_t>(n);
    }
    ::close(toChild[1]);
    bool stopped = false;
    auto nextRenew = std::chrono::steady_clock::now() + std::chrono::milliseconds(kRenewMs);
    for (;;) {
        struct pollfd pf {fromChild[0], POLLIN, 0};
        const int r = ::poll(&pf, 1, 1000);
        if (r > 0) {
            char buf[65536];
            const ssize_t n = ::read(fromChild[0], buf, sizeof buf);
            if (n > 0) {
                out->append(buf, static_cast<std::size_t>(n));
                continue;
            }
            if (n == 0) break;
            if (errno != EINTR) break;
        }
        if (!stopped && std::chrono::steady_clock::now() >= nextRenew) {
            nextRenew = std::chrono::steady_clock::now() + std::chrono::milliseconds(kRenewMs);
            if (!renew()) {
                stopped = true;
                ::kill(pid, SIGTERM);
            }
        }
    }
    ::close(fromChild[0]);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (stopped) return kStoppedUnheld;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128;
}

// The ACLs give found, kept by folder for back: "folder <hex>" then that folder's "acl ..." lines.
std::string snapshotPath(const Paths& p, const std::string& ai) { return p.dir + "/ai-users/" + ai + "/acl-snapshot"; }

std::string hexOf(const std::string& s) {
    static const char* d = "0123456789abcdef";
    std::string out;
    for (unsigned char c : s) {
        out += d[c >> 4];
        out += d[c & 15];
    }
    return out;
}

// The snapshot's lines for `folder` (as give printed them), from the file's text.
std::string snapshotOf(const std::string& text, const std::string& folder) {
    std::string out;
    bool mine = false;
    std::size_t at = 0;
    while (at < text.size()) {
        const auto nl = text.find('\n', at);
        const std::string line = text.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
        at = nl == std::string::npos ? text.size() : nl + 1;
        if (line.rfind("folder ", 0) == 0) mine = line.substr(7) == hexOf(folder);
        else if (mine && line.rfind("acl ", 0) == 0) out += line + "\n";
    }
    return out;
}

std::string shown(const std::vector<std::string>& argv) {
    std::string out;
    for (const std::string& a : argv) {
        const bool plain = !a.empty() && a.find_first_of(" \t'\"$\\;&|<>()*?") == std::string::npos;
        out += (out.empty() ? "" : " ") + (plain ? a : "'" + a + "'");
    }
    return out;
}

bool inGroup(const std::string& user, const std::string& group) {
    const struct group* gr = ::getgrnam(group.c_str());
    const struct passwd* pw = ::getpwnam(user.c_str());
    if (gr == nullptr || pw == nullptr) return false;
    if (pw->pw_gid == gr->gr_gid) return true;
    for (char** m = gr->gr_mem; m != nullptr && *m != nullptr; ++m)
        if (user == *m) return true;
    return false;
}

// Whether user may pass through every directory above dir: by owner, by a group of its, or by others' x bit.
bool reachable(const std::string& dir, const std::string& user) {
    const struct passwd* pw = ::getpwnam(user.c_str());
    if (pw == nullptr) return false;
    std::vector<gid_t> groups(256);
    int n = static_cast<int>(groups.size());
#if defined(__APPLE__)
    if (::getgrouplist(user.c_str(), static_cast<int>(pw->pw_gid), reinterpret_cast<int*>(groups.data()), &n) < 0)
        n = 0;
#else
    if (::getgrouplist(user.c_str(), pw->pw_gid, groups.data(), &n) < 0) n = 0;
#endif
    groups.resize(static_cast<std::size_t>(std::max(n, 0)));
    std::filesystem::path at = std::filesystem::path(dir).parent_path();
    while (true) {
        struct stat st {};
        if (::stat(at.c_str(), &st) != 0) return false;
        const bool ok = (st.st_uid == pw->pw_uid && (st.st_mode & S_IXUSR)) ||
            (std::find(groups.begin(), groups.end(), st.st_gid) != groups.end() && (st.st_mode & S_IXGRP)) ||
            (st.st_mode & S_IXOTH);
        if (!ok) return false;
        if (at == at.root_path()) return true;
        at = at.parent_path();
    }
}

aiuser::SwitchLook realLook() {
    return aiuser::SwitchLook{
        [](const std::string& u) { return ::getpwnam(u.c_str()) != nullptr; },
        inGroup,
        [](const std::string& d) { std::error_code ec; return std::filesystem::is_directory(d, ec); },
        [](const std::string& d) { std::error_code ec; return std::filesystem::exists(std::filesystem::symlink_status(d, ec)); },
        reachable,
        [](const std::string& d) -> std::string {
            std::error_code ec;
            const auto dev = std::filesystem::status(d, ec);
            struct stat top {};
            if (::lstat(d.c_str(), &top) != 0) return {};
            for (auto it = std::filesystem::recursive_directory_iterator(
                     d, std::filesystem::directory_options::skip_permission_denied, ec);
                 !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
                struct stat st {};
                if (::lstat(it->path().c_str(), &st) != 0) continue;
                if (S_ISDIR(st.st_mode) && st.st_dev != top.st_dev) {
                    it.disable_recursion_pending();
                    continue;
                }
                if (S_ISREG(st.st_mode) && st.st_nlink > 1) return it->path().string();
            }
            (void)dev;
            return {};
        }};
}

// What holds the AI now, from the running server; none when no server runs (nothing of the AI runs then).
bool busyNow(const Paths& p, const std::string& ai, aiuser::Busy* busy, bool* serving) {
    std::string reply, why;
    *serving = askControl(p, "ai-user busy " + ai, &reply, &why);
    if (!*serving) return ::access(p.socket.c_str(), F_OK) != 0;   // a socket that does not answer: unknown
    std::size_t at = 0;
    while (at < reply.size()) {
        const auto nl = reply.find('\n', at);
        const std::string line = reply.substr(at, nl - at);
        at = nl == std::string::npos ? reply.size() : nl + 1;
        if (line == "signin") busy->signInWaiting = true;
        else if (line.rfind("work ", 0) == 0) busy->working.push_back(line.substr(5));
    }
    return true;
}

} // namespace

int aiUserCommand(const Paths& p, const std::vector<std::string>& args, const std::string& machine) {
    if (args.empty()) return usage();
    const std::string& verb = args[0];
    const std::string person = aiuser::personName();
    const std::string root = aiuser::runtimeRoot(person, kMacos);
    auto fail = [](const std::string& why) {
        std::fprintf(stderr, "nexus-server: ai-user: %s\n", why.c_str());
        return 1;
    };
    if (verb == "publish" && args.size() <= 2) {
        if (args.size() == 2 && args[1] != "--force") return usage();
        std::string why;
        std::vector<std::string> did;
        if (!aiuser::publish(root, aiuser::thisProgram(), {}, args.size() == 2, &why, &did)) return fail(why);
        for (const std::string& d : did) std::printf("published %s\n", d.c_str());
        std::printf("OK %s holds this build for the AI users; each AI's driver programs are published as it starts\n",
                    root.c_str());
        return 0;
    }
    ConfigRepo repo(p.dir + "/nexus-config");
    accounts::Registry registry;
    std::vector<std::string> errors;
    if (!repo.working(&registry, &errors)) {
        for (const std::string& e : errors) std::fprintf(stderr, "nexus-server: ai-user: %s\n", e.c_str());
        return fail("the accounts and AIs do not read (above); `nexus-server config check` says more");
    }
    if (verb == "show" && args.size() <= 2) {
        for (const accounts::AI& a : registry.ais) {
            if (args.size() == 2 && a.name != args[1]) continue;
            std::printf("%s\truns as %s%s\n", a.name.c_str(), a.unixUser.empty() ? person.c_str() : a.unixUser.c_str(),
                        a.unixUser.empty() ? " (the person who runs nexus)" : " (its own Unix user)");
        }
        return 0;
    }
    if (verb == "sudoers") {
        std::vector<std::string> users(args.begin() + 1, args.end());
        if (users.empty())
            for (const accounts::AI& a : registry.ais)
                if (!a.unixUser.empty()) users.push_back(a.unixUser);
        if (users.empty()) return fail("no AI runs as a user of its own yet: name the users, as `ai-user sudoers stella`");
        for (const std::string& u : users)
            if (!accounts::isUnixUser(u) || u == person) return fail("\"" + u + "\" is not an AI's Unix user name");
        std::fputs(aiuser::sudoersText(person, root, users).c_str(), stdout);
        return 0;
    }
    const bool back = verb == "back";
    if ((verb != "plan" && verb != "switch" && !back) || args.size() < 2) return usage();
    std::string user, memoryTo, finishUser;
    bool dry = verb == "plan";
    std::size_t i = 2;
    if (!back) {
        if (args.size() < 3) return usage();
        user = args[2];
        i = 3;
    }
    for (; i < args.size(); ++i) {
        if (!back && args[i] == "--memory" && i + 1 < args.size()) memoryTo = args[++i];
        else if (back && args[i] == "--plan") dry = true;
        else if (back && args[i] == "--finish" && i + 1 < args.size()) finishUser = args[++i];
        else return usage();
    }
    std::string pendingWhy;
    if (!dry && repo.pending(&pendingWhy)) {
        return fail("ais.json holds edits not yet applied, which this would write over: " + pendingWhy);
    }
    aiuser::Busy busy;
    bool serving = false;
    if (!busyNow(p, args[1], &busy, &serving)) {
        return fail("the server on " + p.socket + " does not answer, so whether " + args[1] + " is at work is not "
                    "known: start it (`nexus-server status`), then run this again");
    }
    aiuser::SwitchLook look = realLook();
    look.program = aiuser::thisProgram();
    const aiuser::SwitchPlan plan = back
        ? aiuser::planBack(registry, args[1], person, aiuser::personGroup(), p.home, machine, busy, look, kMacos,
                           finishUser)
        : aiuser::planSwitch(registry, args[1], user, person, p.home, machine, memoryTo, busy, look, kMacos);
    for (const std::string& r : plan.refusals) std::fprintf(stderr, "nexus-server: ai-user: refused: %s\n", r.c_str());
    if (!plan.refusals.empty()) return 1;
    for (const std::string& s : plan.steps) std::printf("%s %s\n", dry ? "would" : "will", s.c_str());
    for (const auto& c : plan.commands) std::printf("  %s\n", shown(c).c_str());
    if (dry) {
        std::printf("OK a dry run: nothing was changed; `nexus-server ai-user %s %s%s` does it\n", back ? "back" : "switch",
                    args[1].c_str(), back ? "" : (" " + user + (memoryTo.empty() ? "" : " --memory " + memoryTo)).c_str());
        return 0;
    }
    if (!back) {
        // The runtime first: a switch that cannot be launched is never written.
        std::string why;
        if (!aiuser::publish(root, aiuser::thisProgram(), {}, false, &why)) return fail(why);
    }
    // The stages in the plan's order (models/AIUser.tla): Hold, (back: EndUser), the folder walks, Apply, Release.
    // Once held, the AI is let go however this ends (the server lets it go by itself after Drivers::kAIHoldMs too).
    const std::string target = back ? person : user;
    bool held = false;
    auto release = [&] {
        if (!held) return;
        std::string reply, why;
        if (!askControl(p, "ai-user release " + args[1], &reply, &why)) {
            std::fprintf(stderr, "nexus-server: ai-user: %s could not be let go (%s): the server lets it go by itself "
                         "within 10 minutes\n", args[1].c_str(), why.c_str());
        }
        held = false;
    };
    auto stop = [&](const std::string& why) {
        release();
        return fail(why);
    };
    // What a stop leaves: before ais.json, nothing of it changed; back writes ais.json before its walks, so a back
    // stopped after it leaves the AI running as the person, with the folders not yet taken back still the user's under
    // the person's ACL, finished by `back --finish`.
    bool applied = false;
    const std::string again = back ? "nexus-server ai-user back " + args[1] + " --finish " + plan.user
                                   : "nexus-server ai-user switch " + args[1] + " " + plan.user;
    auto left = [&]() {
        return applied ? "ais.json says " + args[1] + " runs as " + person + " now; the folders not yet taken back "
                         "stay " + plan.user + "'s, with " + person + "'s ACL: once the cause is fixed, `" + again + "`"
                       : "ais.json is not changed, so " + args[1] + " still runs as " + (back ? plan.user : person) +
                         "; the steps are safe to run again: once the cause is fixed, `" + again + "`";
    };
    // Every sudo here is `sudo -n`: one that would ask for a password fails instead, so ask now, before anything.
    if (run({aiuser::kSudo, "-n", "/usr/bin/true"}) != 0) {
        return fail("sudo asks for a password here, and this runs sudo -n: run `sudo -v` first, then run this again "
                    "(nothing was changed)");
    }
    // The hold is renewed before each folder walk, every 30 s while one runs, and before ais.json is written: a hold
    // that ran out (the server let the AI go) stops the command there, with ais.json not changed (models/AIUser.tla
    // NoDriverDuringWalk, with the hold's expiry).
    auto renew = [&]() -> bool {
        if (!held) return !serving;
        std::string reply, why;
        return askControl(p, "ai-user renew " + args[1], &reply, &why) && reply.rfind("OK", 0) == 0;
    };
    const std::string lapsed = args[1] + "'s hold in the server ran out or was let go, so a driver of it may have "
                               "started: the command stopped before going on";
    // The ACLs give finds on the folders, kept for back, and back's own copy of them.
    std::string snapshot, kept;
    if (back) {
        std::ifstream in(snapshotPath(p, args[1]));
        std::ostringstream all;
        all << in.rdbuf();
        kept = all.str();
    }
    std::size_t ran = 0;
    for (const aiuser::SwitchPlan::Stage& stage : plan.stages) {
        std::string why, reply;
        using Kind = aiuser::SwitchPlan::Stage::Kind;
        if (stage.kind == Kind::Hold) {
            if (!serving) continue;   // no server runs: no driver of the AI runs, and none starts while this runs
            if (!askControl(p, "ai-user hold " + args[1], &reply, &why) || reply.rfind("OK", 0) != 0) {
                const std::string cause = why.empty() ? reply.substr(reply.rfind("ERROR ", 0) == 0 ? 6 : 0) : why;
                return fail(args[1] + " could not be held (" + cause + "): nothing was changed");
            }
            held = true;
            // Its drivers' ends end their trees; wait until nothing of it is left running.
            std::vector<std::string> left;
            for (int tries = 0; tries < 120; ++tries) {
                left.clear();
                if (!askControl(p, "ai-user left " + args[1], &reply, &why)) return stop(why + ": nothing was changed");
                std::size_t at = 0;
                while (at < reply.size()) {
                    const auto nl = reply.find('\n', at);
                    const std::string line = reply.substr(at, nl - at);
                    at = nl == std::string::npos ? reply.size() : nl + 1;
                    if (line.rfind("running ", 0) == 0) left.push_back(line.substr(8));
                }
                if (left.empty()) break;
                ::usleep(250 * 1000);
            }
            if (!left.empty()) {
                std::string all;
                for (const std::string& l : left) all += (all.empty() ? "" : ", ") + l;
                return stop(args[1] + "'s processes did not end within 30 s (" + all + "): nothing was changed");
            }
        } else if (stage.kind == Kind::EndUser) {
            bool none = false;
            for (int tries = 0; tries < 40 && !none; ++tries) {
                const int code = run(stage.argv);
                if (code != 0 && code != 1) {   // pkill: 1 is none to end
                    return stop("`" + shown(stage.argv) + "` failed (exit " + std::to_string(code) + "): " + left());
                }
                none = run({"/usr/bin/pgrep", "-u", plan.user}) == 1;
                if (!none) ::usleep(250 * 1000);
            }
            if (!none) return stop("processes of " + plan.user + " kept running after 10 s of ending them: " + left());
        } else if (stage.kind == Kind::Run) {
            if (!renew()) return stop(lapsed + "; " + left());
            const bool walk = stage.argv.size() > 5 && stage.argv[4] == aiuser::kTreeVerb;
            std::string out;
            const std::string folder = stage.argv.back();
            const int code = walk ? runWalk(stage.argv, stage.argv[5] == "take" ? snapshotOf(kept, folder) : "", &out,
                                            renew)
                                  : run(stage.argv);
            if (code == kStoppedUnheld) return stop(lapsed + "; " + left());
            if (walk && stage.argv[5] == "give" && !out.empty()) snapshot += "folder " + hexOf(folder) + "\n" + out;
            if (code != 0) {
                return stop("`" + shown(stage.argv) + "` failed (exit " + std::to_string(code) + ") after " +
                            std::to_string(ran) + " of " + std::to_string(plan.commands.size()) + " folder steps: " +
                            left());
            }
            ++ran;
        } else if (stage.kind == Kind::Apply) {
            if (!renew()) return stop(lapsed + "; " + left());
            // The ACLs the folders had before, for back to put back (the person's own file; never in the folders).
            if (!back) {
                std::error_code ec;
                std::filesystem::create_directories(std::filesystem::path(snapshotPath(p, args[1])).parent_path(), ec);
                if (!writeWorking(snapshotPath(p, args[1]), snapshot, &why)) return stop(why + ": " + left());
            }
            if (!writeWorking(repo.aisPath(), accounts::aisText(plan.after), &why)) return stop(why + ": " + left());
            applied = back;
            if (serving && (!askControl(p, "config reload", &reply, &why) || reply.size() < 3 ||
                            reply.compare(reply.size() - 3, 3, "OK\n") != 0)) {
                std::fputs(reply.c_str(), stderr);
                return stop("ais.json is written, and the server did not apply it (above): `nexus-server config "
                            "reload`, then start a turn of " + args[1]);
            }
        } else {
            release();
        }
    }
    if (!serving) {
        std::printf("OK ais.json says %s runs as %s; no server runs, so its next start applies it\n", args[1].c_str(),
                    target.c_str());
        return 0;
    }
    std::printf("OK %s runs as %s from its next turn; `nexus-server check-ais` shows it\n", args[1].c_str(),
                back ? person.c_str() : user.c_str());
    return 0;
}

} // namespace nexus::server
