#include "surface_bridge.h"

#if !defined(__APPLE__) && !defined(_WIN32)
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

#if defined(__linux__)
#include <sys/syscall.h>
#endif

namespace nexus::app::application {
namespace {

std::atomic<std::uint64_t> g_shm_seq{1};

int create_anonymous_shm_fd(std::size_t bytes) noexcept {
    if (bytes == 0 || bytes > static_cast<std::size_t>(std::numeric_limits<off_t>::max())) return -1;
    int fd = -1;
#if defined(__linux__) && defined(SYS_memfd_create)
    fd = static_cast<int>(::syscall(SYS_memfd_create, "nexus-app-surface", 1u));
#endif
    if (fd < 0) {
        char name[64]{};
        std::snprintf(
            name,
            sizeof(name),
            "/nexus-app-%d-%llu",
            static_cast<int>(::getpid()),
            static_cast<unsigned long long>(g_shm_seq.fetch_add(1, std::memory_order_relaxed)));
        fd = ::shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd >= 0) ::shm_unlink(name);
    }
    if (fd < 0) return -1;
    (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
    while (::ftruncate(fd, static_cast<off_t>(bytes)) < 0) {
        if (errno != EINTR) {
            ::close(fd);
            return -1;
        }
    }
    return fd;
}

struct LinuxSlot {
    int fd = -1;
    std::uint8_t* mapped = nullptr;
    std::size_t mapped_bytes = 0;
    std::uint32_t stride = 0;
};

class LinuxSurfaceBridge final : public SurfaceBridge {
public:
    ~LinuxSurfaceBridge() override { shutdown(); }

    bool init(std::uint32_t width_px, std::uint32_t height_px, std::string& out_error) override {
        shutdown();
        if (width_px == 0 || height_px == 0) {
            out_error = "linux surface: non-zero dimensions required";
            return false;
        }
        if (!allocate_slots(width_px, height_px, out_error)) {
            shutdown();
            return false;
        }
        initialized_ = true;
        return true;
    }

    bool resize(std::uint32_t width_px, std::uint32_t height_px, std::string& out_error) override {
        if (!initialized_) return init(width_px, height_px, out_error);
        if (width_px == width_px_ && height_px == height_px_) return true;
        if (width_px == 0 || height_px == 0) {
            out_error = "linux surface: zero resize dimension";
            return false;
        }
        return allocate_slots(width_px, height_px, out_error);
    }

    bool acquire_write_slot(
        std::uint32_t& out_slot,
        std::uint8_t*& out_bgra,
        std::uint32_t& out_stride,
        std::string& out_error) override {
        if (!initialized_) {
            out_error = "linux surface: not initialized";
            return false;
        }
        const std::uint32_t idx = cursor_ % static_cast<std::uint32_t>(kBridgeSlotCount);
        LinuxSlot& sl = slots_[idx];
        if (!sl.mapped || sl.fd < 0) {
            out_error = "linux surface: unmapped slot";
            return false;
        }
        out_slot = idx;
        out_bgra = sl.mapped;
        out_stride = sl.stride;
        return true;
    }

    bool commit_and_export(
        std::uint32_t slot,
        std::uint64_t frame_seq,
        float scale,
        core::interface::Surface& out_meta,
        core::platform::Handle& out_handle,
        std::string& out_error) override {
        if (!initialized_ || slot >= kBridgeSlotCount || slots_[slot].fd < 0) {
            out_error = "linux surface: invalid commit slot";
            return false;
        }
        std::atomic_thread_fence(std::memory_order_release);
        const int dup_fd = ::fcntl(slots_[slot].fd, F_DUPFD_CLOEXEC, 0);
        if (dup_fd < 0) {
            out_error = std::string("linux surface: F_DUPFD_CLOEXEC failed: ") + std::strerror(errno);
            return false;
        }
        cursor_ = (slot + 1u) % static_cast<std::uint32_t>(kBridgeSlotCount);

        out_meta = core::interface::Surface{};
        out_meta.frame_number = frame_seq;
        out_meta.width_px = width_px_;
        out_meta.height_px = height_px_;
        out_meta.scale = (std::isfinite(scale) && scale > 0.0f) ? scale : 1.0f;
        out_meta.kind = core::interface::SurfaceKind::shm;
        out_meta.stride = slots_[slot].stride;
        out_meta.format = 2u; // PixelFormat::bgra8
        out_handle = core::platform::Handle(static_cast<core::platform::native_handle>(dup_fd));
        return true;
    }

    void shutdown() override {
        release_slots();
        initialized_ = false;
    }

    std::uint32_t width_px() const noexcept override { return width_px_; }
    std::uint32_t height_px() const noexcept override { return height_px_; }

private:
    void release_slots() noexcept {
        for (auto& sl : slots_) {
            if (sl.mapped && sl.mapped_bytes > 0) {
                ::munmap(sl.mapped, sl.mapped_bytes);
                sl.mapped = nullptr;
            }
            if (sl.fd >= 0) {
                ::close(sl.fd);
                sl.fd = -1;
            }
            sl.mapped_bytes = 0;
            sl.stride = 0;
        }
        width_px_ = 0;
        height_px_ = 0;
        cursor_ = 0;
    }

    bool allocate_slots(std::uint32_t width_px, std::uint32_t height_px, std::string& out_error) {
        const std::uint64_t stride64 = static_cast<std::uint64_t>(width_px) * 4u;
        if (stride64 == 0 || stride64 > std::numeric_limits<std::uint32_t>::max()) {
            out_error = "linux surface: stride overflow";
            return false;
        }
        const std::uint64_t need64 = stride64 * static_cast<std::uint64_t>(height_px);
        if (height_px == 0 || need64 / height_px != stride64 ||
            need64 > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()) ||
            need64 > static_cast<std::uint64_t>(std::numeric_limits<off_t>::max())) {
            out_error = "linux surface: surface byte size overflow";
            return false;
        }
        const std::uint32_t stride = static_cast<std::uint32_t>(stride64);
        const std::size_t need = static_cast<std::size_t>(need64);
        std::array<LinuxSlot, kBridgeSlotCount> next{};
        for (std::size_t i = 0; i < kBridgeSlotCount; ++i) {
            const int fd = create_anonymous_shm_fd(need);
            if (fd < 0) {
                for (std::size_t j = 0; j < i; ++j) {
                    if (next[j].mapped) ::munmap(next[j].mapped, next[j].mapped_bytes);
                    if (next[j].fd >= 0) ::close(next[j].fd);
                }
                out_error = "linux surface: shm fd allocation failed";
                return false;
            }
            void* m = ::mmap(nullptr, need, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (m == MAP_FAILED) {
                ::close(fd);
                for (std::size_t j = 0; j < i; ++j) {
                    if (next[j].mapped) ::munmap(next[j].mapped, next[j].mapped_bytes);
                    if (next[j].fd >= 0) ::close(next[j].fd);
                }
                out_error = "linux surface: mmap failed";
                return false;
            }
            next[i].fd = fd;
            next[i].mapped = static_cast<std::uint8_t*>(m);
            next[i].mapped_bytes = need;
            next[i].stride = stride;
        }
        release_slots();
        slots_ = next;
        width_px_ = width_px;
        height_px_ = height_px;
        cursor_ = 0;
        return true;
    }

    std::array<LinuxSlot, kBridgeSlotCount> slots_{};
    std::uint32_t width_px_ = 0;
    std::uint32_t height_px_ = 0;
    std::uint32_t cursor_ = 0;
    bool initialized_ = false;
};

} // namespace

std::unique_ptr<SurfaceBridge> make_surface_bridge() {
    return std::make_unique<LinuxSurfaceBridge>();
}

} // namespace nexus::app::application
#endif
