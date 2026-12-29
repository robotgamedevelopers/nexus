#include "homes_check.h"
#include "importer.h"

#include "../store/fs.h"

#if !defined(_WIN32)
#include <algorithm>
#include <array>
#include <cerrno>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <dirent.h>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <sys/stat.h>
#include <thread>
#include <tuple>
#include <unistd.h>
#include <utility>
#include <vector>
#endif

namespace nexus::app::migration {

#if defined(_WIN32)
Status check_homes(const std::string&, const std::string&, HomesCheckReport&) {
    return Status::Refused("check: not built for Windows");
}
#else

namespace {

struct Entry {
    mode_t kind = 0;
    std::int64_t size = 0;
    std::int64_t seconds = 0;
    std::int64_t nanos = 0;
    std::string target;
    bool operator==(const Entry& o) const {
        return std::tie(kind, size, seconds, nanos, target) == std::tie(o.kind, o.size, o.seconds, o.nanos, o.target);
    }
};

// What a directory has. A socket or a pipe is a program's, and is not carried.
bool listed(const std::string& path, std::map<std::string, Entry>& out, std::string& why) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    DIR* const dir = fd < 0 ? nullptr : ::fdopendir(fd);
    if (dir == nullptr) {
        why = std::strerror(errno);
        if (fd >= 0) ::close(fd);
        return false;
    }
    bool good = true;
    for (;;) {
        errno = 0;
        const struct dirent* const e = ::readdir(dir);
        if (e == nullptr) {
            good = errno == 0;
            break;
        }
        const std::string name = e->d_name;
        if (name == "." || name == "..") continue;
        struct stat st{};
        if (::fstatat(fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) {
            good = false;
            break;
        }
        Entry one;
        one.kind = st.st_mode & S_IFMT;
        if (S_ISREG(st.st_mode)) {
            one.size = st.st_size;
#if defined(__APPLE__)
            one.seconds = st.st_mtimespec.tv_sec;
            one.nanos = st.st_mtimespec.tv_nsec;
#else
            one.seconds = st.st_mtim.tv_sec;
            one.nanos = st.st_mtim.tv_nsec;
#endif
        } else if (S_ISLNK(st.st_mode)) {
            std::array<char, 4096> to;
            const ssize_t n = ::readlinkat(fd, name.c_str(), to.data(), to.size());
            if (n < 0) {
                good = false;
                break;
            }
            one.target.assign(to.data(), static_cast<std::size_t>(n));
        } else if (!S_ISDIR(st.st_mode)) {
            continue;
        }
        out.emplace(name, std::move(one));
    }
    if (!good) why = std::strerror(errno);
    ::closedir(dir);
    return good;
}

struct Pair {
    std::size_t tree;
    std::string v1, v2;
};

// The directories still to compare, each a job of its own: one conversation may have a hundred thousand.
class Work {
public:
    explicit Work(std::vector<Pair> first) : jobs_(first.begin(), first.end()), open_(first.size()), differs_(first.size()) {}

    void run() {
        for (;;) {
            Pair job;
            {
                std::unique_lock<std::mutex> hold(mutex_);
                more_.wait(hold, [this] { return !jobs_.empty() || open_ == 0; });
                if (jobs_.empty()) return;
                job = std::move(jobs_.back());
                jobs_.pop_back();
            }
            std::map<std::string, Entry> a, b;
            std::string why;
            const bool read = listed(job.v1, a, why) && listed(job.v2, b, why);
            std::uint64_t bytes = 0, other = 0;
            std::vector<Pair> below;
            for (const auto& [name, one] : a) {
                bytes += S_ISREG(one.kind) ? static_cast<std::uint64_t>(one.size) : 0;
                const auto at = b.find(name);
                if (at == b.end() || !(at->second == one)) {
                    ++other;
                } else if (S_ISDIR(one.kind)) {
                    below.push_back(Pair{job.tree, job.v1 + "/" + name, job.v2 + "/" + name});
                }
            }
            for (const auto& [name, one] : b) other += a.count(name) == 0;
            {
                const std::lock_guard<std::mutex> hold(mutex_);
                entries_ += a.size();
                bytes_ += bytes;
                differs_[job.tree] += other + (read ? 0 : 1);
                if (!read && why_.empty()) why_ = why;
                open_ += below.size();
                for (Pair& p : below) jobs_.push_back(std::move(p));
                --open_;
            }
            more_.notify_all();
        }
    }

    std::uint64_t entries_ = 0, bytes_ = 0;
    std::string why_;

private:
    std::deque<Pair> jobs_;
    std::size_t open_;

public:
    std::vector<std::uint64_t> differs_;

private:
    std::mutex mutex_;
    std::condition_variable more_;
};

}  // namespace

Status check_homes(const std::string& v1_dir, const std::string& v2_dir, HomesCheckReport& report) {
    report = HomesCheckReport{};
    if (v1_dir.empty() || v2_dir.empty()) return Status::Refused("check: --from and --to are required");
    const auto os = store::make_os_fs();
    const std::string list = v2_dir + "/" + kHomesToCheck;
    struct stat there{};
    if (::lstat(list.c_str(), &there) != 0 && errno == ENOENT) return Status::Ok();
    store::Bytes raw;
    if (const auto st = os->read_whole(list, raw); !st.is_ok()) return Status::IoError("check: " + list + ": " + st.message());
    const std::string text(raw.begin(), raw.end());
    std::vector<Pair> trees;
    std::vector<std::string> names;
    for (std::size_t at = 0; at < text.size();) {
        const std::size_t end = std::min(text.find('\n', at), text.size()), tab = text.find('\t', at);
        if (tab == std::string::npos || tab > end) return Status::Corrupt("check: " + list + " has a line this does not know");
        names.push_back(text.substr(at, tab - at));
        trees.push_back(Pair{trees.size(), v1_dir + "/" + names.back(), v2_dir + "/" + text.substr(tab + 1, end - tab - 1)});
        at = end + 1;
    }
    Work work(trees);
    std::vector<std::thread> hands;
    for (unsigned n = 0; n < 6; ++n) hands.emplace_back([&work] { work.run(); });
    for (std::thread& t : hands) t.join();
    report.trees = trees.size();
    report.entries = work.entries_;
    report.bytes = work.bytes_;
    std::string bad;
    std::size_t count = 0;
    for (std::size_t n = 0; n < names.size(); ++n) {
        if (work.differs_[n] == 0) continue;
        if (++count <= 5) bad += (bad.empty() ? "" : "; ") + names[n] + " (" + std::to_string(work.differs_[n]) + ")";
    }
    if (count != 0) {
        return Status::Refused("check: " + std::to_string(count) + " of " + std::to_string(names.size()) +
                                   " conversations are not in v2 as they are in v1: " + bad + (work.why_.empty() ? "" : "; " + work.why_),
                               "no AI starts before they are; go back to v1 and import again");
    }
    if (const auto st = os->remove(list); !st.is_ok()) return Status::IoError("check: " + list + ": " + st.message());
    if (const auto st = os->sync_dir(v2_dir); !st.is_ok()) return Status::IoError("check: " + v2_dir + ": " + st.message());
    return Status::Ok();
}

#endif

}  // namespace nexus::app::migration
