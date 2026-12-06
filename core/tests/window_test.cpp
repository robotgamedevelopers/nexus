// Tests of core/window (nexus core, layer 8):
//   unit       surface ring lifecycle, pixel readback (native kind + shm fallback), atomic frame-boundary swap,
//              crash/hang preservation, resize stretch preservation, rescue chord zero-leak, and 10,000-frame
//              240 Hz zero-allocation verification.
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <vector>

#if defined(_WIN32)
#include <malloc.h>
#endif

#include "check.h"
#include "window/window.h"

namespace iface = nexus::core::interface;
namespace platform = nexus::core::platform;
namespace win = nexus::core::window;

namespace {

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
constexpr bool kSanitizedBuild = true;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
constexpr bool kSanitizedBuild = true;
#else
constexpr bool kSanitizedBuild = false;
#endif
#else
constexpr bool kSanitizedBuild = false;
#endif

thread_local int tl_alloc_depth = 0;
thread_local std::uint64_t tl_alloc_count = 0;

struct AllocScope {
    AllocScope() { ++tl_alloc_depth; }
    ~AllocScope() { --tl_alloc_depth; }
    static void reset() { tl_alloc_count = 0; }
    static std::uint64_t read() { return tl_alloc_count; }
};

void phase(const char* name) {
    std::printf("-- %s\n", name);
    std::fflush(stdout);
}

std::vector<std::uint8_t> solid_rgba(std::uint32_t w, std::uint32_t h,
                                     std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
    std::vector<std::uint8_t> out(static_cast<std::size_t>(w) * h * 4u);
    for (std::size_t i = 0; i < out.size(); i += 4u) {
        out[i + 0u] = r; out[i + 1u] = g; out[i + 2u] = b; out[i + 3u] = a;
    }
    return out;
}

iface::SurfaceKind native_kind_for_os() {
#if defined(__APPLE__)
    return iface::SurfaceKind::iosurface;
#elif defined(_WIN32)
    return iface::SurfaceKind::dxgi;
#elif defined(__linux__) && !defined(__ANDROID__)
    return iface::SurfaceKind::dma_buf;
#else
    return iface::SurfaceKind::shm;
#endif
}

}  // namespace

#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
#if defined(__has_feature)
#if !__has_feature(address_sanitizer) && !__has_feature(thread_sanitizer) && !__has_feature(memory_sanitizer)
#define NEXUS_WINDOW_HOOK_NEW 1
#endif
#else
#define NEXUS_WINDOW_HOOK_NEW 1
#endif
#endif

#if defined(NEXUS_WINDOW_HOOK_NEW)
namespace {
void* win_malloc(std::size_t sz) {
    if (tl_alloc_depth > 0) ++tl_alloc_count;
    void* p = std::malloc(sz == 0 ? 1 : sz);
    if (!p) throw std::bad_alloc();
    return p;
}
void* win_malloc_nothrow(std::size_t sz) noexcept {
    if (tl_alloc_depth > 0) ++tl_alloc_count;
    return std::malloc(sz == 0 ? 1 : sz);
}
void* win_aligned_malloc(std::size_t sz, std::align_val_t align) {
    std::size_t a = static_cast<std::size_t>(align);
    if (a < sizeof(void*)) a = sizeof(void*);
    if (tl_alloc_depth > 0) ++tl_alloc_count;
#if defined(_WIN32)
    void* p = _aligned_malloc(sz == 0 ? 1 : sz, a);
    if (!p) throw std::bad_alloc();
    return p;
#else
    void* p = nullptr;
    if (::posix_memalign(&p, a, sz == 0 ? 1 : sz) != 0) throw std::bad_alloc();
    return p;
#endif
}
}  // namespace
void* operator new(std::size_t sz) { return win_malloc(sz); }
void* operator new[](std::size_t sz) { return win_malloc(sz); }
void* operator new(std::size_t sz, const std::nothrow_t&) noexcept { return win_malloc_nothrow(sz); }
void* operator new[](std::size_t sz, const std::nothrow_t&) noexcept { return win_malloc_nothrow(sz); }
void* operator new(std::size_t sz, std::align_val_t al) { return win_aligned_malloc(sz, al); }
void* operator new[](std::size_t sz, std::align_val_t al) { return win_aligned_malloc(sz, al); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { std::free(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { std::free(p); }
void operator delete(void* p, std::align_val_t) noexcept {
#if defined(_WIN32)
    _aligned_free(p);
#else
    std::free(p);
#endif
}
void operator delete[](void* p, std::align_val_t) noexcept {
#if defined(_WIN32)
    _aligned_free(p);
#else
    std::free(p);
#endif
}
void operator delete(void* p, std::size_t, std::align_val_t al) noexcept { ::operator delete(p, al); }
void operator delete[](void* p, std::size_t, std::align_val_t al) noexcept { ::operator delete[](p, al); }
#endif

namespace {

void test_geometry_and_refusals() {
    phase("test_geometry_and_refusals");
    win::Presenter p;
    iface::FrameTick tick{};
    CHECK_REFUSED(p.tick_frame(tick), platform::Code::closed);
    CHECK_REFUSED(p.activate_initial(1), platform::Code::closed);

    win::WindowOptions bad;
    bad.initial = {0, 720, 1.0f, {}, true};
    CHECK_REFUSED(p.open(bad), platform::Code::invalid);

    bad.initial = {640, 480, 0.0f, {}, true};
    CHECK_REFUSED(p.open(bad), platform::Code::invalid);

    bad.initial = {640, 480, std::numeric_limits<float>::quiet_NaN(), {}, true};
    CHECK_REFUSED(p.open(bad), platform::Code::invalid);

    bad.initial = {640, 480, 1.0f, {-1.0f, 0.0f, 0.0f, 0.0f}, true};
    CHECK_REFUSED(p.open(bad), platform::Code::invalid);

    win::WindowOptions opts;
    opts.headless = true;
    opts.initial = {320, 240, 2.0f, {10.0f, 0.0f, 0.0f, 0.0f}, true};
    CHECK_OK(p.open(opts));
    CHECK(p.is_open());
    CHECK_REFUSED(p.activate_initial(0), platform::Code::invalid);
    CHECK_REFUSED(p.submit_surface(1, {1, 320, 240, 2.0f, iface::SurfaceKind::shm, 100, win::PixelFormat::rgba8}, nullptr),
                  platform::Code::invalid);
    p.close();
    CHECK(!p.is_open());
}

void test_surface_ring_and_pixel_readback() {
    phase("test_surface_ring_and_pixel_readback");
    for (int mode = 0; mode < 2; ++mode) {
        win::Presenter p;
        win::WindowOptions opts;
        opts.headless = (mode == 0);
        opts.initial = {16, 16, 1.0f, {}, true};
        CHECK_OK(p.open(opts));
        std::printf("  backend[%d]=%s native=%d\n", mode, win::backend_name(p.backend()),
                    p.has_native_display() ? 1 : 0);
        CHECK_OK(p.activate_initial(1));

        // 1. Upload native surface kind + verify pixel readback after frame commit.
        auto px_red = solid_rgba(16, 16, 0xE1u, 0x22u, 0x33u, 0xFFu);
        auto px_green = solid_rgba(16, 16, 0x12u, 0xDAu, 0x44u, 0xFFu);
        auto px_blue = solid_rgba(16, 16, 0x10u, 0x30u, 0xF0u, 0xFFu);

        CHECK_OK(p.submit_surface(1, {1, 16, 16, 1.0f, native_kind_for_os(), 64, win::PixelFormat::rgba8}, px_red.data()));
        iface::FrameTick tick{};
        CHECK_OK(p.tick_frame(tick));
        CHECK(tick.frame_number == 1 && p.snapshot().presented_frame == 1);

        std::uint32_t rw = 0, rh = 0;
        std::vector<std::uint8_t> rb;
        CHECK_OK(p.readback_presented(rw, rh, rb));
        CHECK(rw == 16 && rh == 16 && rb == px_red);

        // Submit multiple unpresented frames rapidly -> recycles free slots without clobbering presented frame 1.
        CHECK_OK(p.submit_surface(1, {2, 16, 16, 1.0f, native_kind_for_os(), 64, win::PixelFormat::rgba8}, px_green.data()));
        CHECK_OK(p.submit_surface(1, {3, 16, 16, 1.0f, iface::SurfaceKind::shm, 64, win::PixelFormat::rgba8}, px_blue.data()));
        CHECK(p.snapshot().presented_frame == 1);
        CHECK_OK(p.readback_presented(rw, rh, rb));
        CHECK(rb == px_red);

        // Next frame boundary presents newest committed SHM fallback surface (frame 3 = blue).
        CHECK_OK(p.tick_frame(tick));
        CHECK(p.snapshot().presented_frame == 3);
        CHECK_OK(p.readback_presented(rw, rh, rb));
        CHECK(rb == px_blue);
    }
}

void test_atomic_swap_crash_hang_and_resize() {
    phase("test_atomic_swap_crash_hang_and_resize");
    win::Presenter p;
    win::WindowOptions opts;
    opts.headless = true;
    opts.initial = {32, 32, 1.0f, {}, true};
    CHECK_OK(p.open(opts));
    CHECK_OK(p.activate_initial(1));

    auto px1 = solid_rgba(32, 32, 0xAAu, 0x11u, 0x22u, 0xFFu);
    auto px2 = solid_rgba(32, 32, 0x33u, 0xBBu, 0x44u, 0xFFu);
    CHECK_OK(p.submit_surface(1, {10, 32, 32, 1.0f, iface::SurfaceKind::shm, 128, win::PixelFormat::rgba8}, px1.data()));
    iface::FrameTick tick{};
    CHECK_OK(p.tick_frame(tick));
    CHECK(p.snapshot().presented_owner == 1 && p.snapshot().presented_frame == 10);

    // Swap to candidate 2: before candidate renders its first frame, old owner 1 stays live across ticks (0 blank).
    CHECK_OK(p.request_swap(2));
    for (int i = 0; i < 3; ++i) {
        CHECK_OK(p.tick_frame(tick));
        auto s = p.snapshot();
        CHECK(s.presented_owner == 1 && s.swap_pending && !s.blank_on_swap);
    }

    // Candidate 2 submits frame 1 -> switches cleanly at next frame boundary.
    CHECK_OK(p.submit_surface(2, {1, 32, 32, 1.0f, iface::SurfaceKind::shm, 128, win::PixelFormat::rgba8}, px2.data()));
    CHECK_OK(p.tick_frame(tick));
    {
        auto s = p.snapshot();
        CHECK(s.presented_owner == 2 && s.active_owner == 2 && !s.swap_pending && s.switch_count == 1);
    }
    std::uint32_t rw = 0, rh = 0;
    std::vector<std::uint8_t> rb;
    CHECK_OK(p.readback_presented(rw, rh, rb));
    CHECK(rb == px2);

    // Candidate 2 crashes/hangs: last finished surface remains visible until rollback switches back to 1.
    CHECK_OK(p.notify_owner_fault(2, false));
    CHECK(p.snapshot().presented_owner == 2 && !p.snapshot().crash_dropped);
    CHECK_OK(p.readback_presented(rw, rh, rb));
    CHECK(rb == px2);

    CHECK_OK(p.rollback_to(1));
    CHECK(p.snapshot().presented_owner == 1 && p.snapshot().active_owner == 1);
    CHECK_OK(p.readback_presented(rw, rh, rb));
    CHECK(rb == px1);

    // Window resize stretches existing 32x32 surface until owner 1 renders 64x48 matching surface.
    CHECK_OK(p.set_geometry({64, 48, 2.0f, {}, true}));
    CHECK(p.snapshot().stretched);
    CHECK_OK(p.readback_presented(rw, rh, rb));
    CHECK(rw == 32 && rh == 32 && rb == px1);

    auto px1_big = solid_rgba(64, 48, 0x77u, 0x88u, 0x99u, 0xFFu);
    CHECK_OK(p.submit_surface(1, {11, 64, 48, 2.0f, iface::SurfaceKind::shm, 256, win::PixelFormat::rgba8}, px1_big.data()));
    CHECK_OK(p.tick_frame(tick));
    CHECK(!p.snapshot().stretched);
    CHECK_OK(p.readback_presented(rw, rh, rb));
    CHECK(rw == 64 && rh == 48 && rb == px1_big);
}

void test_input_translation_and_rescue_chord() {
    phase("test_input_translation_and_rescue_chord");
    win::Presenter p;
    win::WindowOptions opts;
    opts.headless = true;
    opts.initial = {64, 64, 2.0f, {}, true};
    CHECK_OK(p.open(opts));
    CHECK_OK(p.activate_initial(1));
    auto px1 = solid_rgba(64, 64, 0x20u, 0x40u, 0x60u, 0xFFu);
    CHECK_OK(p.submit_surface(1, {1, 64, 64, 2.0f, iface::SurfaceKind::shm, 256, win::PixelFormat::rgba8}, px1.data()));
    iface::FrameTick tick{};
    CHECK_OK(p.tick_frame(tick));

    // Normal events round-trip into iface::Message without leaking.
    win::WindowEvent k_ev{};
    k_ev.kind = iface::InputKind::key_down;
    k_ev.modifiers = iface::mod::shift;
    k_ev.key_code = 0x00;
    k_ev.key_sym = 'A';
    CHECK_OK(p.inject_event(k_ev));

    win::WindowEvent ptr_ev{};
    ptr_ev.kind = iface::InputKind::scroll;
    ptr_ev.x = 12.5f;
    ptr_ev.y = 34.5f;
    ptr_ev.dx = 0.0f;
    ptr_ev.dy = -3.0f;
    CHECK_OK(p.inject_event(ptr_ev));

    iface::Message msg;
    msg.input.text.reserve(win::kInputTextMaxBytes);
    win::OwnerId target = 0;
    bool rescue_toggle = false;
    CHECK(p.pop_input(msg, target, rescue_toggle));
    CHECK(target == 1 && !rescue_toggle && msg.input.kind == iface::InputKind::key_down && msg.input.key_sym == 'A');
    std::vector<std::uint8_t> wire_bytes;
    CHECK_OK(iface::encode_message(msg, iface::kMaxFrameBytes, wire_bytes));

    CHECK(p.pop_input(msg, target, rescue_toggle));
    CHECK(target == 1 && !rescue_toggle && msg.input.kind == iface::InputKind::scroll && msg.input.dy == -3.0f);

    // Inject Cmd+Ctrl+Shift+R + trailing Text("R") + KeyUp('R'): ALL MUST BE INTERCEPTED & NEVER REACH APP!
    win::WindowEvent chord_down{};
    chord_down.kind = iface::InputKind::key_down;
    chord_down.modifiers = iface::mod::super | iface::mod::control | iface::mod::shift | iface::mod::caps_lock;
    chord_down.key_code = win::mac_keycode_for_ascii('R');
    chord_down.key_sym = 'R';
    CHECK_OK(p.inject_event(chord_down));

    win::WindowEvent chord_text{};
    chord_text.kind = iface::InputKind::text;
    chord_text.text[0] = 'R';
    chord_text.text_len = 1;
    CHECK_OK(p.inject_event(chord_text));

    win::WindowEvent chord_up = chord_down;
    chord_up.kind = iface::InputKind::key_up;
    CHECK_OK(p.inject_event(chord_up));

    // Also inject PC rescue chord Ctrl+Alt+Shift+R while rescue is active -> toggles back cleanly!
    win::WindowEvent pc_down{};
    pc_down.kind = iface::InputKind::key_down;
    pc_down.modifiers = iface::mod::alt | iface::mod::control | iface::mod::shift;
    pc_down.key_sym = 'r';
    CHECK_OK(p.inject_event(pc_down));

    // 1st pop intercepts Cmd+Ctrl+Shift+R -> enters rescue, returns false + rescue_toggle=true.
    CHECK(!p.pop_input(msg, target, rescue_toggle));
    CHECK(rescue_toggle && p.snapshot().rescue_active && p.snapshot().presented_owner == win::kRescueOwner);

    // Upload rescue terminal pixel buffer via Layer 8 SHM blit path & verify readback.
    auto px_rescue = solid_rgba(64, 64, 0xFFu, 0x80u, 0x00u, 0xFFu);
    CHECK_OK(p.submit_rescue_rgba(64, 64, 256, px_rescue.data()));
    CHECK_OK(p.tick_frame(tick));
    std::uint32_t rw = 0, rh = 0;
    std::vector<std::uint8_t> rb;
    CHECK_OK(p.readback_presented(rw, rh, rb));
    CHECK(rb == px_rescue);

    // Trailing text('R') + key_up('R') swallowed transparently ahead of pc_down toggle!
    CHECK(!p.pop_input(msg, target, rescue_toggle));
    CHECK(rescue_toggle && !p.snapshot().rescue_active && p.snapshot().presented_owner == 1);
    CHECK(!p.pop_input(msg, target, rescue_toggle));
    CHECK(!p.snapshot().rescue_leaked && p.snapshot().rescue_intercept_count == 2);
}

void test_zero_alloc_10000_frames_240hz() {
    phase("test_zero_alloc_10000_frames_240hz");
    win::Presenter p;
    win::WindowOptions opts;
    opts.headless = true;
    opts.initial = {64, 64, 2.0f, {}, true};
    CHECK_OK(p.open(opts));
    CHECK_OK(p.activate_initial(1));

    auto px_a = solid_rgba(64, 64, 0x11u, 0x22u, 0x33u, 0xFFu);
    auto px_b = solid_rgba(64, 64, 0x44u, 0x55u, 0x66u, 0xFFu);
    const auto kind = native_kind_for_os();

    iface::Message msg;
    msg.input.text.reserve(win::kInputTextMaxBytes);
    iface::FrameTick tick{};
    win::WindowEvent move_ev{};
    move_ev.kind = iface::InputKind::pointer_move;
    move_ev.x = 10.0f;
    move_ev.y = 20.0f;
    win::WindowEvent txt_ev{};
    txt_ev.kind = iface::InputKind::text;
    txt_ev.text[0] = 'x';
    txt_ev.text_len = 1;

    // Warm up all 3 slots in owner stream 1 so backing buffers are already allocated.
    for (int w = 1; w <= 6; ++w) {
        const auto& src = (w & 1) ? px_a : px_b;
        CHECK_OK(p.submit_surface(1, {static_cast<std::uint64_t>(w), 64, 64, 2.0f, kind, 256, win::PixelFormat::rgba8}, src.data()));
        CHECK_OK(p.inject_event(move_ev));
        CHECK_OK(p.inject_event(txt_ev));
        CHECK_OK(p.tick_frame(tick));
        win::OwnerId tgt = 0;
        bool tog = false;
        while (p.pop_input(msg, tgt, tog)) {}
    }

    bool ok = true;
    AllocScope::reset();
    {
        AllocScope scope;
        for (int f = 1; f <= 10000; ++f) {
            const auto& src = (f & 1) ? px_a : px_b;
            if (!p.submit_surface(1, {static_cast<std::uint64_t>(f + 6), 64, 64, 2.0f, kind, 256, win::PixelFormat::rgba8},
                                  src.data()).ok()) ok = false;
            move_ev.x = static_cast<float>(f & 127);
            if (!p.inject_event(move_ev).ok()) ok = false;
            if (!p.inject_event(txt_ev).ok()) ok = false;
            if (!p.tick_frame(tick).ok()) ok = false;
            win::OwnerId tgt = 0;
            bool tog = false;
            int drained = 0;
            while (p.pop_input(msg, tgt, tog)) ++drained;
            if (drained != 2) ok = false;
        }
    }
    const std::uint64_t allocs = AllocScope::read();
    std::printf("  10000 frames (240Hz steady-state): allocs=%llu\n", static_cast<unsigned long long>(allocs));
    CHECK(ok);
    if (!kSanitizedBuild) CHECK(allocs == 0);
}

}  // namespace

int main() {
    test_geometry_and_refusals();
    test_surface_ring_and_pixel_readback();
    test_atomic_swap_crash_hang_and_resize();
    test_input_translation_and_rescue_chord();
    test_zero_alloc_10000_frames_240hz();
    return check::finish("window");
}
