#include "vendor_update_posix.h"

#include <cerrno>
#include <cstring>
#include <filesystem>
#include <system_error>
#include <vector>

#if !defined(_WIN32)
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#endif

#if defined(__APPLE__)
#include <sys/attr.h>
#include <sys/clonefile.h>
#endif

namespace nexus::app::drivers::vendor_update {

#if defined(_WIN32)

namespace {
constexpr const char* kNotHere = "harness updates are not made on Windows";
}

bool copy_of(const std::string&, const std::string&, CopyHow, std::string* detail) {
    *detail = kNotHere;
    return false;
}

bool remove_tree(const std::string&) { return false; }

Ports posix_file_ports() {
    Ports p;
    p.chain = [](const std::string&) { return std::vector<Link>{}; };
    p.real = [](const std::string&) { return std::string(); };
    p.exists = [](const std::string&) { return false; };
    p.relink = [](const std::string&, const std::string&, std::string* detail) {
        *detail = kNotHere;
        return false;
    };
    p.keep = [](const std::string&, const std::string&, const std::string&, std::string*, std::string* detail) {
        *detail = kNotHere;
        return false;
    };
    p.restore = [](const std::string&, const std::string&, std::string* detail) {
        *detail = kNotHere;
        return false;
    };
    p.prune = [](const std::string&, const std::string&) {};
    p.entries = [](const std::string&) { return std::vector<std::string>{}; };
    return p;
}

#else

namespace {

std::string failed(const std::string& what, int err) { return what + ": " + std::strerror(err); }

std::string parent_of(const std::string& p) {
    const auto at = p.find_last_of('/');
    return at == std::string::npos ? std::string(".") : at == 0 ? std::string("/") : p.substr(0, at);
}

// The names in a directory, but `.` and `..`; false when it cannot be read.
bool names_in(const std::string& dir, std::vector<std::string>* out) {
    DIR* d = ::opendir(dir.c_str());
    if (d == nullptr) return false;
    while (const dirent* e = ::readdir(d)) {
        const std::string n = e->d_name;
        if (n != "." && n != "..") out->push_back(n);
    }
    ::closedir(d);
    return true;
}

bool read_link(const std::string& p, std::string* out) {
    std::vector<char> buf(256);
    for (;;) {
        const ssize_t n = ::readlink(p.c_str(), buf.data(), buf.size());
        if (n <= 0) return false;
        if (static_cast<std::size_t>(n) < buf.size()) {
            out->assign(buf.data(), static_cast<std::size_t>(n));
            return true;
        }
        if (buf.size() >= (std::size_t{1} << 20)) return false;
        buf.resize(buf.size() * 2);
    }
}

// fsync of a file or directory by its path (a link is not synced: its directory holds it).
bool sync_one(const std::string& p, std::string* detail) {
    int fd = -1;
    do fd = ::open(p.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        *detail = failed("cannot open " + p + " to sync it", errno);
        return false;
    }
    const bool ok = ::fsync(fd) == 0;
    const int err = errno;
    ::close(fd);
    if (!ok) *detail = failed("cannot sync " + p, err);
    return ok;
}

// Every file and directory under `p` synced, the directories after what they hold.
bool sync_tree(const std::string& p, std::string* detail) {
    struct stat st {};
    if (::lstat(p.c_str(), &st) != 0) {
        *detail = failed("cannot read " + p, errno);
        return false;
    }
    if (S_ISLNK(st.st_mode)) return true;
    if (S_ISDIR(st.st_mode)) {
        std::vector<std::string> names;
        if (!names_in(p, &names)) {
            *detail = failed("cannot list " + p, errno);
            return false;
        }
        for (const std::string& n : names) {
            if (!sync_tree(p + "/" + n, detail)) return false;
        }
    }
    return sync_one(p, detail);
}

// The directory a rename was made in, synced so the rename itself lasts. The rename is already made: a failure here
// is not one of the port's (what is on disk is either as before or as after).
void sync_dir_of(const std::string& p) {
    std::string ignored;
    (void)sync_one(parent_of(p), &ignored);
}

bool copy_bytes(const std::string& from, const std::string& to, mode_t mode, std::string* detail) {
    const int in = ::open(from.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (in < 0) {
        *detail = failed("cannot open " + from, errno);
        return false;
    }
    const int out = ::open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (out < 0) {
        *detail = failed("cannot make " + to, errno);
        ::close(in);
        return false;
    }
    bool ok = true;
    std::vector<char> buf(1 << 16);
    for (;;) {
        const ssize_t n = ::read(in, buf.data(), buf.size());
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            *detail = failed("cannot read " + from, errno);
            ok = false;
            break;
        }
        if (n == 0) break;
        ssize_t done = 0;
        while (done < n) {
            const ssize_t w = ::write(out, buf.data() + done, static_cast<std::size_t>(n - done));
            if (w < 0 && errno == EINTR) continue;
            if (w < 0) {
                *detail = failed("cannot write " + to, errno);
                ok = false;
                break;
            }
            done += w;
        }
        if (!ok) break;
    }
    if (ok && ::fchmod(out, mode & 0777) != 0) {
        *detail = failed("cannot set the mode of " + to, errno);
        ok = false;
    }
    if (ok && ::fsync(out) != 0) {
        *detail = failed("cannot sync " + to, errno);
        ok = false;
    }
    if (::close(out) != 0 && ok) {
        *detail = failed("cannot close " + to, errno);
        ok = false;
    }
    ::close(in);
    return ok;
}

// `from` copied to `to`, which does not exist. `links`: a file inside a directory is hard-linked where it can be.
bool copy_tree(const std::string& from, const std::string& to, bool links, bool top, std::string* detail) {
    struct stat st {};
    if (::lstat(from.c_str(), &st) != 0) {
        *detail = failed("cannot read " + from, errno);
        return false;
    }
    if (S_ISLNK(st.st_mode)) {
        std::string target;
        if (!read_link(from, &target)) {
            *detail = failed("cannot read the link " + from, errno);
            return false;
        }
        if (::symlink(target.c_str(), to.c_str()) != 0) {
            *detail = failed("cannot make the link " + to, errno);
            return false;
        }
        return true;
    }
    if (S_ISREG(st.st_mode)) {
        // A file kept on its own is updated in place by its updater (a hard link would change with it): copied.
        if (links && !top && ::link(from.c_str(), to.c_str()) == 0) return true;
        return copy_bytes(from, to, st.st_mode, detail);
    }
    if (S_ISDIR(st.st_mode)) {
        if (::mkdir(to.c_str(), 0700) != 0) {
            *detail = failed("cannot make " + to, errno);
            return false;
        }
        std::vector<std::string> names;
        if (!names_in(from, &names)) {
            *detail = failed("cannot list " + from, errno);
            return false;
        }
        for (const std::string& n : names) {
            if (!copy_tree(from + "/" + n, to + "/" + n, links, false, detail)) return false;
        }
        // Its own mode last, so a directory without write permission is still filled.
        if (::chmod(to.c_str(), st.st_mode & 0777) != 0) {
            *detail = failed("cannot set the mode of " + to, errno);
            return false;
        }
        return true;
    }
    *detail = from + " is not a file, a directory or a link";
    return false;
}

// Each symbolic link met resolving `path`, in order, as realpath meets them (v1.0.80's chainOf): the path is walked a
// component at a time; at a link, what is left of the path is put after the link's target and the walk begins again.
// It stops at a component that does not exist, and after 40 links (a loop; realpath's own bound is of that order).
std::vector<Link> chain_of(const std::string& path) {
    std::vector<Link> out;
    std::string current = path;
    if (current.empty()) return out;
    if (current[0] != '/') {
        char* cwd = ::getcwd(nullptr, 0);
        if (cwd == nullptr) return out;
        current = std::string(cwd) + "/" + current;
        std::free(cwd);
    }
    for (int hops = 0; hops < 40; ++hops) {
        std::vector<std::string> parts;
        for (std::size_t at = 0; at <= current.size();) {
            const std::size_t slash = current.find('/', at);
            const std::string p = current.substr(at, slash == std::string::npos ? std::string::npos : slash - at);
            if (!p.empty() && p != ".") parts.push_back(p);
            if (slash == std::string::npos) break;
            at = slash + 1;
        }
        std::string prefix;
        bool met = false;
        for (std::size_t i = 0; i < parts.size(); ++i) {
            if (parts[i] == "..") {
                // Every component before this one is a directory, not a link (the walk began again at each link).
                const auto at = prefix.find_last_of('/');
                prefix = at == std::string::npos ? std::string() : prefix.substr(0, at);
                continue;
            }
            prefix += "/" + parts[i];
            struct stat st {};
            if (::lstat(prefix.c_str(), &st) != 0) return out;
            if (!S_ISLNK(st.st_mode)) continue;
            std::string target;
            if (!read_link(prefix, &target)) return out;
            out.push_back(Link{prefix, target});
            std::string rest;
            for (std::size_t j = i + 1; j < parts.size(); ++j) rest += "/" + parts[j];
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

bool make_dirs(const std::string& dir, std::string* detail) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        *detail = "cannot make " + dir + ": " + ec.message();
        return false;
    }
    return true;
}

} // namespace

bool remove_tree(const std::string& path) {
    struct stat st {};
    if (::lstat(path.c_str(), &st) != 0) return errno == ENOENT;
    if (!S_ISDIR(st.st_mode)) return ::unlink(path.c_str()) == 0 || errno == ENOENT;
    if ((st.st_mode & S_IRWXU) != S_IRWXU) (void)::chmod(path.c_str(), (st.st_mode & 07777) | S_IRWXU);
    std::vector<std::string> names;
    bool ok = names_in(path, &names);
    for (const std::string& n : names) ok = remove_tree(path + "/" + n) && ok;
    return (::rmdir(path.c_str()) == 0 || errno == ENOENT) && ok;
}

bool copy_of(const std::string& from, const std::string& to, CopyHow how, std::string* detail) {
    // Never over something: what is there is not the copy's to remove when the copy fails.
    struct stat st {};
    if (::lstat(to.c_str(), &st) == 0) {
        *detail = failed("cannot copy " + from + " to " + to, EEXIST);
        return false;
    }
    bool made = false;
#if defined(__APPLE__)
    if (how == CopyHow::Best) {
        if (::clonefile(from.c_str(), to.c_str(), CLONE_NOFOLLOW) == 0) made = true;
        else (void)remove_tree(to);
    }
#endif
    if (!made && !copy_tree(from, to, how != CopyHow::Bytes, true, detail)) {
        (void)remove_tree(to);
        return false;
    }
    if (!sync_tree(to, detail)) {
        (void)remove_tree(to);
        return false;
    }
    return true;
}

Ports posix_file_ports() {
    Ports p;
    p.chain = chain_of;
    p.real = [](const std::string& path) {
        char* r = ::realpath(path.c_str(), nullptr);
        if (r == nullptr) return std::string();
        std::string out(r);
        std::free(r);
        return out;
    };
    p.exists = [](const std::string& path) {
        struct stat st {};
        return ::lstat(path.c_str(), &st) == 0;
    };
    // The new link is made whole under a temporary name and renamed over the old one: there is no moment with no
    // link. A temporary left by a stop is removed first.
    p.relink = [](const std::string& link, const std::string& target, std::string* detail) {
        const std::string tmp = link + std::string(kRelinkTemp);
        (void)::unlink(tmp.c_str());
        if (::symlink(target.c_str(), tmp.c_str()) != 0) {
            *detail = failed("cannot make the link " + tmp, errno);
            return false;
        }
        if (::rename(tmp.c_str(), link.c_str()) != 0) {
            *detail = failed("cannot point " + link + " at " + target, errno);
            (void)::unlink(tmp.c_str());
            return false;
        }
        sync_dir_of(link);
        return true;
    };
    // Written as `name` + kKeepTemp and renamed to `name` once whole and synced. A `name` there is whole (only a
    // rename makes one): kept already, at a step before, and left as it is (v1.0.80). A temporary there is a copy a
    // stop cut short: removed, never taken.
    p.keep = [](const std::string& what, const std::string& dir, const std::string& name, std::string* kept,
                std::string* detail) {
        if (name.empty() || name.find('/') != std::string::npos || name == "." || name == "..") {
            *detail = "not a name for a copy: " + name;
            return false;
        }
        if (!make_dirs(dir, detail)) return false;
        *kept = dir + "/" + name;
        struct stat st {};
        if (::lstat(kept->c_str(), &st) == 0) return true;
        const std::string tmp = *kept + std::string(kKeepTemp);
        if (!remove_tree(tmp)) {
            *detail = "cannot remove " + tmp;
            return false;
        }
        if (!copy_of(what, tmp, CopyHow::Best, detail)) return false;
        if (::rename(tmp.c_str(), kept->c_str()) != 0) {
            *detail = failed("cannot name the copy " + *kept, errno);
            (void)remove_tree(tmp);
            return false;
        }
        sync_dir_of(*kept);
        return true;
    };
    // Copied beside `at` (`at` + kBackTemp), synced, then renamed over it: a file is replaced in one rename; a
    // directory is put back only where none is or an empty one is (rename refuses one that holds anything, and nothing
    // of the person's is removed). The kept copy stays.
    p.restore = [](const std::string& kept, const std::string& at, std::string* detail) {
        const std::string tmp = at + std::string(kBackTemp);
        if (!remove_tree(tmp)) {
            *detail = "cannot remove " + tmp;
            return false;
        }
        if (!copy_of(kept, tmp, CopyHow::Best, detail)) return false;
        if (::rename(tmp.c_str(), at.c_str()) != 0) {
            *detail = failed("cannot put " + kept + " back at " + at, errno);
            (void)remove_tree(tmp);
            return false;
        }
        sync_dir_of(at);
        return true;
    };
    p.prune = [](const std::string& dir, const std::string& name) {
        std::vector<std::string> names;
        if (!names_in(dir, &names)) return;
        for (const std::string& n : names) {
            if (n != name) (void)remove_tree(dir + "/" + n);
        }
    };
    p.entries = [](const std::string& dir) {
        std::vector<std::string> names;
        (void)names_in(dir, &names);
        return names;
    };
    return p;
}

#endif

} // namespace nexus::app::drivers::vendor_update
