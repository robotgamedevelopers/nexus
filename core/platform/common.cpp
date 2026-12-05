// nexus core, layer 1: the parts of the platform that are the same on every OS.
#include "internal.h"

namespace nexus::core::platform {

const char* code_name(Code code) {
    switch (code) {
        case Code::ok: return "ok";
        case Code::invalid: return "invalid";
        case Code::not_found: return "not_found";
        case Code::busy: return "busy";
        case Code::exists: return "exists";
        case Code::too_long: return "too_long";
        case Code::closed: return "closed";
        case Code::os: return "os";
    }
    return "unknown";
}

Status durable_replace(const std::string& path, const void* data, std::size_t size, bool executable) {
    return internal::durable_replace_until(path, data, size, 0, nullptr, nullptr, executable);
}

Lock& Lock::operator=(Lock&& other) noexcept {
    if (this != &other) {
        release();
        file_ = std::move(other.file_);
    }
    return *this;
}

Listener& Listener::operator=(Listener&& other) noexcept {
    if (this != &other) {
        close();
        handle_ = std::move(other.handle_);
        spare_ = std::move(other.spare_);
        lock_ = std::move(other.lock_);
        name_ = std::move(other.name_);
    }
    return *this;
}

Listener::~Listener() { close(); }

namespace internal {

std::string temp_path(const std::string& path) { return path + ".tmp"; }

}  // namespace internal
}  // namespace nexus::core::platform
