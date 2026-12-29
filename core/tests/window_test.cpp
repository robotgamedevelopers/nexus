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
#include <utility>
#include <vector>

#if defined(_WIN32)
#include <malloc.h>
#endif

#include "check.h"
#include "overlay_fake.h"
#include "window/internal.h"
#if defined(__linux__) && !defined(__ANDROID__)
#include <fcntl.h>
#include <linux/magic.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <atomic>
#include <string>
#include <thread>
#endif
#include "window/secure_input.h"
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

struct FaultControl {
    bool fail_present = false;
    bool inject_geom = false;
    win::WindowGeometry next_geom{};
    win::BackendKind backend_kind = win::BackendKind::headless;
    std::uint64_t present_attempts = 0;
    std::uint64_t present_calls = 0;
    win::WindowGeometry last_present_geom{};
    win::Overlay* overlay = nullptr;  // driven as window/apple.mm drives it
    bool press_hotkey = false;        // in the next tick's events
    double now = 0;                   // the overlay's clock
};

class MockBackendHost final : public win::BackendHost {
public:
    MockBackendHost(std::unique_ptr<win::BackendHost> inner, FaultControl* ctrl)
        : inner_(std::move(inner)), ctrl_(ctrl) {}
    win::BackendKind kind() const noexcept override { return ctrl_ ? ctrl_->backend_kind : inner_->kind(); }
    bool has_native_display() const noexcept override { return inner_->has_native_display(); }
    win::Status open(const win::WindowOptions& opts, win::WindowGeometry& in_out_geom) override {
        return inner_->open(opts, in_out_geom);
    }
    void close() override { inner_->close(); }
    win::Status upload_surface(std::unique_ptr<win::SurfaceBacking>& backing, const win::SurfaceDesc& desc,
                               const std::uint8_t* rgba_pixels, platform::Handle native_handle) override {
        return inner_->upload_surface(backing, desc, rgba_pixels, std::move(native_handle));
    }
    win::Status present_surface(const win::SurfaceBacking* backing, const win::SurfaceDesc& desc,
                                const win::WindowGeometry& geom, bool stretch) override {
        if (ctrl_) ++ctrl_->present_attempts;
        if (ctrl_ && ctrl_->fail_present) return win::Status{win::Code::os, 0, "injected present failure"};
        win::Status st = inner_->present_surface(backing, desc, geom, stretch);
        if (st.ok() && ctrl_) {
            ++ctrl_->present_calls;
            ctrl_->last_present_geom = geom;
        }
        return st;
    }
    void clear_surface() noexcept override { inner_->clear_surface(); }
    win::Status poll_events(win::WindowEvent* out, std::size_t cap, std::size_t& out_count,
                            win::WindowGeometry& in_out_geom) override {
        win::Status st = inner_->poll_events(out, cap, out_count, in_out_geom);
        if (st.ok() && ctrl_ && ctrl_->inject_geom) {
            in_out_geom = ctrl_->next_geom;
            ctrl_->inject_geom = false;
        }
        if (ctrl_ && ctrl_->overlay) {
            if (std::exchange(ctrl_->press_hotkey, false)) ctrl_->overlay->hotkey(ctrl_->now);
            ctrl_->overlay->frame(ctrl_->now += 0.01);
        }
        return st;
    }
    bool wants_frames() const noexcept override { return !ctrl_ || !ctrl_->overlay || ctrl_->overlay->visible(); }
    void tick_begins(std::uint64_t tick) noexcept override { if (ctrl_ && ctrl_->overlay) ctrl_->overlay->begin_tick(tick); }
    void frame_shown(std::uint64_t answers) override { if (ctrl_ && ctrl_->overlay) ctrl_->overlay->frame_ready(answers, ctrl_->now); }
    win::Status readback(const win::SurfaceBacking* backing, const win::SurfaceDesc& desc,
                         std::uint32_t& out_w, std::uint32_t& out_h, std::vector<std::uint8_t>& out_rgba) override {
        return inner_->readback(backing, desc, out_w, out_h, out_rgba);
    }

private:
    std::unique_ptr<win::BackendHost> inner_;
    FaultControl* ctrl_;
};

win::WindowEvent make_rescue_chord(iface::InputKind kind, bool repeated = false) {
    win::WindowEvent ev{};
    ev.kind = kind;
    ev.modifiers = iface::mod::super | iface::mod::control | iface::mod::shift;
    ev.key_code = win::mac_keycode_for_ascii('R');
    ev.key_sym = 'R';
    ev.repeated = repeated;
    return ev;
}

win::OwnerId pop_one_normal_target(win::Presenter& p, iface::Message& scratch) {
    win::WindowEvent ev{};
    ev.kind = iface::InputKind::key_down;
    ev.key_sym = 'k';
    if (!p.inject_event(ev).ok()) return 9999;
    win::OwnerId target = 9999;
    bool tog = true;
    if (!p.pop_input(scratch, target, tog) || tog) return 9999;
    return target;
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

    win::WindowEvent paste{};
    paste.kind = iface::InputKind::text;
    paste.paste_text = std::string(96, 'x') + "\nemoji: \xF0\x9F\x8C\xB1";
    CHECK_OK(p.inject_event(paste));
    CHECK_OK(p.inject_event(k_ev));
    CHECK(p.pop_input(msg, target, rescue_toggle));
    CHECK(target == 1 && !rescue_toggle && msg.input.kind == iface::InputKind::text &&
          msg.input.modifiers == 0 && msg.input.text == paste.paste_text);
    CHECK_OK(iface::encode_message(msg, iface::kMaxFrameBytes, wire_bytes));
    iface::Message decoded;
    CHECK_OK(iface::decode_message(wire_bytes.data(), wire_bytes.size(), decoded));
    CHECK(decoded.input.text == paste.paste_text);
    CHECK(p.pop_input(msg, target, rescue_toggle));
    CHECK(msg.input.text.empty());

    // A paste with everything a clipboard can hold, its image's file sent with the message; the next event carries none.
    win::WindowEvent whole{};
    whole.kind = iface::InputKind::paste;
    whole.paste_text = "words";
    whole.files = {"/tmp/a b.png"};
    nexus::core::platform::Handle image, image_far;
    CHECK_OK(nexus::core::platform::local_pair(image, image_far));
    whole.image = std::make_shared<nexus::core::platform::Handle>(std::move(image));
    whole.image_bytes = 3;
    CHECK_OK(p.inject_event(whole));
    win::WindowEvent click{};
    click.kind = iface::InputKind::pointer_down;
    click.clicks = 2;
    CHECK_OK(p.inject_event(click));
    CHECK(p.pop_input(msg, target, rescue_toggle));
    CHECK(msg.input.kind == iface::InputKind::paste && msg.input.text == "words" && msg.input.files == whole.files &&
          msg.input.image_bytes == 3 && msg.handle.valid());
    CHECK(p.pop_input(msg, target, rescue_toggle));
    CHECK(msg.input.kind == iface::InputKind::pointer_down && msg.input.clicks == 2 && msg.input.files.empty() &&
          msg.input.image_bytes == 0 && !msg.handle.valid());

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
    paste.kind = iface::InputKind::paste;
    CHECK_OK(p.inject_event(paste));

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

    // Trailing chord events and clipboard text stay out of the rescue terminal.
    CHECK(!p.pop_input(msg, target, rescue_toggle));
    CHECK(rescue_toggle && !p.snapshot().rescue_active && p.snapshot().presented_owner == 1);
    CHECK(!p.pop_input(msg, target, rescue_toggle));
    CHECK(!p.snapshot().rescue_leaked && p.snapshot().rescue_intercept_count == 2);
    // core.md M12: is_platform_rescue_chord must match interface::is_rescue_chord on extra modifiers
    // and fail-closed on invalid custom RescueChord (so presenter never forwards a chord that Session::send refuses).
    {
        iface::RescueChord custom{};
        win::WindowEvent extra_mod{};
        extra_mod.kind = iface::InputKind::key_down;
        extra_mod.modifiers = custom.modifiers | iface::mod::super;
        extra_mod.key_code = custom.key_code;
        extra_mod.key_sym = custom.key_sym;
        CHECK(win::is_platform_rescue_chord(extra_mod, custom, false));

        iface::RescueChord invalid_chord{};
        invalid_chord.modifiers = 0;
        invalid_chord.key_code = 0;
        invalid_chord.key_sym = 0;
        win::WindowEvent any_key{};
        any_key.kind = iface::InputKind::key_down;
        any_key.key_sym = 'a';
        CHECK(win::is_platform_rescue_chord(any_key, invalid_chord, false));
    }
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

void test_present_failure_atomicity() {
    phase("test_present_failure_atomicity");
    FaultControl ctrl;
    win::Presenter p;
    win::WindowOptions opts;
    opts.headless = true;
    opts.initial = {16, 16, 1.0f, {}, true};
    CHECK_OK(p.open_with_host(opts, std::make_unique<MockBackendHost>(win::make_headless_backend_host(), &ctrl)));
    CHECK_OK(p.activate_initial(1));

    auto px_a = solid_rgba(16, 16, 0xAAu, 0x10u, 0x20u, 0xFFu);
    auto px_b = solid_rgba(16, 16, 0x10u, 0xBBu, 0x30u, 0xFFu);
    auto px_r = solid_rgba(16, 16, 0xF0u, 0x70u, 0x10u, 0xFFu);
    iface::Message scratch;
    scratch.input.text.reserve(win::kInputTextMaxBytes);
    iface::FrameTick tick{};
    std::uint32_t rw = 0, rh = 0;
    std::vector<std::uint8_t> rb;

    // Initial frame present failure keeps presented_owner at 0.
    CHECK_OK(p.submit_surface(1, {1, 16, 16, 1.0f, iface::SurfaceKind::shm, 64, win::PixelFormat::rgba8}, px_a.data()));
    ctrl.fail_present = true;
    CHECK_REFUSED(p.tick_frame(tick), platform::Code::os);
    CHECK(p.snapshot().presented_owner == 0 && p.snapshot().active_owner == 1);
    ctrl.fail_present = false;
    CHECK_OK(p.tick_frame(tick));
    CHECK(p.snapshot().presented_owner == 1 && p.snapshot().active_owner == 1);

    // 1. Candidate swap failure in tick_frame preserves owner 1, frame, input routing, and pixels.
    CHECK_OK(p.request_swap(2));
    CHECK_OK(p.submit_surface(2, {2, 16, 16, 1.0f, iface::SurfaceKind::shm, 64, win::PixelFormat::rgba8}, px_b.data()));
    ctrl.fail_present = true;
    CHECK_REFUSED(p.tick_frame(tick), platform::Code::os);
    {
        const auto s = p.snapshot();
        CHECK(s.active_owner == 1 && s.presented_owner == 1 && s.pending_owner == 2 && s.swap_pending && s.switch_count == 0);
    }
    CHECK(pop_one_normal_target(p, scratch) == 1);
    CHECK_OK(p.readback_presented(rw, rh, rb));
    CHECK(rb == px_a);
    ctrl.fail_present = false;
    CHECK_OK(p.tick_frame(tick));
    CHECK(p.snapshot().presented_owner == 2 && p.snapshot().active_owner == 2 && p.snapshot().switch_count == 1);

    // 2. rollback_to failure preserves owner 2, switch_count, input routing, and pixels.
    ctrl.fail_present = true;
    CHECK_REFUSED(p.rollback_to(1), platform::Code::os);
    {
        const auto s = p.snapshot();
        CHECK(s.active_owner == 2 && s.presented_owner == 2 && s.switch_count == 1);
    }
    CHECK(pop_one_normal_target(p, scratch) == 2);
    CHECK_OK(p.readback_presented(rw, rh, rb));
    CHECK(rb == px_b);

    // 3. Rescue entry failure (both enter_rescue() and chord toggle) preserves owner 2 and pixels.
    CHECK_OK(p.submit_rescue_rgba(16, 16, 64, px_r.data()));
    CHECK_REFUSED(p.enter_rescue(), platform::Code::os);
    CHECK(!p.snapshot().rescue_active && p.snapshot().active_owner == 2 && p.snapshot().presented_owner == 2);
    CHECK(pop_one_normal_target(p, scratch) == 2);
    CHECK_OK(p.readback_presented(rw, rh, rb));
    CHECK(rb == px_b);

    CHECK_OK(p.inject_event(make_rescue_chord(iface::InputKind::key_down)));
    win::OwnerId tgt = 0; bool tog = false;
    CHECK(!p.pop_input(scratch, tgt, tog));
    CHECK(!tog && !p.snapshot().rescue_active && p.snapshot().presented_owner == 2);
    CHECK_OK(p.readback_presented(rw, rh, rb));
    CHECK(rb == px_b);

    ctrl.fail_present = false;
    CHECK_OK(p.enter_rescue());
    CHECK(p.snapshot().rescue_active && p.snapshot().presented_owner == win::kRescueOwner);
    CHECK_OK(p.readback_presented(rw, rh, rb));
    CHECK(rb == px_r);

    // 4. Rescue exit failure (both exit_rescue() and chord toggle) preserves rescue ownership and pixels.
    ctrl.fail_present = true;
    CHECK_REFUSED(p.exit_rescue(2), platform::Code::os);
    CHECK(p.snapshot().rescue_active && p.snapshot().active_owner == win::kRescueOwner &&
          p.snapshot().presented_owner == win::kRescueOwner);
    CHECK(pop_one_normal_target(p, scratch) == win::kRescueOwner);
    CHECK_OK(p.readback_presented(rw, rh, rb));
    CHECK(rb == px_r);

    CHECK_OK(p.inject_event(make_rescue_chord(iface::InputKind::key_down)));
    CHECK(!p.pop_input(scratch, tgt, tog));
    CHECK(!tog && p.snapshot().rescue_active && p.snapshot().presented_owner == win::kRescueOwner);
    CHECK_OK(p.readback_presented(rw, rh, rb));
    CHECK(rb == px_r);

    ctrl.fail_present = false;
    CHECK_OK(p.inject_event(make_rescue_chord(iface::InputKind::key_down)));
    CHECK(!p.pop_input(scratch, tgt, tog));
    CHECK(tog && !p.snapshot().rescue_active && p.snapshot().presented_owner == 2);
    CHECK_OK(p.readback_presented(rw, rh, rb));
    CHECK(rb == px_b);
}

void test_rescue_preserves_pre_rescue_owner_and_ignores_repeats() {
    phase("test_rescue_preserves_pre_rescue_owner_and_ignores_repeats");
    win::Presenter p;
    win::WindowOptions opts;
    opts.headless = true;
    opts.initial = {16, 16, 1.0f, {}, true};
    CHECK_OK(p.open(opts));
    CHECK_OK(p.activate_initial(1));

    auto px_a = solid_rgba(16, 16, 0xC1u, 0x11u, 0x22u, 0xFFu);
    auto px_b = solid_rgba(16, 16, 0x11u, 0xC2u, 0x33u, 0xFFu);
    CHECK_OK(p.submit_surface(1, {1, 16, 16, 1.0f, iface::SurfaceKind::shm, 64, win::PixelFormat::rgba8}, px_a.data()));
    iface::FrameTick tick{};
    CHECK_OK(p.tick_frame(tick));

    // Swap A(1) -> B(2) while A stays alive & warm in probation.
    CHECK_OK(p.request_swap(2));
    CHECK_OK(p.submit_surface(2, {2, 16, 16, 1.0f, iface::SurfaceKind::shm, 64, win::PixelFormat::rgba8}, px_b.data()));
    CHECK_OK(p.tick_frame(tick));
    CHECK(p.snapshot().active_owner == 2 && p.snapshot().presented_owner == 2);

    // 1 physical press + 5 key repeats + key release = exactly 1 transition (into rescue).
    iface::Message msg;
    msg.input.text.reserve(win::kInputTextMaxBytes);
    win::OwnerId target = 0;
    bool rescue_toggle = false;

    CHECK_OK(p.inject_event(make_rescue_chord(iface::InputKind::key_down, false)));
    for (int rep = 0; rep < 5; ++rep) {
        CHECK_OK(p.inject_event(make_rescue_chord(iface::InputKind::key_down, true)));
        win::WindowEvent txt{};
        txt.kind = iface::InputKind::text;
        txt.text[0] = 'R';
        txt.text_len = 1;
        CHECK_OK(p.inject_event(txt));
    }
    CHECK_OK(p.inject_event(make_rescue_chord(iface::InputKind::key_up, false)));
    win::WindowEvent after_ev{};
    after_ev.kind = iface::InputKind::key_down;
    after_ev.key_sym = 'z';
    CHECK_OK(p.inject_event(after_ev));

    CHECK(!p.pop_input(msg, target, rescue_toggle));
    CHECK(rescue_toggle && p.snapshot().rescue_active && p.snapshot().presented_owner == win::kRescueOwner);
    CHECK(p.pop_input(msg, target, rescue_toggle));
    CHECK(!rescue_toggle && target == win::kRescueOwner && msg.input.key_sym == 'z');
    CHECK(p.snapshot().rescue_active && p.snapshot().rescue_intercept_count == 1 && !p.snapshot().rescue_leaked);

    // Chord exit returns to pre_rescue_owner_ B(2), never A(1), even with 5 repeats + release.
    CHECK_OK(p.inject_event(make_rescue_chord(iface::InputKind::key_down, false)));
    for (int rep = 0; rep < 5; ++rep) {
        CHECK_OK(p.inject_event(make_rescue_chord(iface::InputKind::key_down, true)));
    }
    CHECK_OK(p.inject_event(make_rescue_chord(iface::InputKind::key_up, false)));
    CHECK(!p.pop_input(msg, target, rescue_toggle));
    CHECK(rescue_toggle && !p.snapshot().rescue_active && p.snapshot().active_owner == 2 && p.snapshot().presented_owner == 2);
    CHECK(!p.pop_input(msg, target, rescue_toggle));
    CHECK(!rescue_toggle && !p.snapshot().rescue_active && p.snapshot().presented_owner == 2 &&
          p.snapshot().rescue_intercept_count == 2 && !p.snapshot().rescue_leaked);
    std::uint32_t rw = 0, rh = 0;
    std::vector<std::uint8_t> rb;
    CHECK_OK(p.readback_presented(rw, rh, rb));
    CHECK(rb == px_b);

    // If pre_rescue_owner_ B(2) dies while in rescue, chord toggle stays in rescue (never jumps to A(1)).
    CHECK_OK(p.inject_event(make_rescue_chord(iface::InputKind::key_down, false)));
    CHECK(!p.pop_input(msg, target, rescue_toggle));
    CHECK(rescue_toggle && p.snapshot().rescue_active);
    CHECK_OK(p.notify_owner_fault(2, false));

    CHECK_OK(p.inject_event(make_rescue_chord(iface::InputKind::key_down, false)));
    CHECK_OK(p.inject_event(after_ev));
    CHECK(p.pop_input(msg, target, rescue_toggle));
    CHECK(!rescue_toggle && target == win::kRescueOwner && msg.input.key_sym == 'z' &&
          p.snapshot().rescue_active && p.snapshot().presented_owner == win::kRescueOwner);

    // Explicit fallback to A(1) exits rescue cleanly.
    CHECK_OK(p.exit_rescue(1));
    CHECK(!p.snapshot().rescue_active && p.snapshot().active_owner == 1 && p.snapshot().presented_owner == 1);
    CHECK_OK(p.readback_presented(rw, rh, rb));
    CHECK(rb == px_a);
}

void test_safe_area_insets_in_tick_frame() {
    phase("test_safe_area_insets_in_tick_frame");
    FaultControl ctrl;
    win::Presenter p;
    win::WindowOptions opts;
    opts.headless = true;
    opts.initial = {128, 96, 2.0f, {0.0f, 0.0f, 0.0f, 0.0f}, true};
    CHECK_OK(p.open_with_host(opts, std::make_unique<MockBackendHost>(win::make_headless_backend_host(), &ctrl)));
    CHECK_OK(p.activate_initial(1));
    auto px = solid_rgba(128, 96, 0x30u, 0x50u, 0x70u, 0xFFu);
    CHECK_OK(p.submit_surface(1, {1, 128, 96, 2.0f, iface::SurfaceKind::shm, 512, win::PixelFormat::rgba8}, px.data()));

    iface::FrameTick tick{};
    CHECK_OK(p.tick_frame(tick));

    iface::Message msg;
    msg.input.text.reserve(win::kInputTextMaxBytes);
    win::OwnerId tgt = 0;
    bool tog = false;

    const std::array<win::SafeAreaInsets, 4> cases{{
        {44.0f, 0.0f, 0.0f, 0.0f},
        {44.0f, 0.0f, 0.0f, 16.0f},
        {44.0f, 0.0f, 34.0f, 16.0f},
        {44.0f, 12.0f, 34.0f, 16.0f},
    }};
    for (const auto& ins : cases) {
        ctrl.next_geom = {128, 96, 2.0f, ins, true};
        ctrl.inject_geom = true;
        CHECK_OK(p.tick_frame(tick));
        const auto& g = p.geometry();
        CHECK(g.safe_area.top == ins.top && g.safe_area.right == ins.right &&
              g.safe_area.bottom == ins.bottom && g.safe_area.left == ins.left);
        CHECK(p.pop_input(msg, tgt, tog));
        CHECK(!tog && tgt == 1 && msg.input.kind == iface::InputKind::resize &&
              msg.input.width_px == 128 && msg.input.height_px == 96 && msg.input.scale == 2.0f);
        CHECK(!p.pop_input(msg, tgt, tog));
    }

    // Constant safe_area on subsequent tick produces no duplicate resize notification.
    CHECK_OK(p.tick_frame(tick));
    CHECK(!p.pop_input(msg, tgt, tog));
}

void test_cocoa_focus_changes_in_tick_frame() {
    phase("test_cocoa_focus_changes_in_tick_frame");
    FaultControl ctrl;
    ctrl.backend_kind = win::BackendKind::apple_cocoa;
    win::Presenter p;
    win::WindowOptions opts;
    CHECK_OK(p.open_with_host(opts, std::make_unique<MockBackendHost>(win::make_headless_backend_host(), &ctrl)));
    CHECK_OK(p.activate_initial(1));

    iface::FrameTick tick{};
    iface::Message msg{};
    win::OwnerId target = 0;
    bool rescue_toggle = false;
    CHECK_OK(p.tick_frame(tick));
    CHECK(!p.pop_input(msg, target, rescue_toggle));

    for (const bool focused : {false, true}) {
        ctrl.next_geom = p.geometry();
        ctrl.next_geom.focused = focused;
        ctrl.inject_geom = true;
        CHECK_OK(p.tick_frame(tick));
        CHECK(p.geometry().focused == focused);
        CHECK(p.pop_input(msg, target, rescue_toggle));
        CHECK(!rescue_toggle && target == 1 && msg.input.kind == iface::InputKind::focus &&
              msg.input.focused == focused);
        CHECK(!p.pop_input(msg, target, rescue_toggle));

        CHECK_OK(p.tick_frame(tick));
        CHECK(!p.pop_input(msg, target, rescue_toggle));
    }
}

void test_inset_only_present_failure_retries_without_duplicate_resize() {
    phase("test_inset_only_present_failure_retries_without_duplicate_resize");
    FaultControl ctrl;
    win::Presenter p;
    win::WindowOptions opts;
    opts.headless = true;
    opts.initial = {128, 96, 2.0f, {0.0f, 0.0f, 0.0f, 0.0f}, true};
    CHECK_OK(p.open_with_host(opts, std::make_unique<MockBackendHost>(win::make_headless_backend_host(), &ctrl)));
    CHECK_OK(p.activate_initial(1));
    auto px = solid_rgba(128, 96, 0x30u, 0x50u, 0x70u, 0xFFu);
    CHECK_OK(p.submit_surface(1, {1, 128, 96, 2.0f, iface::SurfaceKind::shm, 512, win::PixelFormat::rgba8}, px.data()));

    iface::FrameTick tick{};
    CHECK_OK(p.tick_frame(tick));
    CHECK(ctrl.present_attempts == 1 && ctrl.present_calls == 1 && ctrl.last_present_geom.safe_area.top == 0.0f);

    iface::Message msg;
    msg.input.text.reserve(win::kInputTextMaxBytes);
    win::OwnerId tgt = 0;
    bool tog = false;

    // Change only a safe_area inset while present_surface fails once: emits 1 resize event, leaves layout pending.
    ctrl.next_geom = {128, 96, 2.0f, {44.0f, 0.0f, 0.0f, 0.0f}, true};
    ctrl.inject_geom = true;
    ctrl.fail_present = true;
    CHECK_REFUSED(p.tick_frame(tick), platform::Code::os);
    CHECK(ctrl.present_attempts == 2 && ctrl.present_calls == 1 && ctrl.last_present_geom.safe_area.top == 0.0f);
    CHECK(p.geometry().safe_area.top == 44.0f);
    CHECK(p.pop_input(msg, tgt, tog));
    CHECK(!tog && tgt == 1 && msg.input.kind == iface::InputKind::resize &&
          msg.input.width_px == 128 && msg.input.height_px == 96 && msg.input.scale == 2.0f);
    CHECK(!p.pop_input(msg, tgt, tog));

    // Next tick with constant geometry and presentation unblocked delivers the new layout without a second resize.
    ctrl.fail_present = false;
    CHECK_OK(p.tick_frame(tick));
    CHECK(ctrl.present_attempts == 3 && ctrl.present_calls == 2);
    CHECK(ctrl.last_present_geom.width_px == 128 && ctrl.last_present_geom.height_px == 96 &&
          ctrl.last_present_geom.scale == 2.0f && ctrl.last_present_geom.safe_area.top == 44.0f &&
          ctrl.last_present_geom.safe_area.left == 0.0f && ctrl.last_present_geom.safe_area.bottom == 0.0f &&
          ctrl.last_present_geom.safe_area.right == 0.0f);
    CHECK(!p.pop_input(msg, tgt, tog));

    // Subsequent constant tick does not redundantly re-present or emit resize.
    CHECK_OK(p.tick_frame(tick));
    CHECK(ctrl.present_attempts == 3 && ctrl.present_calls == 2);
    CHECK(!p.pop_input(msg, tgt, tog));
}


void test_slice1_surface_bounds_and_last_frame_preservation() {
    phase("test_slice1_surface_bounds_and_last_frame_preservation");
    for (int mode = 0; mode < 2; ++mode) {
        win::Presenter p;
        win::WindowOptions opts;
        opts.headless = (mode == 0);
        opts.initial = {16, 16, 1.0f, {}, true};
        CHECK_OK(p.open(opts));
        CHECK_OK(p.activate_initial(1));

        const auto px_good = solid_rgba(16, 16, 0x33u, 0x88u, 0xCCu, 0xFFu);
        CHECK_OK(p.submit_surface(1, {1, 16, 16, 1.0f, native_kind_for_os(), 64, win::PixelFormat::rgba8}, px_good.data()));
        iface::FrameTick tick{};
        CHECK_OK(p.tick_frame(tick));
        CHECK(p.snapshot().presented_frame == 1);

        // Oversized dimensions, 32-bit overflow dimensions, under-strided, and stride-overflow uploads MUST fail closed
        // BEFORE mutating or releasing the last presented frame!
        CHECK_REFUSED(p.submit_surface(1, {2, 20000, 16, 1.0f, native_kind_for_os(), 80000, win::PixelFormat::rgba8}, px_good.data()),
                      platform::Code::invalid);
        CHECK_REFUSED(p.submit_surface(1, {3, 65536, 65536, 1.0f, iface::SurfaceKind::shm, 262144, win::PixelFormat::rgba8}, px_good.data()),
                      platform::Code::invalid);
        CHECK_REFUSED(p.submit_surface(1, {4, 16, 16, 1.0f, native_kind_for_os(), 60, win::PixelFormat::rgba8}, px_good.data()),
                      platform::Code::invalid);
        CHECK_REFUSED(p.submit_surface(1, {5, 16, 16, 1.0f, iface::SurfaceKind::shm, 0x7FFFFFF0u, win::PixelFormat::rgba8}, px_good.data()),
                      platform::Code::too_long);

        CHECK_OK(p.tick_frame(tick));
        CHECK(p.snapshot().presented_frame == 1);
        std::uint32_t rw = 0, rh = 0;
        std::vector<std::uint8_t> rb;
        CHECK_OK(p.readback_presented(rw, rh, rb));
        CHECK(rw == 16 && rh == 16 && rb == px_good);
    }
}

void test_invalid_custom_rescue_chord_refused() {
    phase("test_invalid_custom_rescue_chord_refused");
    const std::array<iface::RescueChord, 4> invalid_chords{{
        {0u, 0u, 0u},
        {iface::mod::control, 0u, 0u},
        {iface::mod::caps_lock, 0u, 'a'},
        {iface::mod::caps_lock, 0x29u, 27u},
    }};

    for (const auto& bad_chord : invalid_chords) {
        win::Presenter p;
        win::WindowOptions bad;
        bad.headless = true;
        bad.initial = {64, 64, 1.0f, {}, true};
        bad.interface_rescue = bad_chord;
        CHECK_REFUSED(p.open(bad), platform::Code::invalid);
        CHECK(!p.is_open());
        CHECK_REFUSED(p.open_with_host(bad, win::make_headless_backend_host()), platform::Code::invalid);
        CHECK(!p.is_open());
    }

    // Even if Presenter was previously open, an invalid custom chord is refused and cannot remain active.
    win::Presenter p;
    win::WindowOptions valid_opts;
    valid_opts.headless = true;
    valid_opts.initial = {64, 64, 1.0f, {}, true};
    valid_opts.intercept_platform_rescue = false;
    valid_opts.interface_rescue = {iface::mod::control | iface::mod::alt, 0u, 'q'};
    CHECK_OK(p.open(valid_opts));
    CHECK_OK(p.activate_initial(1));

    win::WindowOptions reopen_bad = valid_opts;
    reopen_bad.interface_rescue = {0u, 0u, 0u};
    CHECK_REFUSED(p.open(reopen_bad), platform::Code::invalid);
    CHECK(!p.is_open());

    win::WindowEvent any_key{};
    any_key.kind = iface::InputKind::key_down;
    any_key.key_sym = 'a';
    CHECK_REFUSED(p.inject_event(any_key), platform::Code::closed);

    // Re-open with a valid custom chord: arbitrary keys must route to the app and never match as rescue.
    CHECK_OK(p.open(valid_opts));
    CHECK_OK(p.activate_initial(1));
    iface::Message msg;
    msg.input.text.reserve(win::kInputTextMaxBytes);
    win::OwnerId target = 0;
    bool rescue_toggle = false;

    const std::array<win::WindowEvent, 3> non_rescue_keys{{
        any_key,
        [] {
            win::WindowEvent ev{};
            ev.kind = iface::InputKind::key_down;
            ev.key_sym = 'q';
            return ev;
        }(),
        make_rescue_chord(iface::InputKind::key_down),
    }};
    for (const auto& ev : non_rescue_keys) {
        CHECK_OK(p.inject_event(ev));
        CHECK(p.pop_input(msg, target, rescue_toggle));
        CHECK(!rescue_toggle && target == 1);
    }
    CHECK(!p.snapshot().rescue_active && p.snapshot().rescue_intercept_count == 0);

    win::WindowEvent custom_down{};
    custom_down.kind = iface::InputKind::key_down;
    custom_down.modifiers = iface::mod::control | iface::mod::alt;
    custom_down.key_sym = 'q';
    CHECK_OK(p.inject_event(custom_down));
    CHECK(!p.pop_input(msg, target, rescue_toggle));
    CHECK(rescue_toggle && p.snapshot().rescue_active && p.snapshot().rescue_intercept_count == 1);
}

void test_linux_external_shm_no_sigbus() {
#if defined(__linux__) && !defined(__ANDROID__) && defined(SYS_memfd_create)
    phase("test_linux_external_shm_no_sigbus");
    win::Presenter p;
    win::WindowOptions opts;
    opts.headless = false;
    opts.initial = {16, 16, 1.0f, {}, true};
    CHECK_OK(p.open(opts));
    CHECK_OK(p.activate_initial(1));

    const auto px = solid_rgba(16, 16, 0x22u, 0x99u, 0xEEu, 0xFFu);
    const std::uint32_t padded_stride = 80;  // > row_bytes (64) to exercise per-row pread into dense scratch
    std::vector<std::uint8_t> padded(static_cast<std::size_t>(padded_stride) * 16u, 0xAAu);
    for (std::uint32_t y = 0; y < 16u; ++y) {
        std::memcpy(padded.data() + static_cast<std::size_t>(y) * padded_stride,
                    px.data() + static_cast<std::size_t>(y) * 64u, 64u);
    }

    const int fd = static_cast<int>(::syscall(SYS_memfd_create, "nexus-h10-test", 1u));
    CHECK(fd >= 0);
    if (fd < 0) return;

    auto write_all = [](int target_fd, const std::uint8_t* data, std::size_t len) -> bool {
        std::size_t off = 0;
        while (off < len) {
            const ssize_t n = ::pwrite(target_fd, data + off, len - off, static_cast<off_t>(off));
            if (n <= 0) return false;
            off += static_cast<std::size_t>(n);
        }
        return true;
    };
    CHECK(write_all(fd, padded.data(), padded.size()));

    // Dense stride (stride == row_bytes == 64): single-pread fast path presents exact pixels.
    const std::uint32_t dense_stride = 64u;
    const int dense_fd = static_cast<int>(::syscall(SYS_memfd_create, "nexus-h10-dense", 1u));
    CHECK(dense_fd >= 0);
    if (dense_fd >= 0) {
        CHECK(write_all(dense_fd, px.data(), px.size()));
        const win::SurfaceDesc desc_dense{1, 16, 16, 1.0f, iface::SurfaceKind::shm, dense_stride, win::PixelFormat::rgba8};
        CHECK_OK(p.submit_surface(1, desc_dense, nullptr, platform::Handle(::dup(dense_fd))));
        iface::FrameTick tick{};
        CHECK_OK(p.tick_frame(tick));
        CHECK(p.snapshot().presented_frame == 1);
        std::uint32_t rw = 0, rh = 0;
        std::vector<std::uint8_t> rb;
        CHECK_OK(p.readback_presented(rw, rh, rb));
        CHECK(rw == 16 && rh == 16 && rb == px);

        // Truncated dense-stride memfd must also fail closed (Code::invalid) and preserve frame 1.
        CHECK(::ftruncate(dense_fd, 0) == 0);
        const win::SurfaceDesc desc_dense_trunc{2, 16, 16, 1.0f, iface::SurfaceKind::shm, dense_stride, win::PixelFormat::rgba8};
        CHECK_REFUSED(p.submit_surface(1, desc_dense_trunc, nullptr, platform::Handle(::dup(dense_fd))), platform::Code::invalid);
        CHECK_OK(p.tick_frame(tick));
        CHECK(p.snapshot().presented_frame == 1);
        CHECK_OK(p.readback_presented(rw, rh, rb));
        CHECK(rw == 16 && rh == 16 && rb == px);
        ::close(dense_fd);
    }

    // Valid memfd with padded stride presents exact pixels.
    const win::SurfaceDesc desc{3, 16, 16, 1.0f, iface::SurfaceKind::shm, padded_stride, win::PixelFormat::rgba8};
    CHECK_OK(p.submit_surface(1, desc, nullptr, platform::Handle(::dup(fd))));
    iface::FrameTick tick{};
    CHECK_OK(p.tick_frame(tick));
    CHECK(p.snapshot().presented_frame == 3);
    std::uint32_t rw = 0, rh = 0;
    std::vector<std::uint8_t> rb;
    CHECK_OK(p.readback_presented(rw, rh, rb));
    CHECK(rw == 16 && rh == 16 && rb == px);

    // core.md H10: truncating the backing memfd to 0 and passing its handle must fail closed
    // (Code::invalid), never crash with SIGBUS, and preserve the previously presented frame.
    CHECK(::ftruncate(fd, 0) == 0);
    const win::SurfaceDesc desc_trunc{4, 16, 16, 1.0f, iface::SurfaceKind::shm, padded_stride, win::PixelFormat::rgba8};
    CHECK_REFUSED(p.submit_surface(1, desc_trunc, nullptr, platform::Handle(::dup(fd))), platform::Code::invalid);
    CHECK_OK(p.tick_frame(tick));
    CHECK(p.snapshot().presented_frame == 3);
    CHECK_OK(p.readback_presented(rw, rh, rb));
    CHECK(rw == 16 && rh == 16 && rb == px);

    // Huge strides must be refused cleanly with Code::invalid (never allocate stride * height / bad_alloc).
    CHECK(write_all(fd, padded.data(), padded.size()));
    const win::SurfaceDesc desc_big1{5, 16, 16, 1.0f, iface::SurfaceKind::shm, 64u * 1024u * 1024u, win::PixelFormat::rgba8};
    CHECK_REFUSED(p.submit_surface(1, desc_big1, nullptr, platform::Handle(::dup(fd))), platform::Code::invalid);
    const win::SurfaceDesc desc_big2{6, 16, 16, 1.0f, iface::SurfaceKind::shm, 0x80000000u, win::PixelFormat::rgba8};
    CHECK_REFUSED(p.submit_surface(1, desc_big2, nullptr, platform::Handle(::dup(fd))), platform::Code::invalid);

    // Non-tmpfs/non-sealing regular file fixture (e.g. ext4/FUSE/NFS, where F_GET_SEALS fails) and pipe
    // must both be refused with Code::invalid. Avoids assuming /bin/sh sits on a disk root.
    struct NonSealingTempFile {
        int fd = -1;
        NonSealingTempFile() {
#if defined(F_GET_SEALS)
            constexpr int kTestFGetSeals = F_GET_SEALS;
#else
            constexpr int kTestFGetSeals = 1034;
#endif
            const char* env_tmp = std::getenv("TMPDIR");
            const char* candidates[3] = {".", "/var/tmp", (env_tmp && env_tmp[0] != '\0') ? env_tmp : nullptr};
            for (const char* dir : candidates) {
                if (!dir) continue;
                struct statfs sfs{};
                if (::statfs(dir, &sfs) != 0) continue;
                if (static_cast<unsigned long>(sfs.f_type) == static_cast<unsigned long>(TMPFS_MAGIC)) continue;
                std::string tmpl = std::string(dir) + "/nexus-h10-reg-XXXXXX";
                const int cand_fd = ::mkstemp(tmpl.data());
                if (cand_fd < 0) continue;
                ::unlink(tmpl.c_str());
                if (::fcntl(cand_fd, kTestFGetSeals) >= 0) {
                    ::close(cand_fd);
                    continue;
                }
                fd = cand_fd;
                return;
            }
        }
        ~NonSealingTempFile() {
            if (fd >= 0) ::close(fd);
        }
        int release() noexcept {
            const int out = fd;
            fd = -1;
            return out;
        }
    };
    const win::SurfaceDesc desc_refuse{7, 16, 16, 1.0f, iface::SurfaceKind::shm, padded_stride, win::PixelFormat::rgba8};
    NonSealingTempFile disk_file;
    if (disk_file.fd >= 0) {
        CHECK(write_all(disk_file.fd, padded.data(), padded.size()));
        CHECK_REFUSED(p.submit_surface(1, desc_refuse, nullptr, platform::Handle(disk_file.release())),
                      platform::Code::invalid);
    }
    int pipe_fds[2] = {-1, -1};
    CHECK(::pipe(pipe_fds) == 0);
    CHECK_REFUSED(p.submit_surface(1, desc_refuse, nullptr, platform::Handle(pipe_fds[0])), platform::Code::invalid);
    ::close(pipe_fds[1]);

    // Two-thread concurrent ftruncate race: writer rapidly truncates/restores the memfd while reader
    // calls submit_surface (alternating dense and padded strides) -> zero SIGBUS, every call either
    // succeeds or fails cleanly with Code::invalid.
    std::atomic<bool> stop{false};
    std::thread writer([&]() {
        bool shrink = true;
        while (!stop.load(std::memory_order_relaxed)) {
            if (shrink) {
                if (::ftruncate(fd, 0) != 0) {}
            } else {
                if (::ftruncate(fd, static_cast<off_t>(padded.size())) != 0) {}
                if (::pwrite(fd, padded.data(), padded.size(), 0) < 0) {}
            }
            shrink = !shrink;
        }
    });
    std::uint64_t ok_or_invalid = 0;
    for (std::uint64_t i = 0; i < 300; ++i) {
        const std::uint32_t stride_i = (i % 2u == 0u) ? dense_stride : padded_stride;
        const win::SurfaceDesc rd{10 + i, 16, 16, 1.0f, iface::SurfaceKind::shm, stride_i, win::PixelFormat::rgba8};
        const platform::Status st = p.submit_surface(1, rd, nullptr, platform::Handle(::dup(fd)));
        if (st.ok() || st.code == platform::Code::invalid) {
            ++ok_or_invalid;
        }
    }
    stop.store(true, std::memory_order_relaxed);
    writer.join();
    CHECK(ok_or_invalid == 300);
    ::close(fd);
#endif
}

// Never two holds of the system's, none without the keyboard, and none left behind.
void test_secure_input_is_held_once_and_given_back() {
    int holds = 0;
    {
        win::SecureInput secure([&] { ++holds; }, [&] { --holds; });
        secure.want(false, true);
        CHECK(holds == 0);
        secure.want(true, false);
        CHECK(holds == 0);
        secure.want(true, true);
        secure.want(true, true);
        CHECK(holds == 1 && secure.held());
        secure.want(true, false);
        CHECK(holds == 0);
        secure.want(true, true);
        secure.want(false, true);
        CHECK(holds == 0);
        secure.want(true, true);
    }
    CHECK(holds == 0);
}

// The presenter tells the overlay which frame may reveal it: one drawn for a tick from the press on, at the window's
// size, or the rescue view's. Never one that was already on its way, nor one stretched from the size before.
void test_overlay_is_revealed_by_a_fresh_frame() {
    phase("test_overlay_is_revealed_by_a_fresh_frame");
    for (const bool rescue : {false, true}) {
        overlay_fake::Port port;
        win::Overlay overlay(port);
        FaultControl ctrl;
        ctrl.overlay = &overlay;
        win::Presenter p;
        win::WindowOptions opts;
        opts.initial = {16, 16, 1.0f, {}, true};
        CHECK_OK(p.open_with_host(opts, std::make_unique<MockBackendHost>(win::make_headless_backend_host(), &ctrl)));
        CHECK_OK(p.activate_initial(1));
        const auto px = solid_rgba(32, 32, 0xAAu, 0x10u, 0x20u, 0xFFu);
        const auto submit = [&](std::uint64_t answers, std::uint32_t side) {
            win::SurfaceDesc d{answers, side, side, 1.0f, iface::SurfaceKind::shm, side * 4u, win::PixelFormat::rgba8};
            d.answers_tick = answers;
            CHECK_OK(p.submit_surface(1, d, px.data()));
        };
        iface::FrameTick before{}, tick{};
        CHECK_OK(p.tick_frame(before));
        CHECK(!p.wants_frames());
        // The press, with a frame of the tick before it ready, and the window given a larger screen.
        submit(before.frame_number, 16);
        ctrl.press_hotkey = true;
        ctrl.inject_geom = true;
        ctrl.next_geom = {32, 32, 1.0f, {}, true};
        CHECK_OK(p.tick_frame(tick));
        // The tick of the press itself asks for the frame that will reveal it.
        CHECK(p.wants_frames() && overlay.veiled() && port.on && port.alpha == 0);
        submit(before.frame_number, 32);  // the right size, but asked for before the press
        CHECK_OK(p.tick_frame(before));
        CHECK(overlay.veiled());
        if (rescue) {
            CHECK_OK(p.enter_rescue());
        } else {
            submit(tick.frame_number, 16);  // after the press, but stretched
            CHECK_OK(p.tick_frame(before));
            CHECK(overlay.veiled());
            submit(tick.frame_number, 32);
        }
        CHECK_OK(p.tick_frame(tick));
        CHECK(!overlay.veiled() && port.alpha > 0 && overlay.active());
    }
}

// A still window answers the tick with "unchanged" and sends no surface: the one it gave before is its frame for that
// tick, so the overlay is revealed by it, if it is of the window's size; and only the owner on the screen reveals.
void test_overlay_is_revealed_by_an_unchanged_frame() {
    phase("test_overlay_is_revealed_by_an_unchanged_frame");
    overlay_fake::Port port;
    win::Overlay overlay(port);
    FaultControl ctrl;
    ctrl.overlay = &overlay;
    win::Presenter p;
    win::WindowOptions opts;
    opts.initial = {16, 16, 1.0f, {}, true};
    CHECK_OK(p.open_with_host(opts, std::make_unique<MockBackendHost>(win::make_headless_backend_host(), &ctrl)));
    CHECK_OK(p.activate_initial(1));
    CHECK_REFUSED(p.frame_unchanged(2, 1), platform::Code::not_found);
    const auto px = solid_rgba(16, 16, 0xAAu, 0x10u, 0x20u, 0xFFu);
    iface::FrameTick before{}, tick{};
    CHECK_OK(p.tick_frame(before));
    win::SurfaceDesc d{before.frame_number, 16, 16, 1.0f, iface::SurfaceKind::shm, 16u * 4u, win::PixelFormat::rgba8};
    d.answers_tick = before.frame_number;
    CHECK_OK(p.submit_surface(1, d, px.data()));
    CHECK_OK(p.tick_frame(before));
    ctrl.press_hotkey = true;
    CHECK_OK(p.tick_frame(tick));
    CHECK(overlay.veiled());
    CHECK_OK(p.frame_unchanged(1, before.frame_number));  // the answer to a tick from before the press
    CHECK(overlay.veiled());
    CHECK_OK(p.frame_unchanged(1, tick.frame_number));
    CHECK(!overlay.veiled() && port.alpha > 0);
}

int main() {
    test_geometry_and_refusals();
    test_invalid_custom_rescue_chord_refused();
    test_surface_ring_and_pixel_readback();
    test_atomic_swap_crash_hang_and_resize();
    test_input_translation_and_rescue_chord();
    test_present_failure_atomicity();
    test_rescue_preserves_pre_rescue_owner_and_ignores_repeats();
    test_safe_area_insets_in_tick_frame();
    test_cocoa_focus_changes_in_tick_frame();
    test_inset_only_present_failure_retries_without_duplicate_resize();
    test_zero_alloc_10000_frames_240hz();
    test_slice1_surface_bounds_and_last_frame_preservation();
    test_linux_external_shm_no_sigbus();
    test_secure_input_is_held_once_and_given_back();
    test_overlay_is_revealed_by_a_fresh_frame();
    test_overlay_is_revealed_by_an_unchanged_frame();
    return check::finish("window");
}
