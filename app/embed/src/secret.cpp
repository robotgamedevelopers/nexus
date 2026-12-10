#include "secret.h"

#include <cerrno>
#include <cstring>
#include <string>

#include <dirent.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

namespace nexus::embed {

void secure_zero(void* p, std::size_t n) {
    volatile unsigned char* v = static_cast<volatile unsigned char*>(p);
    while (n--) *v++ = 0;
}

SecretBytes::SecretBytes(const std::uint8_t* p, std::size_t n) {
    if (n == 0) return;
    const long page = ::sysconf(_SC_PAGESIZE);
    const std::size_t ps = page > 0 ? static_cast<std::size_t>(page) : 4096u;
    mapped_ = (n + ps - 1) / ps * ps;
    void* m = ::mmap(nullptr, mapped_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (m == MAP_FAILED) {
        mapped_ = 0;
        return;
    }
    (void)::mlock(m, mapped_);
#if defined(MADV_DONTDUMP)
    (void)::madvise(m, mapped_, MADV_DONTDUMP);
#endif
    data_ = static_cast<std::uint8_t*>(m);
    std::memcpy(data_, p, n);
    size_ = n;
}

SecretBytes::~SecretBytes() { wipe(); }

SecretBytes::SecretBytes(SecretBytes&& o) noexcept : data_(o.data_), size_(o.size_), mapped_(o.mapped_) {
    o.data_ = nullptr;
    o.size_ = 0;
    o.mapped_ = 0;
}

SecretBytes& SecretBytes::operator=(SecretBytes&& o) noexcept {
    if (this != &o) {
        wipe();
        data_ = o.data_;
        size_ = o.size_;
        mapped_ = o.mapped_;
        o.data_ = nullptr;
        o.size_ = 0;
        o.mapped_ = 0;
    }
    return *this;
}

void SecretBytes::wipe() {
    if (data_) {
        secure_zero(data_, mapped_);
        (void)::munlock(data_, mapped_);
        (void)::munmap(data_, mapped_);
    }
    data_ = nullptr;
    size_ = 0;
    mapped_ = 0;
}

Status random_hex(std::size_t n, std::string& out) {
    std::string bytes(n, '\0');
    std::size_t off = 0;
    while (off < n) {
        const std::size_t chunk = n - off < 256 ? n - off : 256;
        if (::getentropy(bytes.data() + off, chunk) != 0) {
            return Status::failed("getentropy failed: errno " + std::to_string(errno));
        }
        off += chunk;
    }
    static const char* hex = "0123456789abcdef";
    out.clear();
    out.reserve(n * 2);
    for (const char c : bytes) {
        const auto u = static_cast<unsigned char>(c);
        out.push_back(hex[u >> 4]);
        out.push_back(hex[u & 15]);
    }
    secure_zero(bytes.data(), bytes.size());
    return Status::ok();
}

namespace {

std::string base64(std::string_view s) {
    static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    std::size_t i = 0;
    for (; i + 2 < s.size(); i += 3) {
        const unsigned v = (static_cast<unsigned char>(s[i]) << 16) | (static_cast<unsigned char>(s[i + 1]) << 8) |
                           static_cast<unsigned char>(s[i + 2]);
        out += t[(v >> 18) & 63];
        out += t[(v >> 12) & 63];
        out += t[(v >> 6) & 63];
        out += t[v & 63];
    }
    // The unpadded prefix is enough to find the secret inside longer base64 text.
    return out;
}

std::string hex_of(std::string_view s) {
    static const char* hex = "0123456789abcdef";
    std::string out;
    for (const char c : s) {
        const auto u = static_cast<unsigned char>(c);
        out.push_back(hex[u >> 4]);
        out.push_back(hex[u & 15]);
    }
    return out;
}

} // namespace

void Redactor::add(std::string_view secret) {
    if (secret.size() < 8) return; // too short to be a credential; would redact ordinary text
    needles_.emplace_back(secret);
    const std::string b = base64(secret);
    if (b.size() >= 12) needles_.push_back(b);
    needles_.push_back(hex_of(secret));
}

void Redactor::clear() {
    for (auto& n : needles_) secure_zero(n.data(), n.size());
    needles_.clear();
}

std::string Redactor::redact(std::string_view text) const {
    std::string out(text);
    for (const auto& n : needles_) {
        std::size_t pos = 0;
        while ((pos = out.find(n, pos)) != std::string::npos) {
            out.replace(pos, n.size(), "[redacted]");
            pos += 10;
        }
    }
    return out;
}

bool Redactor::contains_secret(std::string_view text) const {
    for (const auto& n : needles_) {
        if (text.find(n) != std::string_view::npos) return true;
    }
    return false;
}

Status make_private_dir(const std::string& path) {
    if (path.empty() || path[0] != '/') return Status::refused("not an absolute path: " + path);
    std::size_t pos = 1;
    while ((pos = path.find('/', pos)) != std::string::npos) {
        const std::string part = path.substr(0, pos);
        if (::mkdir(part.c_str(), 0700) != 0 && errno != EEXIST) {
            return Status::failed("mkdir " + part + ": errno " + std::to_string(errno));
        }
        ++pos;
    }
    if (::mkdir(path.c_str(), 0700) != 0 && errno != EEXIST) {
        return Status::failed("mkdir " + path + ": errno " + std::to_string(errno));
    }
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return Status::refused(path + " is not a directory");
    if (st.st_uid != ::getuid()) return Status::refused(path + " is not owned by this user");
    if ((st.st_mode & 0077u) != 0 && ::chmod(path.c_str(), 0700) != 0) {
        return Status::failed("chmod 0700 " + path + ": errno " + std::to_string(errno));
    }
    return Status::ok();
}

namespace {

void zero_file_at(int dir, const char* name) {
    const int fd = ::openat(dir, name, O_WRONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return;
    struct stat st{};
    if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size < (64 << 20)) {
        char zeros[4096] = {};
        off_t left = st.st_size;
        while (left > 0) {
            const std::size_t n = left < static_cast<off_t>(sizeof zeros) ? static_cast<std::size_t>(left) : sizeof zeros;
            const ssize_t w = ::write(fd, zeros, n);
            if (w <= 0) break;
            left -= w;
        }
        (void)::fsync(fd);
    }
    ::close(fd);
}

Status wipe_at(int dir) {
    DIR* d = ::fdopendir(dir);
    if (!d) {
        ::close(dir);
        return Status::failed("fdopendir: errno " + std::to_string(errno));
    }
    Status result = Status::ok();
    std::vector<std::string> names;
    while (dirent* e = ::readdir(d)) {
        if (std::strcmp(e->d_name, ".") == 0 || std::strcmp(e->d_name, "..") == 0) continue;
        names.emplace_back(e->d_name);
    }
    const int fd = ::dirfd(d);
    for (const auto& name : names) {
        struct stat st{};
        if (::fstatat(fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            const int sub = ::openat(fd, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (sub >= 0) {
                Status s = wipe_at(sub);
                if (!s.is_ok()) result = s;
            }
            if (::unlinkat(fd, name.c_str(), AT_REMOVEDIR) != 0) {
                result = Status::failed("rmdir " + name + ": errno " + std::to_string(errno));
            }
        } else {
            if (S_ISREG(st.st_mode)) zero_file_at(fd, name.c_str());
            if (::unlinkat(fd, name.c_str(), 0) != 0) {
                result = Status::failed("unlink " + name + ": errno " + std::to_string(errno));
            }
        }
    }
    ::closedir(d);
    return result;
}

} // namespace

Status wipe_tree(const std::string& path) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) return Status::ok();
        return Status::failed("open " + path + ": errno " + std::to_string(errno));
    }
    Status s = wipe_at(fd);
    if (::rmdir(path.c_str()) != 0 && errno != ENOENT) {
        return Status::failed("rmdir " + path + ": errno " + std::to_string(errno));
    }
    return s;
}

Status wipe_until_gone(const std::string& path, int passes) {
    Status last = Status::ok();
    for (int pass = 0; pass < passes; ++pass) {
        last = wipe_tree(path);
        struct stat st{};
        if (::lstat(path.c_str(), &st) != 0 && errno == ENOENT) return Status::ok();
        const timespec ts{0, 25 * 1000 * 1000};
        ::nanosleep(&ts, nullptr);
    }
    return last.is_ok() ? Status::failed(path + " still exists after " + std::to_string(passes) + " wipes") : last;
}

Status write_private_file(const std::string& dir, const std::string& relpath, const std::uint8_t* p, std::size_t n) {
    if (relpath.empty() || relpath[0] == '/' || relpath.find("..") != std::string::npos) {
        return Status::refused("bad relative path " + relpath);
    }
    const int root = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (root < 0) return Status::failed("open " + dir + ": errno " + std::to_string(errno));
    const int fd = ::openat(root, relpath.c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0600);
    ::close(root);
    if (fd < 0) return Status::failed("open " + relpath + ": errno " + std::to_string(errno));
    (void)::fchmod(fd, 0600);
    std::size_t off = 0;
    while (off < n) {
        const ssize_t w = ::write(fd, p + off, n - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            const int err = errno;
            ::close(fd);
            return Status::failed("write " + relpath + ": errno " + std::to_string(err));
        }
        off += static_cast<std::size_t>(w);
    }
    ::close(fd);
    return Status::ok();
}

} // namespace nexus::embed
