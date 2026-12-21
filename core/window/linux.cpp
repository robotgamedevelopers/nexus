// nexus core, layer 8: Linux Wayland (dlopen libwayland-client + libxkbcommon) & POSIX memfd/shm presenter.
#if defined(__linux__) && !defined(__ANDROID__)
#include "window/internal.h"
#include "window/hotkey_owner.h"
#include "window/linux_portal.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace nexus::core::window {
namespace {

struct wl_display; struct wl_proxy;

template <typename Fn>
bool load_sym(void* lib, const char* name, Fn& out) noexcept {
    void* p = ::dlsym(lib, name);
    if (!p) return false;
    std::memcpy(&out, &p, sizeof(out));
    return true;
}

int make_shm_fd(std::size_t size) noexcept {
    int fd = -1;
#if defined(SYS_memfd_create)
    fd = static_cast<int>(::syscall(SYS_memfd_create, "nexus-surface", 1u));
#endif
    if (fd < 0) { char tmpl[] = "/tmp/nexus-shm-XXXXXX"; fd = ::mkstemp(tmpl); if (fd >= 0) ::unlink(tmpl); }
    if (fd >= 0 && ::ftruncate(fd, static_cast<off_t>(size)) != 0) { ::close(fd); return -1; }
    return fd;
}

struct LinuxBacking final : public SurfaceBacking {
    int fd = -1; std::uint8_t* mapped = nullptr; std::size_t mapped_bytes = 0;
    std::uint32_t width_px = 0, height_px = 0, stride = 0;
    interface::SurfaceKind kind = interface::SurfaceKind::shm; platform::Handle external_handle;
    ~LinuxBacking() override { release_map(); }
    void release_map() noexcept {
        if (mapped && mapped_bytes > 0) { ::munmap(mapped, mapped_bytes); mapped = nullptr; }
        mapped_bytes = 0;
        if (fd >= 0) { ::close(fd); fd = -1; }
    }
};

struct WaylandApi {
    void *wl_lib = nullptr, *xkb_lib = nullptr;
    wl_display* (*display_connect)(const char*) = nullptr;
    void (*display_disconnect)(wl_display*) = nullptr;
    int (*display_dispatch_pending)(wl_display*) = nullptr;
    int (*display_flush)(wl_display*) = nullptr;
    int (*display_roundtrip)(wl_display*) = nullptr;
    void (*proxy_destroy)(wl_proxy*) = nullptr;
    wl_proxy* (*proxy_marshal_flags)(wl_proxy*, std::uint32_t, const void*, std::uint32_t, std::uint32_t, ...) = nullptr;
    int (*proxy_add_listener)(wl_proxy*, void (**)(void), void*) = nullptr;
    const void *registry_iface = nullptr, *compositor_iface = nullptr, *surface_iface = nullptr;
    const void *shm_iface = nullptr, *shm_pool_iface = nullptr, *buffer_iface = nullptr;
    void* (*xkb_ctx_new)(int) = nullptr; void (*xkb_ctx_unref)(void*) = nullptr;

    bool load() noexcept {
        wl_lib = ::dlopen("libwayland-client.so.0", RTLD_LAZY | RTLD_LOCAL);
        if (!wl_lib) return false;
        bool ok = load_sym(wl_lib, "wl_display_connect", display_connect) && load_sym(wl_lib, "wl_display_disconnect", display_disconnect) &&
                  load_sym(wl_lib, "wl_display_dispatch_pending", display_dispatch_pending) && load_sym(wl_lib, "wl_display_flush", display_flush) &&
                  load_sym(wl_lib, "wl_display_roundtrip", display_roundtrip) && load_sym(wl_lib, "wl_proxy_destroy", proxy_destroy) &&
                  load_sym(wl_lib, "wl_proxy_marshal_flags", proxy_marshal_flags) && load_sym(wl_lib, "wl_proxy_add_listener", proxy_add_listener) &&
                  load_sym(wl_lib, "wl_registry_interface", registry_iface) && load_sym(wl_lib, "wl_compositor_interface", compositor_iface) &&
                  load_sym(wl_lib, "wl_surface_interface", surface_iface) && load_sym(wl_lib, "wl_shm_interface", shm_iface) &&
                  load_sym(wl_lib, "wl_shm_pool_interface", shm_pool_iface) && load_sym(wl_lib, "wl_buffer_interface", buffer_iface);
        if (!ok) { unload(); return false; }
        xkb_lib = ::dlopen("libxkbcommon.so.0", RTLD_LAZY | RTLD_LOCAL);
        if (xkb_lib) { (void)load_sym(xkb_lib, "xkb_context_new", xkb_ctx_new); (void)load_sym(xkb_lib, "xkb_context_unref", xkb_ctx_unref); }
        return true;
    }
    void unload() noexcept {
        if (xkb_lib) { ::dlclose(xkb_lib); xkb_lib = nullptr; }
        if (wl_lib) { ::dlclose(wl_lib); wl_lib = nullptr; }
    }
};

struct RegistryState { WaylandApi* api = nullptr; wl_proxy *compositor = nullptr, *shm = nullptr; };

void on_global(void* data, wl_proxy* reg, std::uint32_t name, const char* iface, std::uint32_t ver) {
    auto* rs = static_cast<RegistryState*>(data);
    if (!rs || !iface) return;
    if (std::strcmp(iface, "wl_compositor") == 0 && !rs->compositor) {
        const std::uint32_t v = std::min<std::uint32_t>(ver, 4u);
        rs->compositor = rs->api->proxy_marshal_flags(reg, 0u, rs->api->compositor_iface, v, 0u, name, iface, v, nullptr);
    } else if (std::strcmp(iface, "wl_shm") == 0 && !rs->shm) {
        rs->shm = rs->api->proxy_marshal_flags(reg, 0u, rs->api->shm_iface, 1u, 0u, name, iface, 1u, nullptr);
    }
}
void on_global_remove(void*, wl_proxy*, std::uint32_t) {}

class LinuxHost final : public BackendHost {
public: BackendKind kind() const noexcept override { return wl_display_ ? BackendKind::linux_wayland : BackendKind::linux_shm; }
    bool has_native_display() const noexcept override { return wl_display_ != nullptr && wl_surface_ != nullptr; }

    Status open(const WindowOptions& opts, WindowGeometry& in_out_geom) override {
        in_out_geom = opts.initial; has_presented_ = false;
        const char* disp = std::getenv("WAYLAND_DISPLAY");
        if (!opts.headless && disp && disp[0] != '\0' && api_.load()) {
            wl_display_ = api_.display_connect(disp);
            if (wl_display_) {
                if (api_.xkb_ctx_new) xkb_ctx_ = api_.xkb_ctx_new(0);
                reg_state_.api = &api_;
                wl_registry_ = api_.proxy_marshal_flags(reinterpret_cast<wl_proxy*>(wl_display_), 1u, api_.registry_iface, 1u, 0u, nullptr);
                if (wl_registry_) {
                    static void (*const reg_vtbl[2])(void) = {reinterpret_cast<void (*)(void)>(on_global), reinterpret_cast<void (*)(void)>(on_global_remove)};
                    (void)api_.proxy_add_listener(wl_registry_, const_cast<void (**)(void)>(reg_vtbl), &reg_state_);
                    (void)api_.display_roundtrip(wl_display_);
                    if (reg_state_.compositor) wl_surface_ = api_.proxy_marshal_flags(reg_state_.compositor, 0u, api_.surface_iface, 4u, 0u, nullptr);
                }
                if (!wl_surface_) close_wayland();
            } else api_.unload();
        }
        if (register_overlay_portal(has_native_display() && reg_state_.shm, opts.overlay, opts.global_overlay_hotkey,
                                    std::getenv("XDG_CURRENT_DESKTOP"), std::getenv("HYPRLAND_INSTANCE_SIGNATURE"),
                                    std::getenv("SWAYSOCK"))) {
            portal_ = std::make_unique<linux_portal::Portal>();
        }
        return Status{};
    }

    void close_wayland() noexcept {
        portal_.reset();
        hidden_ = false;
        if (wl_buffer_) { api_.proxy_destroy(wl_buffer_); wl_buffer_ = nullptr; }
        if (wl_surface_) { api_.proxy_destroy(wl_surface_); wl_surface_ = nullptr; }
        if (reg_state_.shm) { api_.proxy_destroy(reg_state_.shm); reg_state_.shm = nullptr; }
        if (reg_state_.compositor) { api_.proxy_destroy(reg_state_.compositor); reg_state_.compositor = nullptr; }
        if (wl_registry_) { api_.proxy_destroy(wl_registry_); wl_registry_ = nullptr; }
        if (xkb_ctx_ && api_.xkb_ctx_unref) { api_.xkb_ctx_unref(xkb_ctx_); xkb_ctx_ = nullptr; }
        if (wl_display_) { api_.display_disconnect(wl_display_); wl_display_ = nullptr; }
        api_.unload();
    }
    void close() override { close_wayland(); has_presented_ = false; }

    Status upload_surface(std::unique_ptr<SurfaceBacking>& backing, const SurfaceDesc& desc,
                          const std::uint8_t* rgba_pixels, platform::Handle native_handle) override {
        std::uint32_t row_bytes = 0; std::size_t need = 0;
        if (Status vs = validate_surface_upload(desc, rgba_pixels != nullptr, row_bytes, need); !vs.ok()) return vs;
        auto* b = static_cast<LinuxBacking*>(backing.get());
        if (!b) { auto c = std::make_unique<LinuxBacking>(); b = c.get(); backing = std::move(c); }
        const std::uint8_t* src_px = rgba_pixels;
        void* ext_map = nullptr; std::size_t ext_bytes = 0;
        const int ext_fd = native_handle.valid() ? static_cast<int>(native_handle.get()) : (b->external_handle.valid() ? static_cast<int>(b->external_handle.get()) : -1);
        if (!src_px && ext_fd >= 0) {
            struct stat st{}; ext_bytes = static_cast<std::size_t>(desc.stride) * desc.height_px;
            if (desc.stride < row_bytes || ::fstat(ext_fd, &st) != 0 || st.st_size < static_cast<off_t>(ext_bytes))
                return Status{Code::invalid, 0, "linux surface: invalid external shm size"};
            ext_map = ::mmap(nullptr, ext_bytes, PROT_READ, MAP_SHARED, ext_fd, 0);
            if (ext_map == MAP_FAILED) return Status{Code::os, 0, "linux surface: external shm mmap failed"};
            src_px = static_cast<const std::uint8_t*>(ext_map);
        }
        if (b->width_px != desc.width_px || b->height_px != desc.height_px || b->kind != desc.kind || !b->mapped || b->mapped_bytes < need) {
            const int fd = make_shm_fd(need);
            if (fd < 0) { if (ext_map) ::munmap(ext_map, ext_bytes); return Status{Code::os, 0, "linux surface: shm creation failed"}; }
            void* m = ::mmap(nullptr, need, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (m == MAP_FAILED) { ::close(fd); if (ext_map) ::munmap(ext_map, ext_bytes); return Status{Code::os, 0, "linux surface: mmap failed"}; }
            auto* dst = static_cast<std::uint8_t*>(m);
            if (src_px) {
                if (desc.format == PixelFormat::bgra8) copy_rows_rgba(src_px, desc.stride, dst, row_bytes, desc.width_px, desc.height_px);
                else swizzle_rgba_bgra(src_px, desc.stride, dst, row_bytes, desc.width_px, desc.height_px);
            }
            b->release_map(); b->fd = fd; b->mapped = dst; b->mapped_bytes = need;
            b->width_px = desc.width_px; b->height_px = desc.height_px; b->stride = row_bytes; b->kind = desc.kind;
        } else if (src_px) {
            if (desc.format == PixelFormat::bgra8) copy_rows_rgba(src_px, desc.stride, b->mapped, row_bytes, desc.width_px, desc.height_px);
            else swizzle_rgba_bgra(src_px, desc.stride, b->mapped, row_bytes, desc.width_px, desc.height_px);
        }
        if (ext_map) ::munmap(ext_map, ext_bytes);
        b->external_handle = std::move(native_handle);
        return Status{};
    }

    Status present_surface(const SurfaceBacking* backing, const SurfaceDesc& desc, const WindowGeometry&, bool) override {
        const auto* b = static_cast<const LinuxBacking*>(backing);
        if (!b || !b->mapped || desc.width_px == 0 || desc.height_px == 0 || b->width_px != desc.width_px || b->height_px != desc.height_px)
            return Status{Code::invalid, 0, "linux present: empty or mismatched backing"};
        if (wl_display_ && wl_surface_ && reg_state_.shm && b->fd >= 0) {
            wl_proxy* pool = api_.proxy_marshal_flags(reg_state_.shm, 0u, api_.shm_pool_iface, 1u, 0u, nullptr, b->fd, static_cast<std::int32_t>(b->mapped_bytes));
            if (!pool) return Status{Code::os, 0, "linux present: wl_shm_pool creation failed"};
            wl_proxy* next_buf = api_.proxy_marshal_flags(pool, 0u, api_.buffer_iface, 1u, 0u, nullptr, 0,
                static_cast<std::int32_t>(b->width_px), static_cast<std::int32_t>(b->height_px), static_cast<std::int32_t>(b->stride), 0u);
            api_.proxy_destroy(pool);
            if (!next_buf) return Status{Code::os, 0, "linux present: wl_buffer creation failed"};
            if (wl_buffer_) api_.proxy_destroy(wl_buffer_);
            wl_buffer_ = next_buf;
            buffer_width_ = static_cast<std::int32_t>(b->width_px);
            buffer_height_ = static_cast<std::int32_t>(b->height_px);
            if (!hidden_) commit_overlay_buffer();
        }
        has_presented_ = true;
        return Status{};
    }
    void clear_surface() noexcept override {
        has_presented_ = false;
        if (wl_buffer_) {
            api_.proxy_destroy(wl_buffer_);
            wl_buffer_ = nullptr;
            commit_overlay_buffer();
        }
    }

    Status poll_events(WindowEvent*, std::size_t, std::size_t& out_count, WindowGeometry&) override {
        out_count = 0;
        if (portal_ && portal_toggles_visibility(portal_->take())) {
            hidden_ = !hidden_;
            commit_overlay_buffer();
        }
        if (wl_display_) { (void)api_.display_dispatch_pending(wl_display_); (void)api_.display_flush(wl_display_); }
        return Status{};
    }
    Status readback(const SurfaceBacking* backing, const SurfaceDesc& desc, std::uint32_t& out_w, std::uint32_t& out_h, std::vector<std::uint8_t>& out_rgba) override {
        const auto* b = static_cast<const LinuxBacking*>(backing);
        if (!has_presented_ || !b || !b->mapped) return Status{Code::not_found, 0, "linux readback: nothing presented"};
        out_w = desc.width_px; out_h = desc.height_px;
        out_rgba.resize(static_cast<std::size_t>(out_w) * out_h * 4u);
        swizzle_rgba_bgra(b->mapped, b->stride, out_rgba.data(), out_w * 4u, out_w, out_h);
        return Status{};
    }

private:
    // Detach to hide. Keep the latest frame, including replacements while
    // hidden, so a second press can show it without waiting for a new frame.
    void commit_overlay_buffer() {
        wl_proxy* buffer = hidden_ ? nullptr : wl_buffer_;
        (void)api_.proxy_marshal_flags(wl_surface_, 1u, nullptr, 4u, 0u, buffer, 0, 0);
        if (buffer)
            (void)api_.proxy_marshal_flags(wl_surface_, 2u, nullptr, 4u, 0u, 0, 0, buffer_width_, buffer_height_);
        (void)api_.proxy_marshal_flags(wl_surface_, 6u, nullptr, 4u, 0u);
        (void)api_.display_flush(wl_display_);
    }

    std::unique_ptr<linux_portal::Portal> portal_;
    bool hidden_ = false;
    std::int32_t buffer_width_ = 0, buffer_height_ = 0;
    WaylandApi api_{}; RegistryState reg_state_{};
    wl_display* wl_display_ = nullptr;
    wl_proxy *wl_registry_ = nullptr, *wl_surface_ = nullptr, *wl_buffer_ = nullptr;
    void* xkb_ctx_ = nullptr; bool has_presented_ = false;
};

}  // namespace

std::unique_ptr<BackendHost> make_backend_host() { return std::make_unique<LinuxHost>(); }

}  // namespace nexus::core::window
#endif
