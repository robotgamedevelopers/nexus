#include "app/engine/window_module.h"

#include "app/engine/private_module.h"

#include "core/crypto/pq_sign.h"

#if !defined(_WIN32)
#include <cerrno>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <cstdint>
#include <string>
#include <vector>

namespace nexus::app::engine {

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
    void* handle = load_private_module(bytes.data(), bytes.size(), "window", error,
                                       hooks != nullptr ? hooks->before_load : nullptr);
    if (handle == nullptr) return nullptr;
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
