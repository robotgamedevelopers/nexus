#include "app/engine/window_module.h"

#include "core/crypto/pq_sign.h"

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

#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace nexus::app::engine {

#if !defined(_WIN32)
namespace {

bool write_all_fd(int fd, const std::vector<std::uint8_t>& bytes) {
    std::size_t done = 0;
    while (done < bytes.size()) {
        const ssize_t put = ::write(fd, bytes.data() + done, bytes.size() - done);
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
// A sealed memfd holding `bytes`: once sealed, nothing (this process included) can write, grow or shrink it, or take the
// seals off, so what dlopen maps is what was hashed.
bool make_private_copy(const std::vector<std::uint8_t>& bytes, PrivateCopy& copy, std::string& error) {
    // MFD_EXEC (Linux 6.3) asks for an executable memfd outright, which a kernel with vm.memfd_noexec=1 would not give
    // by default; an older kernel refuses the flag it does not know (EINVAL), and its memfds are executable anyway.
#if !defined(MFD_EXEC)
#define MFD_EXEC 0x0010U
#endif
    copy.fd = ::memfd_create("application_window", MFD_CLOEXEC | MFD_ALLOW_SEALING | MFD_EXEC);
    if (copy.fd < 0 && errno == EINVAL) copy.fd = ::memfd_create("application_window", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (copy.fd < 0) {
        error = "cannot make a private copy of the window module (memfd_create: " + std::to_string(errno) + ")";
        return false;
    }
    if (!write_all_fd(copy.fd, bytes)) {
        error = "cannot write the private copy of the window module";
        return false;
    }
    if (::fcntl(copy.fd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL) != 0) {
        error = "cannot seal the private copy of the window module (" + std::to_string(errno) + ")";
        return false;
    }
    copy.load_path = "/proc/self/fd/" + std::to_string(copy.fd);
    return true;
}
#else
// A file readable and writable by its owner alone (0600), in a directory this process made for it alone (0700, mkdtemp),
// in the user's own temporary directory: dlopen loads it by that path, and it is removed once loaded.
bool make_private_copy(const std::vector<std::uint8_t>& bytes, PrivateCopy& copy, std::string& error) {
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
    std::string templ = base + "/nexus-window.XXXXXX";
    std::vector<char> buf(templ.begin(), templ.end());
    buf.push_back('\0');
    if (::mkdtemp(buf.data()) == nullptr) {
        error = "cannot make a private directory for the window module in " + base;
        return false;
    }
    copy.dir = buf.data();
    if (::chmod(copy.dir.c_str(), 0700) != 0) {
        error = "cannot make the window module's directory private";
        return false;
    }
    copy.file = copy.dir + "/application_window";
    copy.fd = ::open(copy.file.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (copy.fd < 0) {
        copy.file.clear();
        error = "cannot make a private copy of the window module";
        return false;
    }
    if (::fchmod(copy.fd, 0600) != 0 || !write_all_fd(copy.fd, bytes)) {
        error = "cannot write the private copy of the window module";
        return false;
    }
    copy.load_path = copy.file;
    return true;
}
#endif

}  // namespace
#endif

std::shared_ptr<WindowPainter> load_window_module(const std::string& path, const std::string& sha256_hex,
                                                  std::string& error, const WindowModuleLoadHooks* hooks) {
#if defined(_WIN32)
    (void)path;
    (void)sha256_hex;
    (void)hooks;
    error = "no window module on Windows";
    return nullptr;
#else
    // The module itself, never a symbolic link to one.
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        error = errno == ELOOP ? "the window module " + path + " is a symbolic link" : "no window module at " + path;
        return nullptr;
    }
    // A pipe or a device in its place would hold the window's start for ever, or never end.
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(fd);
        error = "the window module " + path + " is not a regular file";
        return nullptr;
    }
    std::vector<std::uint8_t> bytes;
    std::uint8_t chunk[65536];
    for (;;) {
        const ssize_t got = ::read(fd, chunk, sizeof chunk);
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) {
            ::close(fd);
            error = "cannot read the window module " + path;
            return nullptr;
        }
        if (got == 0) break;
        bytes.insert(bytes.end(), chunk, chunk + got);
    }
    ::close(fd);
    const std::string digest = core::crypto::sha256_hex(bytes.data(), bytes.size());
    if (digest != sha256_hex) {
        error = "the window module " + path + " is not the one this build made (SHA-256 " + digest + ")";
        return nullptr;
    }
    if (hooks != nullptr && hooks->after_hash) hooks->after_hash();
    // From here on the path is never read again: what is loaded is a private copy of the bytes just hashed.
    PrivateCopy copy;
    if (!make_private_copy(bytes, copy, error)) return nullptr;
    if (hooks != nullptr && hooks->before_load) hooks->before_load(copy.fd, copy.load_path);
    void* handle = ::dlopen(copy.load_path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (handle == nullptr) {
        const char* why = ::dlerror();
        error = "the window module did not load: " + std::string(why != nullptr ? why : "?");
        return nullptr;
    }
    // The module stays loaded for the process's life (its painter's code is in it); its private copy's descriptor, file
    // and directory go when `copy` does: the mapping holds the bytes.
    auto create = reinterpret_cast<NexusWindowPainterCreate>(::dlsym(handle, NEXUS_WINDOW_PAINTER_CREATE));
    if (create == nullptr) {
        error = "the window module exports no " NEXUS_WINDOW_PAINTER_CREATE;
        return nullptr;
    }
    WindowPainter* painter = create();
    if (painter == nullptr) {
        error = "the window module made no painter";
        return nullptr;
    }
    return std::shared_ptr<WindowPainter>(painter);
#endif
}

}  // namespace nexus::app::engine
