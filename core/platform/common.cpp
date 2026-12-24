// nexus core, layer 1: the parts of the platform that are the same on every OS.
#include "internal.h"
#include <algorithm>

namespace nexus::core::platform {

const char* code_name(Code code) {
    switch (code) {
        case Code::ok: return "ok"; case Code::invalid: return "invalid"; case Code::not_found: return "not_found";
        case Code::busy: return "busy"; case Code::exists: return "exists"; case Code::too_long: return "too_long";
        case Code::closed: return "closed"; case Code::os: return "os";
    }
    return "unknown";
}

Status durable_replace(const std::string& path, const void* data, std::size_t size, bool executable) {
    return internal::durable_replace_until(path, data, size, 0, nullptr, nullptr, executable);
}

Status durable_append(const std::string& path, const std::string& bytes, std::uint64_t prefix,
                      bool repair_tail, AppendProgress& progress) {
    return internal::durable_append_until(path, bytes, prefix, repair_tail, progress, internal::AppendStop::none);
}

Lock& Lock::operator=(Lock&& other) noexcept {
    if (this != &other) { release(); file_ = std::move(other.file_); }
    return *this;
}

Listener& Listener::operator=(Listener&& other) noexcept {
    if (this != &other) {
        close();
#if defined(_WIN32)
        pending_ = std::move(other.pending_);
#endif
        handle_ = std::move(other.handle_);
        spare_ = std::move(other.spare_);
        lock_ = std::move(other.lock_);
        name_ = std::move(other.name_);
    }
    return *this;
}

Listener::~Listener() { close(); }

namespace internal { std::string temp_path(const std::string& path) { return path + ".tmp"; } }  // namespace internal

Status EmergencyFdReserve::reserve(std::size_t count) { target_ = count; return replenish(); }

Status EmergencyFdReserve::replenish() {
    while (fds_.size() < target_) { Handle h; if (Status s = internal::open_spare_handle(h); !s.ok()) return s; fds_.push_back(std::move(h)); }
    while (fds_.size() > target_) fds_.pop_back();
    return Status{};
}

void EmergencyFdReserve::clear() { target_ = 0; fds_.clear(); }

EmergencyFdReserve::ScopedLoan::ScopedLoan(EmergencyFdReserve& reserve, std::size_t need) : reserve_(reserve) {
    for (std::size_t i = 0; i < need && !reserve_.fds_.empty(); ++i) reserve_.fds_.pop_back();
}

EmergencyFdReserve::ScopedLoan::~ScopedLoan() { (void)reserve_.replenish(); }

}  // namespace nexus::core::platform
