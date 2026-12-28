#include "app/engine/private_module.h"

#if !defined(_WIN32)
#include <cerrno>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/mman.h>
#endif
#endif

#include <cstdlib>
#include <vector>

namespace nexus::app::engine {

#if !defined(_WIN32)
namespace {

bool write_all_fd(int fd, const std::uint8_t* data, std::size_t size) {
    std::size_t done = 0;
    while (done < size) {
        const ssize_t put = ::write(fd, data + done, size - done);
        if (put < 0 && errno == EINTR) continue;
        if (put <= 0) return false;
        done += static_cast<std::size_t>(put);
    }
    return true;
}

// The private copy dlopen loads: its descriptor, the path to load it by, and (off Linux) the file and directory to
// remove once it is loaded.
struct PrivateCopy {
    int fd = -1;
    std::string load_path, file, dir;
    ~PrivateCopy() {
        if (fd >= 0) ::close(fd);
        if (!file.empty()) ::unlink(file.c_str());
        if (!dir.empty()) ::rmdir(dir.c_str());
    }
};

#if defined(__linux__)
// A sealed memfd holding the bytes: once sealed, nothing (this process included) can write, grow or shrink it, or take the
// seals off, so what dlopen maps is what was hashed.
bool make_private_copy(const std::uint8_t* data, std::size_t size, const std::string& what, PrivateCopy& copy, std::string& error) {
    // MFD_EXEC (Linux 6.3) asks for an executable memfd outright, which a kernel with vm.memfd_noexec=1 would not give
    // by default; an older kernel refuses the flag it does not know (EINVAL), and its memfds are executable anyway.
#if !defined(MFD_EXEC)
#define MFD_EXEC 0x0010U
#endif
    copy.fd = ::memfd_create(what.c_str(), MFD_CLOEXEC | MFD_ALLOW_SEALING | MFD_EXEC);
    if (copy.fd < 0 && errno == EINVAL) copy.fd = ::memfd_create(what.c_str(), MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (copy.fd < 0) {
        error = "cannot make a private copy of the " + what + " module (memfd_create: " + std::to_string(errno) + ")";
        return false;
    }
    if (!write_all_fd(copy.fd, data, size)) {
        error = "cannot write the private copy of the " + what + " module";
        return false;
    }
    if (::fcntl(copy.fd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL) != 0) {
        error = "cannot seal the private copy of the " + what + " module (" + std::to_string(errno) + ")";
        return false;
    }
    copy.load_path = "/proc/self/fd/" + std::to_string(copy.fd);
    return true;
}
#else
// A file readable and writable by its owner alone (0600), in a directory this process made for it alone (0700, mkdtemp),
// in the user's own temporary directory: dlopen loads it by that path, and it is removed once loaded.
bool make_private_copy(const std::uint8_t* data, std::size_t size, const std::string& what, PrivateCopy& copy, std::string& error) {
    std::string base;
#if defined(__APPLE__) && defined(_CS_DARWIN_USER_TEMP_DIR)
    {
        char dir[1024];
        const std::size_t n = ::confstr(_CS_DARWIN_USER_TEMP_DIR, dir, sizeof dir);
        if (n > 0 && n <= sizeof dir) base = dir;
    }
#endif
    if (base.empty()) {
        const char* tmp = std::getenv("TMPDIR");
        base = (tmp != nullptr && *tmp != '\0') ? tmp : "/tmp";
    }
    while (base.size() > 1 && base.back() == '/') base.pop_back();
    std::string templ = base + "/nexus-module.XXXXXX";
    std::vector<char> buf(templ.begin(), templ.end());
    buf.push_back('\0');
    if (::mkdtemp(buf.data()) == nullptr) {
        error = "cannot make a private directory for the " + what + " module in " + base;
        return false;
    }
    copy.dir = buf.data();
    if (::chmod(copy.dir.c_str(), 0700) != 0) {
        error = "cannot make the " + what + " module's directory private";
        return false;
    }
    copy.file = copy.dir + "/module";
    copy.fd = ::open(copy.file.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (copy.fd < 0) {
        copy.file.clear();
        error = "cannot make a private copy of the " + what + " module";
        return false;
    }
    if (::fchmod(copy.fd, 0600) != 0 || !write_all_fd(copy.fd, data, size)) {
        error = "cannot write the private copy of the " + what + " module";
        return false;
    }
    copy.load_path = copy.file;
    return true;
}
#endif

}  // namespace
#endif

void* load_private_module(const std::uint8_t* data, std::size_t size, const std::string& what, std::string& error,
                          const std::function<void(int fd, const std::string& path)>& before_load) {
#if defined(_WIN32)
    (void)data;
    (void)size;
    (void)before_load;
    error = "no " + what + " module on Windows";
    return nullptr;
#else
    PrivateCopy copy;
    if (!make_private_copy(data, size, what, copy, error)) return nullptr;
    if (before_load) before_load(copy.fd, copy.load_path);
    void* handle = ::dlopen(copy.load_path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (handle == nullptr) {
        const char* why = ::dlerror();
        error = "the " + what + " module did not load: " + std::string(why != nullptr ? why : "?");
    }
    // The private copy's descriptor, file and directory go when `copy` does: the mapping holds the bytes.
    return handle;
#endif
}

}  // namespace nexus::app::engine
