// nexus core, layer 8: portable zero-dependency headless / shm backing presenter.
#include "window/internal.h"

namespace nexus::core::window {
namespace {

struct HeadlessBacking final : public SurfaceBacking {
    std::uint32_t width_px = 0, height_px = 0, stride = 0;
    interface::SurfaceKind kind = interface::SurfaceKind::shm;
    platform::Handle handle;
    std::vector<std::uint8_t> pixels;
};

class HeadlessHost final : public BackendHost {
public:
    BackendKind kind() const noexcept override { return BackendKind::headless; }
    bool has_native_display() const noexcept override { return false; }
    Status open(const WindowOptions& opts, WindowGeometry& in_out_geom) override { in_out_geom = opts.initial; has_presented_ = false; return Status{}; }
    void close() override { has_presented_ = false; }

    Status upload_surface(std::unique_ptr<SurfaceBacking>& backing, const SurfaceDesc& desc,
                          const std::uint8_t* rgba_pixels, platform::Handle native_handle) override {
        auto* b = static_cast<HeadlessBacking*>(backing.get());
        if (!b) { auto c = std::make_unique<HeadlessBacking>(); b = c.get(); backing = std::move(c); }
        std::uint32_t row_bytes = 0; std::size_t need = 0;
        if (Status vs = validate_surface_upload(desc, rgba_pixels != nullptr, row_bytes, need); !vs.ok()) return vs;
        if (b->pixels.size() != need) { try { b->pixels.resize(need); } catch (...) { return Status{Code::os, 0, "headless alloc failed"}; } }
        b->width_px = desc.width_px; b->height_px = desc.height_px; b->stride = row_bytes;
        b->kind = desc.kind; b->handle = std::move(native_handle);
        if (rgba_pixels) {
            if (desc.format == PixelFormat::bgra8) swizzle_rgba_bgra(rgba_pixels, desc.stride, b->pixels.data(), row_bytes, desc.width_px, desc.height_px);
            else copy_rows_rgba(rgba_pixels, desc.stride, b->pixels.data(), row_bytes, desc.width_px, desc.height_px);
        }
        return Status{};
    }

    Status present_surface(const SurfaceBacking* backing, const SurfaceDesc& desc, const WindowGeometry&, bool) override {
        if (!backing || desc.width_px == 0 || desc.height_px == 0) return Status{Code::invalid, 0, "headless present: empty backing"};
        has_presented_ = true;
        return Status{};
    }
    void clear_surface() noexcept override { has_presented_ = false; }
    Status poll_events(WindowEvent*, std::size_t, std::size_t& out_count, WindowGeometry&) override { out_count = 0; return Status{}; }
    Status readback(const SurfaceBacking* backing, const SurfaceDesc& desc, std::uint32_t& out_w, std::uint32_t& out_h, std::vector<std::uint8_t>& out_rgba) override {
        const auto* b = static_cast<const HeadlessBacking*>(backing);
        if (!has_presented_ || !b) return Status{Code::not_found, 0, "readback: nothing presented"};
        const std::size_t need = static_cast<std::size_t>(desc.width_px) * desc.height_px * 4u;
        if (desc.width_px == 0 || desc.height_px == 0 || b->width_px != desc.width_px || b->height_px != desc.height_px ||
            b->pixels.size() < need) {
            return Status{Code::invalid, 0, "readback: dimension mismatch"};
        }
        out_w = desc.width_px; out_h = desc.height_px; out_rgba.assign(b->pixels.begin(), b->pixels.begin() + static_cast<std::ptrdiff_t>(need));
        return Status{};
    }

private:
    bool has_presented_ = false;
};

}  // namespace

std::unique_ptr<BackendHost> make_headless_backend_host() { return std::make_unique<HeadlessHost>(); }
#if !defined(__APPLE__) && !defined(_WIN32) && (!defined(__linux__) || defined(__ANDROID__))
std::unique_ptr<BackendHost> make_backend_host() { return std::make_unique<HeadlessHost>(); }
#endif

}  // namespace nexus::core::window
