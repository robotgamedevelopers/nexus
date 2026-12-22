#include "app/engine/window_module.h"

#include "core/crypto/pq_sign.h"

#if !defined(_WIN32)
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>
#endif

#include <string>
#include <vector>

namespace nexus::app::engine {

std::shared_ptr<WindowPainter> load_window_module(const std::string& path, const std::string& sha256_hex,
                                                  std::string& error) {
#if defined(_WIN32)
    (void)path;
    (void)sha256_hex;
    error = "no window module on Windows";
    return nullptr;
#else
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        error = "no window module at " + path;
        return nullptr;
    }
    std::vector<std::uint8_t> bytes;
    std::uint8_t chunk[65536];
    for (;;) {
        const ssize_t got = ::read(fd, chunk, sizeof chunk);
        if (got < 0) {
            ::close(fd);
            error = "cannot read the window module " + path;
            return nullptr;
        }
        if (got == 0) break;
        bytes.insert(bytes.end(), chunk, chunk + got);
    }
    const std::string digest = core::crypto::sha256_hex(bytes.data(), bytes.size());
    if (digest != sha256_hex) {
        ::close(fd);
        error = "the window module " + path + " is not the one this build made (SHA-256 " + digest + ")";
        return nullptr;
    }
#if defined(__linux__)
    // The bytes hashed are the bytes loaded: the open descriptor, not the path, which could be replaced in between.
    const std::string load_path = "/proc/self/fd/" + std::to_string(fd);
#else
    // macOS: the module is in the signed bundle with the application module; the system checks its code signature.
    const std::string load_path = path;
#endif
    void* handle = ::dlopen(load_path.c_str(), RTLD_NOW | RTLD_LOCAL);
    ::close(fd);
    if (handle == nullptr) {
        const char* why = ::dlerror();
        error = "the window module did not load: " + std::string(why != nullptr ? why : "?");
        return nullptr;
    }
    // The module stays loaded for the process's life: its painter's code is in it.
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
