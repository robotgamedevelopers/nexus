// The GPU tracer's surface bridge (THROWAWAY; see gpu_bridge.h and NOTES-GPU.md): MacSurfaceBridge copied, with the
// IOSurface handed out, a slot acquired with no CPU lock, a read-only lock, and the slot count and format chosen.

#include "gpu_bridge.h"

#include "application_abi.h"

#import <Foundation/Foundation.h>
#include <IOSurface/IOSurface.h>
#include <mach/mach.h>
#include <servers/bootstrap.h>
#include <fcntl.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace tracer {

namespace {

namespace application = nexus::app::application;
namespace core = nexus::core;

constexpr std::uint32_t kPixelBgra32 = 0x42475241u;     // 'BGRA'
constexpr std::uint32_t kPixelRgbaHalf = 0x52476841u;   // 'RGhA', kCVPixelFormatType_64RGBAHalf

struct MachReqRcv {
    mach_msg_header_t hdr;
    std::uint32_t slot;
    std::uint32_t pad;
    std::uint64_t token;
    mach_msg_trailer_t trailer;
};

struct MachRepSend {
    mach_msg_header_t hdr;
    mach_msg_body_t body;
    mach_msg_port_descriptor_t port;
};

struct Slot {
    IOSurfaceRef surf = nullptr;
    std::uint64_t token = 0;
    std::uint32_t stride = 0;
    bool writeLocked = false;
    int capFd = -1;     // capPerSlot: the slot's capability file, made once
};

kern_return_t registerBootstrapPort(const char* name, mach_port_t port) noexcept {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    return bootstrap_register(bootstrap_port, const_cast<char*>(name), port);
#pragma clang diagnostic pop
}

// Apart from v2's own bridge's counters: a window child that loads this module has no other bridge, and the service
// name carries the pid.
std::atomic<std::uint64_t> gServiceSeq{1};
std::atomic<std::uint64_t> gTokenSeq{100};

class Bridge final : public GpuBridge {
public:
    Bridge(std::uint32_t slots, bool halfFloat, bool capPerSlot)
        : count_(slots < 1 ? 1 : slots), halfFloat_(halfFloat), capPerSlot_(capPerSlot) {}
    ~Bridge() override { shutdown(); }

    bool resize(std::uint32_t w, std::uint32_t h, std::string& error) override {
        if (w == 0 || h == 0) {
            error = "gpu bridge: zero size";
            return false;
        }
        if (!initialized_ && !init(error)) return false;
        if (w == width_ && h == height_) return true;
        return allocate(w, h, error);
    }

    std::uint64_t generation() const override { return generation_; }

    bool acquire(bool lock, std::uint32_t& outSlot, void*& surface, std::uint8_t*& pixels, std::uint32_t& stride,
                 std::string& error) override {
        const std::uint32_t idx = cursor_ % count_;
        IOSurfaceRef surf = nullptr;
        {
            std::lock_guard<std::mutex> lk(mu_);
            surf = slots_[idx].surf;
            stride = slots_[idx].stride;
        }
        if (!surf) {
            error = "gpu bridge: slot has no IOSurface";
            return false;
        }
        pixels = nullptr;
        if (lock) {
            if (IOSurfaceLock(surf, 0, nullptr) != KERN_SUCCESS) {
                error = "gpu bridge: IOSurfaceLock failed";
                return false;
            }
            pixels = static_cast<std::uint8_t*>(IOSurfaceGetBaseAddress(surf));
            std::lock_guard<std::mutex> lk(mu_);
            slots_[idx].writeLocked = true;
        }
        outSlot = idx;
        surface = surf;
        return true;
    }

    bool lockRead(std::uint32_t slot, const std::uint8_t*& pixels, std::uint32_t& stride, std::string& error) override {
        if (slot >= count_ || slots_[slot].surf == nullptr) {
            error = "gpu bridge: no such slot";
            return false;
        }
        if (IOSurfaceLock(slots_[slot].surf, kIOSurfaceLockReadOnly, nullptr) != KERN_SUCCESS) {
            error = "gpu bridge: IOSurfaceLock (read) failed";
            return false;
        }
        pixels = static_cast<const std::uint8_t*>(IOSurfaceGetBaseAddress(slots_[slot].surf));
        stride = slots_[slot].stride;
        return true;
    }

    void unlockRead(std::uint32_t slot) override {
        if (slot < count_ && slots_[slot].surf != nullptr) IOSurfaceUnlock(slots_[slot].surf, kIOSurfaceLockReadOnly, nullptr);
    }

    bool commitAndExport(std::uint32_t slot, std::uint64_t frame, float scale, core::interface::Surface& meta,
                         core::platform::Handle& handle, std::string& error) override {
        if (!initialized_ || slot >= count_) {
            error = "gpu bridge: invalid commit slot";
            return false;
        }
        IOSurfaceRef surf = nullptr;
        std::uint64_t token = 0;
        std::uint32_t stride = 0;
        bool locked = false;
        {
            std::lock_guard<std::mutex> lk(mu_);
            Slot& sl = slots_[slot];
            surf = sl.surf;
            token = sl.token;
            stride = sl.stride;
            locked = sl.writeLocked;
            sl.writeLocked = false;
        }
        if (!surf) {
            error = "gpu bridge: missing IOSurface on commit";
            return false;
        }
        if (locked) IOSurfaceUnlock(surf, 0, nullptr);
        cursor_ = (slot + 1u) % count_;

        application::AppleIoSurfaceCap cap{};
        cap.magic = application::kNxioCapMagic;
        cap.slot = slot;
        cap.token = token;
        std::memcpy(cap.name, serviceName_, sizeof(cap.name));
        cap.name[sizeof(cap.name) - 1] = '\0';

        // v2's bridge makes, writes and unlinks a temporary file for every frame's capability. A slot's capability
        // never changes (its slot number, its token, the service's name), so with capPerSlot the file is made once for
        // the slot and each frame sends a duplicate of its descriptor: no file system work in a frame.
        int fd = -1;
        if (capPerSlot_ && slots_[slot].capFd >= 0) {
            fd = ::fcntl(slots_[slot].capFd, F_DUPFD_CLOEXEC, 0);
            if (fd < 0) {
                error = std::string("gpu bridge: duplicating the capability descriptor failed: ") + std::strerror(errno);
                return false;
            }
        } else {
            char tmpl[] = "/tmp/nexus_nxio_XXXXXX";
            fd = ::mkstemp(tmpl);
            if (fd < 0) {
                error = std::string("gpu bridge: mkstemp failed: ") + std::strerror(errno);
                return false;
            }
            ::unlink(tmpl);
            if (::pwrite(fd, &cap, sizeof(cap), 0) != static_cast<ssize_t>(sizeof(cap))) {
                ::close(fd);
                error = "gpu bridge: failed writing the NXIO capability";
                return false;
            }
            (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
            if (capPerSlot_) slots_[slot].capFd = ::fcntl(fd, F_DUPFD_CLOEXEC, 0);
        }

        meta = core::interface::Surface{};
        meta.frame_number = frame;
        meta.width_px = width_;
        meta.height_px = height_;
        meta.scale = scale > 0.0f ? scale : 1.0f;
        meta.kind = core::interface::SurfaceKind::iosurface;
        meta.stride = stride;
        meta.format = 2u;   // PixelFormat::bgra8: the only IOSurface format core's interface has a number for
        handle = core::platform::Handle(static_cast<core::platform::native_handle>(fd));
        return true;
    }

private:
    bool init(std::string& error) {
        if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &recvPort_) != KERN_SUCCESS ||
            mach_port_insert_right(mach_task_self(), recvPort_, recvPort_, MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS) {
            error = "gpu bridge: mach_port_allocate failed";
            return false;
        }
        std::snprintf(serviceName_, sizeof serviceName_, "com.nexus.nxio.%d.%llu", static_cast<int>(::getpid()),
                      static_cast<unsigned long long>(gServiceSeq.fetch_add(1, std::memory_order_relaxed)));
        if (registerBootstrapPort(serviceName_, recvPort_) != KERN_SUCCESS) {
            error = "gpu bridge: bootstrap_register failed";
            return false;
        }
        slots_.resize(count_);
        stop_.store(false, std::memory_order_release);
        rpcThread_ = std::thread([this]() { runRpc(); });
        initialized_ = true;
        return true;
    }

    void shutdown() {
        stop_.store(true, std::memory_order_release);
        if (rpcThread_.joinable()) rpcThread_.join();
        {
            std::lock_guard<std::mutex> lk(mu_);
            releaseLocked();
        }
        if (recvPort_ != MACH_PORT_NULL) {
            mach_port_deallocate(mach_task_self(), recvPort_);
            mach_port_mod_refs(mach_task_self(), recvPort_, MACH_PORT_RIGHT_RECEIVE, -1);
            recvPort_ = MACH_PORT_NULL;
        }
        initialized_ = false;
    }

    bool allocate(std::uint32_t w, std::uint32_t h, std::string& error) {
        std::vector<Slot> next(count_);
        @autoreleasepool {
            const std::uint32_t element = halfFloat_ ? 8u : 4u;
            // The row length is the system's choice for the width (IOSurfaceAlignProperty), not width x 4 as v2's
            // bridge sets it: Metal makes a texture only over a surface whose rows it accepts.
            const std::size_t row = IOSurfaceAlignProperty(kIOSurfaceBytesPerRow, std::size_t(w) * element);
            NSDictionary* props = @{
                (__bridge NSString*)kIOSurfaceWidth : @(w),
                (__bridge NSString*)kIOSurfaceHeight : @(h),
                (__bridge NSString*)kIOSurfaceBytesPerElement : @(element),
                (__bridge NSString*)kIOSurfaceBytesPerRow : @(row),
                (__bridge NSString*)kIOSurfacePixelFormat : @(halfFloat_ ? kPixelRgbaHalf : kPixelBgra32),
            };
            for (std::uint32_t i = 0; i < count_; ++i) {
                IOSurfaceRef s = IOSurfaceCreate((__bridge CFDictionaryRef)props);
                if (!s) {
                    for (std::uint32_t j = 0; j < i; ++j) CFRelease(next[j].surf);
                    error = "gpu bridge: IOSurfaceCreate failed";
                    return false;
                }
                next[i].surf = s;
                next[i].token = gTokenSeq.fetch_add(1, std::memory_order_relaxed);
                next[i].stride = static_cast<std::uint32_t>(IOSurfaceGetBytesPerRow(s));
            }
        }
        std::lock_guard<std::mutex> lk(mu_);
        releaseLocked();
        slots_ = next;
        width_ = w;
        height_ = h;
        cursor_ = 0;
        ++generation_;
        return true;
    }

    void releaseLocked() noexcept {
        for (auto& sl : slots_) {
            if (sl.surf) {
                if (sl.writeLocked) IOSurfaceUnlock(sl.surf, 0, nullptr);
                CFRelease(sl.surf);
            }
            if (sl.capFd >= 0) ::close(sl.capFd);
            sl = Slot{};
        }
    }

    void runRpc() {
        while (!stop_.load(std::memory_order_acquire)) {
            MachReqRcv rq{};
            const kern_return_t kr =
                mach_msg(&rq.hdr, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(rq), recvPort_, 25, MACH_PORT_NULL);
            if (kr != KERN_SUCCESS) continue;
            if (rq.hdr.msgh_id != static_cast<mach_msg_id_t>(application::kNxioMachMsgId) ||
                rq.hdr.msgh_remote_port == MACH_PORT_NULL) {
                mach_msg_destroy(&rq.hdr);
                continue;
            }
            mach_port_t surfacePort = MACH_PORT_NULL;
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (rq.slot < slots_.size() && slots_[rq.slot].surf != nullptr && slots_[rq.slot].token == rq.token)
                    surfacePort = IOSurfaceCreateMachPort(slots_[rq.slot].surf);
            }
            if (surfacePort == MACH_PORT_NULL) {
                mach_msg_destroy(&rq.hdr);
                continue;
            }
            MachRepSend rep{};
            rep.hdr.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MOVE_SEND_ONCE, 0) | MACH_MSGH_BITS_COMPLEX;
            rep.hdr.msgh_size = sizeof(rep);
            rep.hdr.msgh_remote_port = rq.hdr.msgh_remote_port;
            rep.hdr.msgh_local_port = MACH_PORT_NULL;
            rep.hdr.msgh_id = static_cast<mach_msg_id_t>(application::kNxioMachMsgId);
            rep.body.msgh_descriptor_count = 1;
            rep.port.name = surfacePort;
            rep.port.disposition = MACH_MSG_TYPE_MOVE_SEND;
            rep.port.type = MACH_MSG_PORT_DESCRIPTOR;
            if (mach_msg(&rep.hdr, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof(rep), 0, MACH_PORT_NULL, 200,
                         MACH_PORT_NULL) != KERN_SUCCESS) {
                mach_port_deallocate(mach_task_self(), surfacePort);
                if (rq.hdr.msgh_remote_port != MACH_PORT_NULL)
                    mach_port_deallocate(mach_task_self(), rq.hdr.msgh_remote_port);
            }
        }
    }

    const std::uint32_t count_;
    const bool halfFloat_;
    const bool capPerSlot_;
    std::mutex mu_;
    std::vector<Slot> slots_;
    mach_port_t recvPort_ = MACH_PORT_NULL;
    char serviceName_[48]{};
    std::uint32_t width_ = 0, height_ = 0;
    std::uint32_t cursor_ = 0;
    std::uint64_t generation_ = 0;
    bool initialized_ = false;
    std::atomic<bool> stop_{true};
    std::thread rpcThread_;
};

} // namespace

std::unique_ptr<GpuBridge> makeGpuBridge(std::uint32_t slots, bool halfFloat, bool capPerSlot) {
    return std::make_unique<Bridge>(slots, halfFloat, capPerSlot);
}

} // namespace tracer
