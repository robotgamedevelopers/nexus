// nexus core, layer 8: OS window, input, surface presenter, and frame-boundary switch (docs/design/nexus-2.md).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "interface/interface.h"
#include "platform/platform.h"
#include "supervisor/supervisor.h"
#include "window/overlay.h"

namespace nexus::core::window {

using platform::Code;
using platform::Status;
using OwnerId = std::uint64_t;

inline constexpr OwnerId kRescueOwner = 0;
inline constexpr std::size_t kSurfaceRingCapacity = 3, kInputQueueCapacity = 256, kInputTextMaxBytes = 64, kMaxSurfaceDimension = 16384;

enum class BackendKind : std::uint8_t { headless = 0, apple_cocoa, apple_uikit, linux_wayland, linux_shm, win32_dxgi, win32_gdi };
enum class PixelFormat : std::uint8_t { rgba8 = 1, bgra8 = 2, rgba16f = 3 };
// The surface format a peer named (interface::surface_format); a number of no format is rgba8, as it always was.
constexpr PixelFormat pixel_format(std::uint32_t format) noexcept {
    return format == interface::surface_format::bgra8     ? PixelFormat::bgra8
           : format == interface::surface_format::rgba16f ? PixelFormat::rgba16f
                                                          : PixelFormat::rgba8;
}
constexpr std::uint32_t bytes_per_pixel(PixelFormat format) noexcept { return format == PixelFormat::rgba16f ? 8u : 4u; }
enum class SlotState : std::uint8_t { free = 0, ready = 1, presented = 2 };
enum class InputTarget : std::uint8_t { none = 0, application = 1, rescue = 2 };
enum class TraceOp : std::uint8_t { init = 1, submit_surface, request_swap, commit_frame, owner_crash, rollback_owner, resize, input_event, exit_rescue };

struct SafeAreaInsets { float top = 0.0f, left = 0.0f, bottom = 0.0f, right = 0.0f; };

struct WindowGeometry {
    std::uint32_t width_px = 1280, height_px = 720;
    float scale = 1.0f;
    SafeAreaInsets safe_area{};
    bool focused = true;
    // How many times brighter than white the display shows now, and could: 1 for one that cannot, 0 not known.
    float headroom = 0.0f, potential_headroom = 0.0f;
    // Where the display's camera housing lies over the window, in points from its top left; all 0: nowhere.
    struct Notch { float left = 0.0f, top = 0.0f, right = 0.0f, bottom = 0.0f; } notch{};
};

// Why Presenter::wait returned.
struct FrameWake {
    bool display_ticked = false;     // the display is ready for another frame
    std::uint64_t present_at_ns = 0; // when it shows it, in nanoseconds of std::chrono::steady_clock; 0: not known
};

struct WindowOptions {
    WindowGeometry initial{};
    bool headless = true, overlay = false, opaque_when_no_blur = true;
    std::uint32_t rescue_width_px = 640, rescue_height_px = 360;
    interface::RescueChord interface_rescue{};
    bool intercept_platform_rescue = true;
    std::string title = "nexus";
    // A Quit in the menu of the app, by this name; empty for none (macOS).
    std::string quit_label;
    // Where this window's place is kept, so a new process opens it there. Empty: nothing is kept.
    std::string place_path;
    // An interactive macOS overlay can start hidden and register Command-backtick.
    bool global_overlay_hotkey = false;
    // The hotkey overlay's timings and what hides it.
    OverlaySettings overlay_settings{};
    // The application sends its own (Presenter::configure_overlay): no hotkey is registered before it does.
    bool overlay_settings_follow = false;
};

struct WindowEvent {
    interface::InputKind kind = interface::InputKind::key_down;
    std::uint32_t modifiers = 0, key_code = 0, key_sym = 0;
    bool repeated = false, composing = false;
    char text[kInputTextMaxBytes]{};
    std::uint8_t text_len = 0;
    float x = 0.0f, y = 0.0f, dx = 0.0f, dy = 0.0f;
    std::uint32_t button = 0, scroll_phase = 0;
    bool focused = false;
    std::uint32_t width_px = 0, height_px = 0;
    float scale = 1.0f;
    // Interface minor 1's: see interface::Input.
    std::uint32_t clicks = 0;
    bool scroll_lines = false;
    std::uint32_t selection_start = 0, selection_end = 0;
    // A paste's or a drop's text, longer than the inline keystroke buffer holds, and the rest of what it carries.
    std::string paste_text;
    std::vector<std::string> files = {};
    std::uint64_t image_bytes = 0;
    std::shared_ptr<platform::Handle> image;  // the file the PNG is in; sent with the event
    bool read_failed = false;
    // Not whole yet: its place among the input is kept, and nothing after it is taken, until it is (0: whole). Never sent.
    std::uint64_t pending = 0;
};

// The prompt caret in top-left coordinates of the surface, in pixels.
struct TextCaret {
    std::uint32_t x = 0, y = 0, width = 0, height = 0;

    bool operator==(const TextCaret& other) const noexcept {
        return x == other.x && y == other.y && width == other.width && height == other.height;
    }
};

struct SurfaceDesc {
    std::uint64_t frame_number = 0;
    std::uint32_t width_px = 0, height_px = 0;
    float scale = 1.0f;
    interface::SurfaceKind kind = interface::SurfaceKind::shm;
    std::uint32_t stride = 0;
    PixelFormat format = PixelFormat::rgba8;
    TextCaret text_caret{};
    std::uint32_t cursor = interface::cursor::arrow;
    std::uint32_t color_space = interface::color_space::unspecified;
    // The presenter's tick this frame answers (FrameTick::frame_number); 0 when its owner numbers frames on its own.
    std::uint64_t answers_tick = 0;
    bool secret_input = false;  // interface::Surface::secret_input
    std::uint32_t text_epoch = 0;
};

struct PresenterSnapshot {
    OwnerId active_owner = 0, presented_owner = 0, pending_owner = 0;
    std::uint64_t presented_frame = 0;
    std::uint32_t presented_width_px = 0, presented_height_px = 0;
    interface::SurfaceKind presented_kind = interface::SurfaceKind::shm;
    bool swap_pending = false, rescue_active = false, stretched = false, blank_on_swap = false, rescue_leaked = false, crash_dropped = false;
    std::uint64_t switch_count = 0, rescue_intercept_count = 0;
};

struct TraceEvent {
    TraceOp op = TraceOp::init;
    OwnerId owner = 0;
    std::uint32_t width_px = 0, height_px = 0;
    bool flag = false;
    PresenterSnapshot after{};
};

class TraceObserver {
public: virtual ~TraceObserver() = default;
    virtual void on_trace(const TraceEvent& ev) = 0;
};

const char* backend_name(BackendKind kind) noexcept;
Status validate_geometry(const WindowGeometry& geom) noexcept;
bool is_platform_rescue_chord(const WindowEvent& ev, const interface::RescueChord& custom = interface::RescueChord{},
                              bool intercept_platform = true) noexcept;
// Transfers any owned paste payload into dst. The event's image file goes with the message, not the input (pop_input).
void to_interface_input(WindowEvent& src, interface::Input& dst);
std::uint32_t mac_keycode_for_ascii(char ch) noexcept;

struct BackendHost;
struct SurfaceBacking;

class Presenter {
public: explicit Presenter(TraceObserver* observer = nullptr);
    ~Presenter();
    Presenter(const Presenter&) = delete;
    Presenter& operator=(const Presenter&) = delete;

    Status open(const WindowOptions& opts);
    Status open_with_host(const WindowOptions& opts, std::unique_ptr<BackendHost> host);
    void close();
    bool is_open() const noexcept { return open_; }
    BackendKind backend() const noexcept;
    bool has_native_display() const noexcept;
    // Set by a regular native window's user close action. The owner controls teardown.
    bool native_close_requested() const noexcept;
    // False while an overlay is hidden: its owner is asked for no frame, and for one at once when a show begins.
    bool wants_frames() const noexcept;
    // For an overlay with a hotkey; nothing for any other window. `hand_off`: the keyboard goes to another program.
    void configure_overlay(const OverlaySettings& settings);
    void hide_overlay(bool hand_off);
    void show_overlay();
    // The window goes from the screen and gives its hotkey back, its process staying; or it is there again, an overlay
    // hidden, as at a launch, until its settings come.
    void set_there(bool there);
    // Where a rescue view the person opened goes back to, when another owner took the place of the one before.
    void set_rescue_return(OwnerId owner) noexcept { if (rescue_active_ && owner != kRescueOwner) pre_rescue_owner_ = owner; }
    // The person opened the app again (its icon, or `open`), once each time.
    bool take_reopened();
    // The person asked the app to quit, by its menu, the Dock or another program: the caller's loop does it.
    bool take_quit_asked();
    // Called when the session ends (a log-out, a restart), which waits for the app: it is gone once the call returns.
    void on_terminate(std::function<void()> prepare);
    // The next thing to tell the application, oldest first; false when there is none.
    bool take_overlay_notice(OverlayNotice& out);
    const WindowGeometry& geometry() const noexcept { return geom_; }
    PresenterSnapshot snapshot() const noexcept;

    Status activate_initial(OwnerId owner);
    Status set_geometry(const WindowGeometry& geom);
    Status submit_surface(OwnerId owner, const SurfaceDesc& desc, const std::uint8_t* rgba_pixels, platform::Handle native_handle = {});
    Status submit_rescue_rgba(std::uint32_t width_px, std::uint32_t height_px, std::uint32_t stride_bytes, const std::uint8_t* rgba_pixels);
    Status request_swap(OwnerId candidate);
    Status rollback_to(OwnerId fallback_owner);
    Status notify_owner_fault(OwnerId owner, bool enter_rescue_if_unbacked);
    Status sync_supervisor(const supervisor::StatusSnapshot& snap);
    Status enter_rescue();
    Status exit_rescue(OwnerId recovered_owner);

    Status tick_frame(interface::FrameTick& out_tick);
    // The owner answered tick `tick` with "unchanged": the surface it last gave is its frame for that tick too.
    Status frame_unchanged(OwnerId owner, std::uint64_t tick);
    // Waits, on the window's thread, until there is something to do: the display ticked, the person did something, or
    // one of `connections` has something to read (they stay the caller's: unwatch() before closing them). In place of a sleep between frames. A window the display does not tick (hidden, covered, headless)
    // is still woken, more slowly. Only a host with a window's events of its own has it (macOS).
    Status wait(const std::vector<platform::native_handle>& connections, FrameWake& out);
    void unwatch() noexcept;
    Status inject_event(const WindowEvent& ev);
    bool pop_input(interface::Message& scratch_msg, OwnerId& out_target, bool& out_is_rescue_toggle);
    Status readback_presented(std::uint32_t& out_w, std::uint32_t& out_h, std::vector<std::uint8_t>& out_rgba);
    void plant_fault(bool blank_swap, bool leak_rescue, bool crash_drop) noexcept {
        fault_blank_swap_ = blank_swap; fault_leak_rescue_ = leak_rescue; fault_crash_drop_ = crash_drop;
    }

private: struct RingSlot {
        SlotState state = SlotState::free;
        SurfaceDesc desc{};
        std::uint64_t commit_seq = 0;
        std::unique_ptr<SurfaceBacking> backing;
    };
    struct OwnerStream {
        OwnerId owner = 0;
        bool alive = false, has_ready_surface = false;
        std::uint64_t latest_ready_seq = 0;
        int ready_idx = -1, presented_idx = -1;
        RingSlot ring[kSurfaceRingCapacity]{};
    };

    OwnerStream* find_stream(OwnerId owner) noexcept;
    const OwnerStream* find_stream_const(OwnerId owner) const noexcept;
    OwnerStream* alloc_stream(OwnerId owner);
    Status write_stream_slot(OwnerStream& stream, const SurfaceDesc& desc, const std::uint8_t* rgba_pixels, platform::Handle native_handle);
    Status commit_stream_slot(OwnerStream& stream, bool& out_stretched);
    Status switch_presented_stream(OwnerStream& next, OwnerId next_owner);
    Status refresh_presented_stream(OwnerStream& cur, bool switch_owner);
    void demote_presented(OwnerStream& stream) noexcept;
    void release_stream(OwnerStream& stream) noexcept;
    void enqueue_event(WindowEvent ev) noexcept;
    Status enter_rescue_impl(bool emit_trace);
    Status exit_rescue_impl(OwnerId recovered_owner, bool emit_trace);
    void emit(TraceOp op, OwnerId owner, std::uint32_t w, std::uint32_t h, bool flag);

    std::unique_ptr<BackendHost> host_;
    TraceObserver* observer_ = nullptr;
    WindowOptions opts_{};
    WindowGeometry geom_{};
    bool open_ = false;
    OwnerStream streams_[2]{};
    OwnerStream rescue_stream_{};
    OwnerId active_owner_ = 0, presented_owner_ = 0, pending_owner_ = 0, pre_rescue_owner_ = 0;
    std::uint64_t presented_frame_ = 0, frame_counter_ = 0, commit_seq_ = 0, switch_count_ = 0, rescue_intercept_count_ = 0;
    std::uint32_t presented_w_ = 0, presented_h_ = 0, suppressed_code_ = 0, suppressed_sym_ = 0;
    interface::SurfaceKind presented_kind_ = interface::SurfaceKind::shm;
    bool swap_pending_ = false, rescue_active_ = false, stretched_ = false, pending_layout_present_ = false;
    bool blank_on_swap_ = false, rescue_leaked_ = false, crash_dropped_ = false;
    bool fault_blank_swap_ = false, fault_leak_rescue_ = false, fault_crash_drop_ = false, suppress_rescue_release_ = false;
    std::array<WindowEvent, kInputQueueCapacity> events_{};
    std::size_t ev_head_ = 0, ev_tail_ = 0, ev_count_ = 0;
};

}  // namespace nexus::core::window
