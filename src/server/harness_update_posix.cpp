// The real ports of a harness update (harness_update.h Ports, but the canary, which is the server's): the links a
// program resolves through, a copy kept to go back to (a clone where the filesystem has them, else hard links for a
// directory's files and a copy for a file), a link flipped back or a copy put back in one rename, and programs run
// with a deadline (runCommand).

#include <dirent.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#ifdef __APPLE__
#include <sys/clonefile.h>
#endif

#include "server/harness_update.h"

namespace nexus::server::harness {

namespace {

namespace fs = std::filesystem;

std::vector<std::string> parts(const std::string& path) {
    std::vector<std::string> out;
    std::size_t at = 0;
    while (at <= path.size()) {
        const std::size_t slash = path.find('/', at);
        const std::string p = path.substr(at, slash == std::string::npos ? std::string::npos : slash - at);
        if (!p.empty() && p != ".") out.push_back(p);
        if (slash == std::string::npos) break;
        at = slash + 1;
    }
    return out;
}

// Each symbolic link met resolving `path` (absolute), in order, as realpath would meet them.
std::vector<Link> chainOf(const std::string& path) {
    std::vector<Link> out;
    std::string current = path;
    for (int hops = 0; hops < 40; ++hops) {
        const std::vector<std::string> ps = parts(current);
        std::string prefix;
        bool met = false;
        for (std::size_t i = 0; i < ps.size(); ++i) {
            if (ps[i] == "..") {
                const auto at = prefix.find_last_of('/');
                prefix = at == std::string::npos ? std::string() : prefix.substr(0, at);
                continue;
            }
            prefix += "/" + ps[i];
            struct stat st{};
            if (::lstat(prefix.c_str(), &st) != 0) return out;
            if (!S_ISLNK(st.st_mode)) continue;
            char buf[PATH_MAX];
            const ssize_t n = ::readlink(prefix.c_str(), buf, sizeof buf - 1);
            if (n <= 0) return out;
            const std::string target(buf, static_cast<std::size_t>(n));
            out.push_back(Link{prefix, target});
            std::string rest;
            for (std::size_t j = i + 1; j < ps.size(); ++j) rest += "/" + ps[j];
            const auto at = prefix.find_last_of('/');
            const std::string dir = at == std::string::npos || at == 0 ? std::string() : prefix.substr(0, at);
            current = (target[0] == '/' ? target : dir + "/" + target) + rest;
            met = true;
            break;
        }
        if (!met) return out;
    }
    return out;
}

// A copy of the file or directory `from` at `to` (which does not exist): a clone where the filesystem makes one at no
// cost; else a directory's files hard-linked (an updater writes a new version beside the old one), and a file copied
// (one updated in place would change a hard link with it).
bool copyOf(const std::string& from, const std::string& to, std::string* why) {
#ifdef __APPLE__
    if (::clonefile(from.c_str(), to.c_str(), CLONE_NOFOLLOW) == 0) return true;
#endif
    std::error_code ec;
    if (fs::is_directory(fs::symlink_status(from, ec))) {
        fs::copy(from, to, fs::copy_options::recursive | fs::copy_options::create_hard_links |
                 fs::copy_options::copy_symlinks, ec);
        if (ec) {
            fs::remove_all(to, ec);
            std::error_code full;
            fs::copy(from, to, fs::copy_options::recursive | fs::copy_options::copy_symlinks, full);
            ec = full;
        }
    } else {
        fs::copy_file(from, to, ec);
        if (!ec) fs::permissions(to, fs::status(from).permissions(), ec);
    }
    if (ec) {
        *why = "cannot copy " + from + " to " + to + ": " + ec.message();
        return false;
    }
    return true;
}

} // namespace

Ports posixPorts() {
    Ports p;
    p.run = [](const Command& c, int seconds) { return runCommand(c, seconds); };
    p.chain = chainOf;
    p.real = [](const std::string& path) {
        char buf[PATH_MAX];
        return ::realpath(path.c_str(), buf) == nullptr ? std::string() : std::string(buf);
    };
    p.exists = [](const std::string& path) {
        struct stat st{};
        return ::lstat(path.c_str(), &st) == 0;
    };
    p.relink = [](const std::string& link, const std::string& target, std::string* why) {
        const std::string tmp = link + ".nexus-relink";
        ::unlink(tmp.c_str());
        if (::symlink(target.c_str(), tmp.c_str()) != 0 || ::rename(tmp.c_str(), link.c_str()) != 0) {
            *why = "cannot point " + link + " at " + target + ": " + std::strerror(errno);
            ::unlink(tmp.c_str());
            return false;
        }
        return true;
    };
    p.keep = [](const std::string& what, const std::string& dir, const std::string& name, std::string* kept,
                std::string* why) {
        std::error_code ec;
        fs::create_directories(dir, ec);
        if (ec) {
            *why = "cannot make " + dir + ": " + ec.message();
            return false;
        }
        *kept = dir + "/" + name;
        if (fs::exists(fs::symlink_status(*kept, ec))) return true;   // kept already, at an update before
        const std::string tmp = *kept + ".nexus-keep";
        fs::remove_all(tmp, ec);
        if (!copyOf(what, tmp, why)) return false;
        if (::rename(tmp.c_str(), kept->c_str()) != 0) {
            *why = "cannot name the copy " + *kept + ": " + std::strerror(errno);
            fs::remove_all(tmp, ec);
            return false;
        }
        return true;
    };
    p.restore = [](const std::string& kept, const std::string& at, std::string* why) {
        const std::string tmp = at + ".nexus-back";
        std::error_code ec;
        fs::remove_all(tmp, ec);
        if (!copyOf(kept, tmp, why)) return false;
        // A file is replaced in one rename; a directory is put back only where none is (rename refuses one that holds
        // anything, and nothing of the person's is removed).
        if (::rename(tmp.c_str(), at.c_str()) != 0) {
            *why = "cannot put " + kept + " back at " + at + ": " + std::strerror(errno);
            fs::remove_all(tmp, ec);
            return false;
        }
        return true;
    };
    p.prune = [](const std::string& dir, const std::string& name) {
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(dir, ec)) {
            if (e.path().filename() != name) fs::remove_all(e.path(), ec);
        }
    };
    p.entries = [](const std::string& dir) {
        std::vector<std::string> out;
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(dir, ec)) out.push_back(e.path().filename().string());
        return out;
    };
    return p;
}

std::string holdFile(const std::string& real, std::string* why) {
    const auto at = real.find_last_of('/');
    if (real.empty() || real[0] != '/' || at == std::string::npos) {
        *why = real + " is not a file's full path";
        return {};
    }
    // Beside the file, so on its filesystem; a dot name no harness runs. One left by a server that stopped mid-step is
    // replaced: it names a file no longer the one being held.
    const std::string hold = real.substr(0, at + 1) + ".nexus-held-" + real.substr(at + 1);
    ::unlink(hold.c_str());
    if (::link(real.c_str(), hold.c_str()) != 0) {
        *why = "cannot hold " + real + " as " + hold + ": " + std::strerror(errno);
        return {};
    }
    return hold;
}

void releaseHold(const std::string& hold) {
    if (!hold.empty()) ::unlink(hold.c_str());
}

} // namespace nexus::server::harness
