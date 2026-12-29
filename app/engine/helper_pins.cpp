#include "app/engine/helper_pins.h"

#include "nexus/vault/crypto.h"

#include <cerrno>
#include <cstdint>
#include <filesystem>
#include <string_view>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::engine {

namespace fs = std::filesystem;
using core::platform::Code;
using core::platform::Status;

namespace {

// The file a path names now: device, inode, size and the times of its last write and change, to the nanosecond.
std::string file_identity(const std::string& path) {
#if defined(_WIN32)
    (void)path;
    return {};
#else
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0) return {};
#if defined(__APPLE__)
    const struct timespec m = st.st_mtimespec, c = st.st_ctimespec;
#else
    const struct timespec m = st.st_mtim, c = st.st_ctim;
#endif
    std::string id;
    for (const long long v : {static_cast<long long>(st.st_dev), static_cast<long long>(st.st_ino),
                              static_cast<long long>(st.st_size), static_cast<long long>(m.tv_sec),
                              static_cast<long long>(m.tv_nsec), static_cast<long long>(c.tv_sec),
                              static_cast<long long>(c.tv_nsec)}) {
        id += std::to_string(v) + ".";
    }
    return id;
#endif
}

}  // namespace

Status hash_helper_file(const std::string& path, std::string& out_hex) {
    out_hex.clear();
#if defined(_WIN32)
    (void)path;
    return Status{Code::invalid, 0, "pinned helper refused: no helper runs on this platform"};
#else
    const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return Status{Code::os, errno, "pinned helper refused: cannot open the helper"};
    struct Closer {
        int fd;
        ~Closer() { ::close(fd); }
    } closer{fd};
    struct stat before{};
    if (::fstat(fd, &before) != 0 || !S_ISREG(before.st_mode) || before.st_size <= 0) {
        return Status{Code::invalid, 0, "pinned helper refused: the helper is not a regular file"};
    }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(before.st_size));
    std::size_t got = 0;
    while (got < bytes.size()) {
        const ssize_t n = ::read(fd, bytes.data() + got, bytes.size() - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return Status{Code::os, n < 0 ? errno : 0, "pinned helper refused: cannot read the helper"};
        got += static_cast<std::size_t>(n);
    }
    const auto digest = vault::crypto::sha256(bytes.data(), bytes.size());
    struct stat after{};
    struct stat named{};
    if (::fstat(fd, &after) != 0 || ::lstat(path.c_str(), &named) != 0 || named.st_dev != before.st_dev ||
        named.st_ino != before.st_ino || after.st_size != before.st_size || after.st_mtime != before.st_mtime ||
        after.st_ctime != before.st_ctime) {
        return Status{Code::invalid, 0, "pinned helper refused: the helper changed while it was read"};
    }
    static constexpr char kHex[] = "0123456789abcdef";
    for (const std::uint8_t b : digest) {
        out_hex.push_back(kHex[b >> 4]);
        out_hex.push_back(kHex[b & 0x0Fu]);
    }
    return Status{};
#endif
}

HelperPins::HelperPins(std::string trusted_dir)
    : pins_(std::async(std::launch::async,
                       [dir = std::move(trusted_dir)]() {
                           std::map<std::string, std::string> pins;
                           if (dir.empty()) return pins;
                           std::error_code ec;
                           for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
                               const std::string name = it->path().filename().string();
                               const std::string_view n = name;
                               if (n.substr(0, 5) != "nova-" && n.substr(0, 6) != "nexus-" && n != "gh") continue;
                               std::string hex;
                               if (hash_helper_file(it->path().string(), hex).ok()) pins.emplace(name, std::move(hex));
                           }
                           return pins;
                       })
                .share()) {}

Status HelperPins::verify(const std::string& path) const {
    const std::string name = fs::path(path).filename().string();
    const auto& pins = pins_.get();
    const auto it = pins.find(name);
    if (it == pins.end()) {
        return Status{Code::invalid, 0,
                      "pinned helper refused: " + name + " was not there when nexus started; restart nexus to take it"};
    }
    std::lock_guard<std::mutex> lock(mu_);
    const std::string file = file_identity(path);
    if (const auto was = checked_.find(path); was != checked_.end() && !file.empty() && was->second == file) return Status{};
    std::string now;
    if (Status st = hash_helper_file(path, now); !st.ok()) return st;
    if (now != it->second) {
        return Status{Code::invalid, 0,
                      "pinned helper refused: " + name + " has changed since nexus started; restart nexus to take it"};
    }
    if (file == file_identity(path)) checked_[path] = file;
    return Status{};
}

}  // namespace nexus::app::engine
