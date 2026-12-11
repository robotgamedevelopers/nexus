#include "surface_bridge.h"
#include "application_abi.h"

#include <TargetConditionals.h>
#if defined(__APPLE__) && !TARGET_OS_IPHONE
#import <Foundation/Foundation.h>
#include <IOSurface/IOSurface.h>
#include <mach/mach.h>
#include <servers/bootstrap.h>
#include <fcntl.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <limits>
#include <cstring>
#include <mutex>
#include <thread>

namespace nexus::app::application {
namespace {

constexpr std::uint32_t kPixelBgra32 = 0x42475241u;

struct AppleMachReqRcv {
    mach_msg_header_t hdr;
    std::uint32_t slot;
    std::uint32_t pad;
    std::uint64_t token;
    mach_msg_trailer_t trailer;
};

struct AppleMachRepSend {
    mach_msg_header_t hdr;
    mach_msg_body_t body;
    mach_msg_port_descriptor_t port;
};

struct MachSlot {
    IOSurfaceRef surf = nullptr;
    std::uint64_t token = 0;
    std::uint32_t stride = 0;
    void* locked_ptr = nullptr;
};

kern_return_t register_bootstrap_port(const char* name, mach_port_t port) noexcept {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    return bootstrap_register(bootstrap_port, const_cast<char*>(name), port);
#pragma clang diagnostic pop
}

std::atomic<std::uint64_t> g_service_seq{1};
std::atomic<std::uint64_t> g_token_seq{100};

class MacSurfaceBridge final : public SurfaceBridge {
public:
    ~MacSurfaceBridge() override { shutdown(); }

    bool init(std::uint32_t width_px, std::uint32_t height_px, std::string& out_error) override {
        shutdown();
        if (width_px == 0 || height_px == 0) {
            out_error = "mac surface: non-zero dimensions required";
            return false;
        }
        if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &recv_port_) != KERN_SUCCESS) {
            out_error = "mac surface: mach_port_allocate failed";
            shutdown();
            return false;
        }
        if (mach_port_insert_right(mach_task_self(), recv_port_, recv_port_, MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS) {
            out_error = "mac surface: mach_port_insert_right failed";
            shutdown();
            return false;
        }
        has_send_right_ = true;
        const std::uint64_t id = g_service_seq.fetch_add(1, std::memory_order_relaxed);
        const int n = std::snprintf(
            service_name_,
            sizeof(service_name_),
            "com.nexus.nxio.%d.%llu",
            static_cast<int>(::getpid()),
            static_cast<unsigned long long>(id));
        if (n <= 0 || static_cast<std::size_t>(n) >= sizeof(service_name_)) {
            out_error = "mac surface: service name overflow";
            shutdown();
            return false;
        }
        if (register_bootstrap_port(service_name_, recv_port_) != KERN_SUCCESS) {
            out_error = "mac surface: bootstrap_register failed";
            shutdown();
            return false;
        }
        if (!allocate_slots(width_px, height_px, out_error)) {
            shutdown();
            return false;
        }
        stop_.store(false, std::memory_order_release);
        rpc_thread_ = std::thread([this]() { run_rpc(); });
        initialized_ = true;
        return true;
    }

    bool resize(std::uint32_t width_px, std::uint32_t height_px, std::string& out_error) override {
        if (!initialized_) return init(width_px, height_px, out_error);
        if (width_px == width_px_ && height_px == height_px_) return true;
        if (width_px == 0 || height_px == 0) {
            out_error = "mac surface: zero resize dimension";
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
            out_error = "mac surface: not initialized";
            return false;
        }
        const std::uint32_t idx = cursor_ % static_cast<std::uint32_t>(kBridgeSlotCount);
        IOSurfaceRef surf = nullptr;
        std::uint32_t stride = 0;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (slots_[idx].locked_ptr != nullptr) {
                out_error = "mac surface: slot already locked";
                return false;
            }
            surf = slots_[idx].surf;
            stride = slots_[idx].stride;
            if (surf) CFRetain(surf);
        }
        if (!surf) {
            out_error = "mac surface: slot missing IOSurface";
            return false;
        }
        struct SurfaceRefGuard {
            IOSurfaceRef ref = nullptr;
            ~SurfaceRefGuard() { if (ref) CFRelease(ref); }
        } surf_guard{surf};
        if (IOSurfaceLock(surf, 0, nullptr) != KERN_SUCCESS) {
            out_error = "mac surface: IOSurfaceLock failed";
            return false;
        }
        void* base = IOSurfaceGetBaseAddress(surf);
        if (!base) {
            IOSurfaceUnlock(surf, 0, nullptr);
            out_error = "mac surface: null IOSurface base address";
            return false;
        }
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (slots_[idx].surf != surf) {
                IOSurfaceUnlock(surf, 0, nullptr);
                out_error = "mac surface: slot replaced during lock";
                return false;
            }
            slots_[idx].locked_ptr = base;
        }
        out_slot = idx;
        out_bgra = static_cast<std::uint8_t*>(base);
        out_stride = stride;
        return true;
    }

    bool commit_and_export(
        std::uint32_t slot,
        std::uint64_t frame_seq,
        float scale,
        core::interface::Surface& out_meta,
        core::platform::Handle& out_handle,
        std::string& out_error) override {
        if (!initialized_ || slot >= kBridgeSlotCount) {
            out_error = "mac surface: invalid commit slot";
            return false;
        }
        IOSurfaceRef surf = nullptr;
        std::uint64_t token = 0;
        std::uint32_t stride = 0;
        {
            std::lock_guard<std::mutex> lk(mu_);
            MachSlot& sl = slots_[slot];
            surf = sl.surf;
            token = sl.token;
            stride = sl.stride;
            if (surf) CFRetain(surf);
            if (sl.locked_ptr != nullptr && surf) {
                IOSurfaceUnlock(surf, 0, nullptr);
                sl.locked_ptr = nullptr;
            }
        }
        if (!surf) {
            out_error = "mac surface: missing IOSurface on commit";
            return false;
        }
        CFRelease(surf);
        cursor_ = (slot + 1u) % static_cast<std::uint32_t>(kBridgeSlotCount);

        AppleIoSurfaceCap cap{};
        cap.magic = kNxioCapMagic;
        cap.slot = slot;
        cap.token = token;
        std::memcpy(cap.name, service_name_, sizeof(cap.name));
        cap.name[sizeof(cap.name) - 1] = '\0';

        char tmpl[] = "/tmp/nexus_nxio_XXXXXX";
        const int fd = ::mkostemp(tmpl, O_CLOEXEC);
        if (fd < 0) {
            out_error = std::string("mac surface: mkostemp failed: ") + std::strerror(errno);
            return false;
        }
        ::unlink(tmpl);
        const ssize_t wr = ::pwrite(fd, &cap, sizeof(cap), 0);
        if (wr != static_cast<ssize_t>(sizeof(cap))) {
            ::close(fd);
            out_error = "mac surface: failed writing NXIO capability";
            return false;
        }

        out_meta = core::interface::Surface{};
        out_meta.frame_number = frame_seq;
        out_meta.width_px = width_px_;
        out_meta.height_px = height_px_;
        out_meta.scale = scale > 0.0f ? scale : 1.0f;
        out_meta.kind = core::interface::SurfaceKind::iosurface;
        out_meta.stride = stride;
        out_meta.format = 2u; // PixelFormat::bgra8
        out_handle = core::platform::Handle(static_cast<core::platform::native_handle>(fd));
        return true;
    }

    void shutdown() override {
        stop_.store(true, std::memory_order_release);
        if (rpc_thread_.joinable()) rpc_thread_.join();
        {
            std::lock_guard<std::mutex> lk(mu_);
            release_slots_locked();
        }
        if (recv_port_ != MACH_PORT_NULL) {
            if (has_send_right_) {
                mach_port_deallocate(mach_task_self(), recv_port_);
                has_send_right_ = false;
            }
            mach_port_mod_refs(mach_task_self(), recv_port_, MACH_PORT_RIGHT_RECEIVE, -1);
            recv_port_ = MACH_PORT_NULL;
        }
        service_name_[0] = '\0';
        width_px_ = 0;
        height_px_ = 0;
        cursor_ = 0;
        initialized_ = false;
    }

    std::uint32_t width_px() const noexcept override { return width_px_; }
    std::uint32_t height_px() const noexcept override { return height_px_; }

private:
    bool allocate_slots(std::uint32_t width_px, std::uint32_t height_px, std::string& out_error) {
        if (width_px == 0 || height_px == 0 ||
            width_px > std::numeric_limits<std::uint32_t>::max() / 4u ||
            static_cast<std::uint64_t>(width_px) * 4u * static_cast<std::uint64_t>(height_px) >
                (512ull * 1024ull * 1024ull)) {
            out_error = "mac surface: dimensions out of bounds";
            return false;
        }
        std::array<MachSlot, kBridgeSlotCount> next{};
        @autoreleasepool {
            const std::uint32_t row_bytes = width_px * 4u;
            NSDictionary* props = @{
                (__bridge NSString*)kIOSurfaceWidth : @(width_px),
                (__bridge NSString*)kIOSurfaceHeight : @(height_px),
                (__bridge NSString*)kIOSurfaceBytesPerElement : @4,
                (__bridge NSString*)kIOSurfaceBytesPerRow : @(row_bytes),
                (__bridge NSString*)kIOSurfacePixelFormat : @(kPixelBgra32),
            };
            for (std::size_t i = 0; i < kBridgeSlotCount; ++i) {
                IOSurfaceRef s = IOSurfaceCreate((__bridge CFDictionaryRef)props);
                if (!s) {
                    for (std::size_t j = 0; j < i; ++j) {
                        if (next[j].surf) CFRelease(next[j].surf);
                    }
                    out_error = "mac surface: IOSurfaceCreate failed";
                    return false;
                }
                next[i].surf = s;
                next[i].token = g_token_seq.fetch_add(1, std::memory_order_relaxed);
                next[i].stride = static_cast<std::uint32_t>(IOSurfaceGetBytesPerRow(s));
            }
        }
        std::lock_guard<std::mutex> lk(mu_);
        release_slots_locked();
        slots_ = next;
        width_px_ = width_px;
        height_px_ = height_px;
        cursor_ = 0;
        return true;
    }

    void release_slots_locked() noexcept {
        for (auto& sl : slots_) {
            if (sl.surf) {
                if (sl.locked_ptr != nullptr) {
                    IOSurfaceUnlock(sl.surf, 0, nullptr);
                    sl.locked_ptr = nullptr;
                }
                CFRelease(sl.surf);
                sl.surf = nullptr;
            }
            sl.token = 0;
            sl.stride = 0;
        }
    }

    void run_rpc() {
        while (!stop_.load(std::memory_order_acquire)) {
            AppleMachReqRcv rq{};
            const kern_return_t kr = mach_msg(
                &rq.hdr,
                MACH_RCV_MSG | MACH_RCV_TIMEOUT,
                0,
                sizeof(rq),
                recv_port_,
                25,
                MACH_PORT_NULL);
            if (kr == MACH_RCV_TIMED_OUT) continue;
            if (kr != KERN_SUCCESS) {
                if (stop_.load(std::memory_order_acquire)) break;
                continue;
            }
            if (rq.hdr.msgh_id != static_cast<mach_msg_id_t>(kNxioMachMsgId) ||
                rq.hdr.msgh_remote_port == MACH_PORT_NULL ||
                rq.hdr.msgh_size < offsetof(AppleMachReqRcv, trailer) ||
                (rq.hdr.msgh_bits & MACH_MSGH_BITS_COMPLEX) != 0 ||
                MACH_MSGH_BITS_REMOTE(rq.hdr.msgh_bits) != MACH_MSG_TYPE_PORT_SEND_ONCE) {
                mach_msg_destroy(&rq.hdr);
                continue;
            }

            mach_port_t surface_port = MACH_PORT_NULL;
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (rq.slot < kBridgeSlotCount &&
                    slots_[rq.slot].surf != nullptr &&
                    slots_[rq.slot].token == rq.token) {
                    surface_port = IOSurfaceCreateMachPort(slots_[rq.slot].surf);
                }
            }
            if (surface_port == MACH_PORT_NULL) {
                mach_msg_destroy(&rq.hdr);
                continue;
            }

            AppleMachRepSend rep{};
            rep.hdr.msgh_bits =
                MACH_MSGH_BITS(MACH_MSG_TYPE_MOVE_SEND_ONCE, 0) | MACH_MSGH_BITS_COMPLEX;
            rep.hdr.msgh_size = sizeof(rep);
            rep.hdr.msgh_remote_port = rq.hdr.msgh_remote_port;
            rep.hdr.msgh_local_port = MACH_PORT_NULL;
            rep.hdr.msgh_id = static_cast<mach_msg_id_t>(kNxioMachMsgId);
            rep.body.msgh_descriptor_count = 1;
            rep.port.name = surface_port;
            rep.port.disposition = MACH_MSG_TYPE_MOVE_SEND;
            rep.port.type = MACH_MSG_PORT_DESCRIPTOR;
            const kern_return_t skr = mach_msg(
                &rep.hdr,
                MACH_SEND_MSG | MACH_SEND_TIMEOUT,
                sizeof(rep),
                0,
                MACH_PORT_NULL,
                200,
                MACH_PORT_NULL);
            if (skr != KERN_SUCCESS) {
                mach_msg_destroy(&rep.hdr);
            }
        }
    }

    std::mutex mu_;
    std::array<MachSlot, kBridgeSlotCount> slots_{};
    mach_port_t recv_port_ = MACH_PORT_NULL;
    bool has_send_right_ = false;
    char service_name_[48]{};
    std::uint32_t width_px_ = 0;
    std::uint32_t height_px_ = 0;
    std::uint32_t cursor_ = 0;
    bool initialized_ = false;
    std::atomic<bool> stop_{true};
    std::thread rpc_thread_;
};

} // namespace

std::unique_ptr<SurfaceBridge> make_surface_bridge() {
    return std::make_unique<MacSurfaceBridge>();
}

} // namespace nexus::app::application
#endif
