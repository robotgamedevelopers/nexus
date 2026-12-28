#include "server/one_home.h"

#include <sys/stat.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "server/home.h"

namespace nexus::server {

namespace {

std::string trimmed(std::string p) {
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    return p;
}

bool under(const std::string& p, const std::string& top) {
    return p == top || (p.size() > top.size() && p.compare(0, top.size(), top) == 0 && p[top.size()] == '/');
}

} // namespace

std::string readSmallFile(const std::string& path) {
    std::string text;
    if (std::ifstream in{path}) {
        text.resize(64 * 1024);
        in.read(text.data(), static_cast<std::streamsize>(text.size()));
        text.resize(static_cast<std::size_t>(in.gcount()));
    }
    return text;
}

std::vector<std::string> oldHomesReadable(const std::string& home, const accounts::Registry* registry,
                                          const std::string& name, std::vector<std::string>* missing) {
    const accounts::AI* ai = registry != nullptr ? registry->aiNamed(name) : nullptr;
    if (ai == nullptr || ai->oldHomes.empty()) {
        return {};
    }
    const std::string own = aiHomeDir(home, registry, name);
    const std::string done = own.empty() ? std::string() : readSmallFile(own + "/" + kOldHomesDone);
    std::vector<std::string> out;
    for (const std::string& d : oldHomesGranted(ai->oldHomes, done)) {
        std::error_code ec;
        if (std::filesystem::is_directory(d, ec)) {
            out.push_back(d);
        } else if (missing != nullptr) {
            missing->push_back(d + " (" + (ec ? ec.message() : std::string("not a directory")) + ")");
        }
    }
    return out;
}

HomeLook realHomeLook(const std::string& home) {
    HomeLook look;
    look.exists = [](const std::string& p) {
        struct stat st {};
        return ::lstat(p.c_str(), &st) == 0;
    };
    look.isLink = [](const std::string& p) {
        struct stat st {};
        return ::lstat(p.c_str(), &st) == 0 && S_ISLNK(st.st_mode);
    };
    look.isDirectory = [](const std::string& p) {
        struct stat st {};
        return ::lstat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
    };
    look.isEmpty = [](const std::string& p) {
        std::error_code ec;
        return std::filesystem::is_directory(p, ec) && std::filesystem::is_empty(p, ec) && !ec;
    };
    look.isCheckout = [](const std::string& p) {
        struct stat st {};
        return ::stat((p + "/.git").c_str(), &st) == 0;
    };
    look.resolved = [](const std::string& p) {
        std::error_code ec;
        const std::filesystem::path r = std::filesystem::canonical(p, ec);
        return ec ? p : r.string();
    };
    look.onHomeVolume = [home](const std::string& p) {
        struct stat h {}, st {};
        if (::stat(home.c_str(), &h) != 0) return false;
        std::filesystem::path at = p;
        while (::stat(at.c_str(), &st) != 0) {
            if (!at.has_parent_path() || at.parent_path() == at) return false;
            at = at.parent_path();
        }
        return st.st_dev == h.st_dev;
    };
    return look;
}

HomePlan planHome(const accounts::Registry& before, const std::string& home, const std::string& machine,
                  const std::string& ai, const std::string& repo, const std::vector<std::string>& olds,
                  const HomeLook& look) {
    HomePlan p;
    p.ai = ai;
    p.after = before;
    p.clone = repo;
    accounts::AI* f = p.after.aiNamed(ai);
    if (f == nullptr) {
        p.refusals.push_back("ais.json has no AI \"" + ai + "\"; add it first (docs/accounts.md)");
        return p;
    }
    p.root = trimmed(aiHomeRoot(home, &before));
    p.home = aiHomeDir(home, &before, ai);
    if (const std::string why = homeRootRefusal(p.root, home); !why.empty()) {
        p.refusals.push_back("the home root " + why + "; set ais.json's \"home_root\" to a directory of its own, as "
                             "~/nexus");
        return p;
    }
    // A home where the harness's process can work without a privacy prompt: on HOME's own volume, in no folder macOS
    // guards (docs/one-home.md). The root's real path is the one judged: ~/nexus may not be a link onto /Volumes.
    const std::string realRoot = look.resolved(p.root);
    if (!look.onHomeVolume(realRoot)) {
        p.refusals.push_back("the home root " + p.root + (realRoot != p.root ? " (" + realRoot + ")" : std::string()) +
                             " is on another volume than " + home + ", where every harness working in it would need a "
                             "macOS privacy grant; give ais.json a \"home_root\" on this Mac's own disk, as " +
                             trimmed(home) + "/nexus");
    }
    for (const char* guarded : {"/Documents", "/Desktop", "/Downloads", "/Library"}) {
        if (under(realRoot, trimmed(home) + guarded)) {
            p.refusals.push_back("the home root " + p.root + " is in ~" + std::string(guarded) + ", a folder macOS "
                                 "guards with a privacy prompt; choose one outside it, as ~/nexus");
        }
    }
    const bool there = look.exists(p.home);
    if (there && !look.isDirectory(p.home)) {
        p.refusals.push_back(p.home + (look.isLink(p.home) ? " is a link" : " is not a directory") +
                             "; move it aside first");
        return p;
    }
    if (!repo.empty() && there && !look.isEmpty(p.home)) {
        p.refusals.push_back(p.home + " is there and is not empty, so " + repo + " cannot be cloned into it; leave "
                             "out --repo to keep what is there, or move it aside");
    }
    // Only the local instance moves. An old workspace outside the new home stays readable.
    accounts::Instance* here = nullptr;
    for (accounts::Instance& in : f->instances) {
        if (sameMachine(in.machine, machine)) {
            here = &in;
            break;
        }
    }
    std::vector<std::string> granted = f->oldHomes;
    auto grant = [&](const std::string& dir, const std::string& what) {
        const std::string d = trimmed(dir);
        if (d.empty()) return;
        if (d[0] != '/' || d == "/") {
            p.refusals.push_back("the old home " + dir + " is not an absolute directory other than /");
            return;
        }
        if (under(d, p.home) || under(p.home, d)) {
            if (what == "home") {
                p.refusals.push_back("the old home " + dir + " is " + (d == p.home ? "the home itself" : under(d, p.home)
                                     ? "inside the home" : "above the home") + "; name the folder the AI lived in before");
            }
            return;
        }
        if (std::find(granted.begin(), granted.end(), d) == granted.end()) {
            granted.push_back(d);
            p.steps.push_back("grant " + ai + " read, never write, of its old " + what + " " + d);
        }
    };
    // Repairing a populated home must not replace a working store with an empty directory.
    // An empty default created at first launch has nothing to carry over. Populated default memory
    // stays active, since the old-home grant cannot reach inside ~/.nexus.
    const bool inPlace = here != nullptr && (trimmed(here->dir) == p.home ||
                         (there && look.resolved(trimmed(here->dir)) == look.resolved(p.home)));
    const bool memory = before.memoryOn(ai);
    const std::string memoryDir = p.home + "/" + kHomeMemory;
    const std::string cairnsDir = p.home + "/" + kHomeCairns;
    const std::string priorMemory = aiMemoryDir(home, &before, ai);
    const bool keepMemory = memory && (f->memory.empty()
        ? look.exists(priorMemory) && (!look.isDirectory(priorMemory) || !look.isEmpty(priorMemory))
        : inPlace && trimmed(f->memory) != memoryDir);
    // The server uses the configured store directly. An old-home read grant cannot replace it.
    const bool keepCairns = !f->cairns.empty() && trimmed(f->cairns) != cairnsDir;
    if (keepMemory) p.steps.push_back("keep memory at " + priorMemory);
    if (keepCairns) p.steps.push_back("keep cairns at " + f->cairns);
    if (here != nullptr && !inPlace) grant(here->dir, "work directory");
    if (!keepMemory && !f->memory.empty()) grant(f->memory, "memory");
    for (const std::string& o : olds) grant(o, "home");
    if (!p.refusals.empty()) {
        return p;
    }
    if (!look.exists(p.root)) {
        p.makeDirs.push_back(p.root);
    }
    if (!there) {
        if (repo.empty()) p.makeDirs.push_back(p.home);
    }
    // An AI with memory off (docs/one-home.md, "No memory") gets no memory directory, here or in ais.json.
    auto ensure = [&](const std::string& d) {
        if (!there || !repo.empty() || !look.exists(d)) {
            p.makeDirs.push_back(d);
        } else if (!look.isDirectory(d)) {
            p.refusals.push_back(d + " is not a plain directory; move the file or link aside first");
        }
    };
    if (memory && !keepMemory) ensure(memoryDir);
    if (!keepCairns) ensure(cairnsDir);
    ensure(p.home + "/" + kHomeWork);
    if (!p.refusals.empty()) return p;
    p.exclude = std::string("/") + kHomeWork + "/";
    // Use the new home for this instance while retaining the active stores identified above.
    if (here != nullptr) {
        here->dir = p.home;
    } else {
        const std::string name = accounts::isName(machine) ? machine : std::string("here");
        f->instances.insert(f->instances.begin(), accounts::Instance{name, machine, p.home});
    }
    if (memory && !keepMemory) f->memory = memoryDir;
    if (!keepCairns) f->cairns = cairnsDir;
    f->oldHomes = granted;
    p.changes = accounts::changes(before, p.after);
    for (const std::string& e : accounts::problems(p.after)) {
        p.refusals.push_back(e);
    }
    std::vector<std::string> steps;
    for (const std::string& d : p.makeDirs) steps.push_back("make " + d + " (owner only)");
    if (!repo.empty()) {
        steps.insert(steps.begin() + (p.makeDirs.empty() || p.makeDirs.front() != p.root ? 0 : 1),
                     "clone " + repo + " into " + p.home + " (your own git and its login, as you run this)");
    }
    steps.push_back("keep " + p.home + "/" + kHomeWork + "/ out of " + ai + "'s repository (its .git/info/exclude, "
                    "when the home is a checkout)");
    steps.insert(steps.end(), p.steps.begin(), p.steps.end());
    for (const std::string& c : p.changes) steps.push_back("set in ais.json: " + c);
    steps.push_back("nothing of " + ai + "'s is moved, copied or deleted: its old homes stay as they are");
    p.steps = steps;
    return p;
}

bool dropOldHome(accounts::Registry* registry, const std::string& ai, const std::string& old, std::string* why) {
    accounts::AI* f = registry->aiNamed(ai);
    if (f == nullptr) {
        *why = "ais.json has no AI \"" + ai + "\"";
        return false;
    }
    const std::string d = trimmed(old);
    const auto at = std::find_if(f->oldHomes.begin(), f->oldHomes.end(),
                                 [&](const std::string& o) { return trimmed(o) == d; });
    if (at == f->oldHomes.end()) {
        *why = old + " is not one of " + ai + "'s old homes (`nexus-server home show " + ai + "` lists them)";
        return false;
    }
    f->oldHomes.erase(at);
    return true;
}

std::vector<std::string> showHomes(const accounts::Registry& registry, const std::string& home,
                                   const std::string& machine, const std::string& ai,
                                   const std::function<std::string(const std::string&)>& doneText) {
    std::vector<std::string> out;
    out.push_back("home root: " + aiHomeRoot(home, &registry) + (registry.homeRoot.empty() ? " (the default)" : ""));
    for (const accounts::AI& f : registry.ais) {
        if (!ai.empty() && f.name != ai) continue;
        const std::string own = aiHomeDir(home, &registry, f.name);
        out.push_back(f.name + ":");
        out.push_back("  home: " + own);
        std::string work;
        for (const accounts::Instance& in : f.instances) {
            if (sameMachine(in.machine, machine)) {
                work = in.dir;
                break;
            }
        }
        out.push_back("  work directory here: " + (work.empty() ? std::string("none on this machine") : work) +
                      (!work.empty() && trimmed(work) != own && !under(trimmed(work), own) ? " (not in its home)" : ""));
        out.push_back("  memory: " + (f.memory.empty() ? aiMemoryDir(home, nullptr, f.name) + " (nexus's own place)" :
                                     f.memory));
        out.push_back("  cairns: " + (f.cairns.empty() ? std::string("nexus's per-session store") : f.cairns));
        const std::vector<std::string> granted = oldHomesGranted(f.oldHomes, doneText(own));
        for (const std::string& o : f.oldHomes) {
            const bool still = std::find(granted.begin(), granted.end(), o) != granted.end();
            out.push_back("  old home: " + o + (still ? " (read only)" : " (done: the AI said so in " + own + "/" +
                          kOldHomesDone + "; `nexus-server home moved " + f.name + " " + o + "` takes it out)"));
        }
    }
    return out;
}

} // namespace nexus::server
