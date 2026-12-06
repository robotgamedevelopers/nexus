// nexus core, layer 1: the parts of the platform that are the same on every OS.
#include "internal.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>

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

namespace {
constexpr std::size_t kTableSegmentBytes = std::size_t(1) << 22;
struct ThreadSlabCache {
    std::uint8_t* seg = nullptr;
    bool in_use = false;
    std::size_t dirty = kTableSegmentBytes;
    std::uint8_t* aux[4] = {};
    std::size_t aux_cap[4] = {};
    std::uint32_t aux_mask = 0;
    ~ThreadSlabCache() { std::free(seg); for (auto* p : aux) std::free(p); }
};
ThreadSlabCache& slab_cache() { thread_local ThreadSlabCache c; return c; }
}  // namespace

void* table_slab_alloc(void*, std::int64_t bytes) {
    if (bytes <= 0) return nullptr;
    const auto sz = static_cast<std::size_t>(bytes);
    auto& c = slab_cache();
    if (sz == kTableSegmentBytes && !c.in_use) {
        if (!c.seg) c.seg = static_cast<std::uint8_t*>(std::calloc(1, kTableSegmentBytes));
        else if (c.dirty > 0) std::memset(c.seg, 0, c.dirty);
        if (!c.seg) return nullptr;
        c.in_use = true;
        c.dirty = kTableSegmentBytes;
        return c.seg;
    }
    for (int i = 0; i < 4 && sz <= 65536u; ++i) {
        if ((c.aux_mask & (1u << i)) != 0u) continue;
        const std::size_t cap = std::max<std::size_t>(sz, 32768u);
        if (c.aux_cap[i] < sz) {
            std::free(c.aux[i]);
            c.aux[i] = static_cast<std::uint8_t*>(std::calloc(1, cap));
            c.aux_cap[i] = c.aux[i] ? cap : 0;
        } else std::memset(c.aux[i], 0, sz);
        if (c.aux[i]) { c.aux_mask |= (1u << i); return c.aux[i]; }
    }
    return std::calloc(1, sz);
}

void table_slab_free(void*, void* pointer) {
    if (!pointer) return;
    auto& c = slab_cache();
    if (pointer == c.seg) { c.in_use = false; return; }
    for (int i = 0; i < 4; ++i) if (pointer == c.aux[i]) { c.aux_mask &= ~(1u << i); return; }
    std::free(pointer);
}

void table_slab_mark_used(void* segment0, std::size_t used_bytes) {
    auto& c = slab_cache();
    if (segment0 && segment0 == c.seg && c.in_use) c.dirty = std::min(kTableSegmentBytes, used_bytes);
}

}  // namespace internal
Status EmergencyFdReserve::reserve(std::size_t count) {
    target_ = count;
    return replenish();
}

Status EmergencyFdReserve::replenish() {
    while (fds_.size() < target_) {
        Handle h;
        Status s = internal::open_spare_handle(h);
        if (!s.ok()) return s;
        fds_.push_back(std::move(h));
    }
    while (fds_.size() > target_) fds_.pop_back();
    return Status{};
}

void EmergencyFdReserve::clear() {
    target_ = 0;
    fds_.clear();
}

EmergencyFdReserve::ScopedLoan::ScopedLoan(EmergencyFdReserve& reserve, std::size_t need) : reserve_(reserve) {
    for (std::size_t i = 0; i < need && !reserve_.fds_.empty(); ++i) reserve_.fds_.pop_back();
}

EmergencyFdReserve::ScopedLoan::~ScopedLoan() { (void)reserve_.replenish(); }

}  // namespace nexus::core::platform
