// nexus core, layer 6: the core/application interface (docs/design/nexus-2.md, "The core/application interface").
// Versioned binary framing over layer 1's stream and handle passing, backed by core/schema/Core.schema (zero JSON),
// keeping version checks, pre-hello/duplicate-hello guards, bounded frames, and the structural rescue-chord guard so no
// application window can ever receive or swallow the rescue chord. Bound to core/models/CoreInterface.tla.
#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include "platform/platform.h"

namespace nexus::core::interface {

using platform::Status;

// Minor 1 (the window port, rows 4.3, 4.5 and 4.10): a tick says when its frame will be shown and how bright the display
// can go; a surface may answer a tick with "unchanged", names its colour space and carries the prompt's caret; input
// carries the click count, a wheel's lines, the marked text's selection, and a paste or a drop as a kind of its own.
// Two sides speak the lower of their minors (Session::agreed_minor): encode_message leaves out what the peer does not know, so
// a minor 0 peer is sent the very bytes a minor 0 build sends, and a message it has no form for is refused at send.
inline constexpr std::uint32_t kInterfaceMajor = 1, kInterfaceMinor = 1;
inline constexpr std::size_t kMaxFrameBytes = std::size_t(16) << 20;
// The most text, or paths, one paste or drop carries: half a frame, so that what is refused is said and never lost.
inline constexpr std::size_t kMaxPasteBytes = kMaxFrameBytes / 2;

std::uint64_t schema_build();

enum class Side : std::uint8_t { server = 1, window = 2 };
enum class MessageKind : std::uint8_t {
    hello = 1, hello_reply, ready, heartbeat, handover, channel, process_request, process_notice, frame_tick, surface, input
};
enum class ChannelOp : std::uint8_t { open = 1, data, close };
// A server's refusal of a drain (the close on "nexus.runtime.drain") whose reason begins with this says the drain was
// withdrawn: work outlasted the drain's deadline, nothing was cut, and the build serves on (swap row 3.10, as v1.0.80
// src/server/drain.h). A supervisor gives up the swap that asked rather than ask again.
inline constexpr char kDrainWithdrawn[] = "drain withdrawn";
// The window tells core on this channel (data, one byte: 1 or 0) that it has what the next window would not be given (more of
// the person's files than a handover takes, a secret he is typing), and when it no longer has. Until then core asks neither side for a drain, and a swap waits: it is refused as busy
// with kWindowHolds, for however long that is. A core that does not know the channel swaps as before.
inline constexpr char kWindowHoldsChannel[] = "nexus.window.holds";
inline constexpr char kWindowHolds[] = "the window holds what a swap would lose";
enum class ProcessOp : std::uint8_t { spawn = 1, hold, lend, stop };
enum class ProcessNoticeOp : std::uint8_t { spawned = 1, held, lent, stopped, exited, failed };
enum class SurfaceKind : std::uint8_t { iosurface = 1, dma_buf, shm, dxgi };
enum class InputKind : std::uint8_t {
    key_down = 1, key_up, text, pointer_down, pointer_up, pointer_move, pointer_cancel, scroll, resize, focus,
    paste, drop, pointer_leave  // minor 1
};
enum class Role : std::uint8_t { core = 1, application = 2 };
enum class Phase : std::uint8_t { awaiting_hello = 1, accepted, ready, refused, closed };

namespace mod {
inline constexpr std::uint32_t shift = 1u << 0, control = 1u << 1, alt = 1u << 2, super = 1u << 3, caps_lock = 1u << 4;
}  // namespace mod

struct RescueChord { std::uint32_t modifiers = mod::control | mod::alt | mod::shift, key_code = 0x29, key_sym = 27; };

struct Manifest {
    std::uint32_t major = 0, min_minor = 0, minor = 0;
    std::uint64_t schema_build = 0;
    std::uint64_t min_readable_state_epoch = 0;
    std::uint64_t current_state_epoch = 0;
};

struct Hello {
    Side side = Side::server;
    std::uint32_t major = 0, min_minor = 0, minor = 0;
    std::uint64_t schema_build = 0;
    std::uint64_t min_readable_state_epoch = 0;
    std::uint64_t current_state_epoch = 0;
};

struct HelloReply { bool accepted = false; std::uint32_t major = 0, minor = 0; std::string reason; };
struct Ready { Side side = Side::server; std::string detail; };
struct Heartbeat { Side side = Side::server; std::uint64_t round = 0; };
struct Handover { Side side = Side::server; std::uint64_t generation = 0; std::vector<std::uint8_t> payload; };
struct Channel { ChannelOp op = ChannelOp::open; std::uint64_t id = 0; std::string name, reason; std::vector<std::uint8_t> payload; };

struct ProcessRequest {
    ProcessOp op = ProcessOp::spawn;
    std::uint64_t process_id = 0;
    std::string executable, directory;
    std::vector<std::string> args, env;
    bool held = false;
    std::uint32_t descriptor_slot = 0;
};

struct ProcessNotice {
    ProcessNoticeOp op = ProcessNoticeOp::spawned;
    std::uint64_t process_id = 0;
    std::int64_t os_pid = 0;
    bool signaled = false;
    std::int32_t exit_code = 0;
    std::uint32_t descriptor_slot = 0;
    std::string error;
};

// Input::scroll_phase: a trackpad's gesture and the coast after it; a wheel has none.
namespace scroll_phase {
inline constexpr std::uint32_t none = 0, begin = 1, change = 2, end = 3, momentum = 4;
}
// What a wheel's one line is in Input::dx and dy, in points (Input::scroll_lines says the delta was lines).
inline constexpr float kScrollLinePoints = 20.0f;

// Surface::format, and Surface::color_space for it.
namespace surface_format {
inline constexpr std::uint32_t rgba8 = 1, bgra8 = 2;
inline constexpr std::uint32_t rgba16f = 3;  // minor 1: half floats, 8 bytes a pixel
}
namespace color_space {
inline constexpr std::uint32_t unspecified = 0;    // as minor 0: the display's own, 8 bits a channel
inline constexpr std::uint32_t srgb = 1;
inline constexpr std::uint32_t extended_srgb = 2;  // sRGB's curve, carried on past 1.0 for light brighter than white
}

// Surface::cursor: how the pointer looks over the window. A number core does not know, or cannot show, is the arrow.
namespace cursor {
inline constexpr std::uint32_t arrow = 0, none = 1, context_menu = 2, help = 3, hand = 4, progress = 5, wait = 6, cell = 7,
    crosshair = 8, text = 9, vertical_text = 10, alias = 11, copy = 12, move = 13, no_drop = 14, not_allowed = 15, grab = 16,
    grabbing = 17, resize_n = 18, resize_e = 19, resize_s = 20, resize_w = 21, resize_ne = 22, resize_nw = 23, resize_se = 24,
    resize_sw = 25, resize_x = 26, resize_y = 27, resize_nesw = 28, resize_nwse = 29, resize_column = 30, resize_row = 31,
    all_scroll = 32, zoom_in = 33, zoom_out = 34;
}

struct FrameTick {
    std::uint64_t frame_number = 0;
    std::uint32_t width_px = 0, height_px = 0;
    float width_logical = 0.0f, height_logical = 0.0f, scale = 1.0f;
    // Minor 1. When the display will show this frame, in nanoseconds of std::chrono::steady_clock; 0: not known.
    std::uint64_t present_at_ns = 0;
    // How many times brighter than white the window's display shows now, and could: 1 for one that cannot, 0: not known.
    float headroom = 0.0f, potential_headroom = 0.0f;
    // Where the display's camera housing lies over the window, in points from its top left; all 0: nowhere.
    float notch_left = 0.0f, notch_top = 0.0f, notch_right = 0.0f, notch_bottom = 0.0f;
    // Core could not take the last surface it was given: this tick is answered with one, never with "unchanged".
    bool must_draw = false;
};

struct Surface {
    std::uint64_t frame_number = 0;
    std::uint32_t width_px = 0, height_px = 0;
    float scale = 1.0f;
    SurfaceKind kind = SurfaceKind::shm;
    std::uint32_t stride = 0, format = 0;
    // Minor 1. The tick's answer when nothing changed: the last surface stays, and no handle comes with it.
    bool unchanged = false;
    std::uint32_t color_space = color_space::unspecified;
    // The prompt's caret in this surface, in pixels from its top left; no width or height: none.
    std::uint32_t caret_x = 0, caret_y = 0, caret_width = 0, caret_height = 0;
    std::uint32_t cursor = cursor::arrow;
    // What is typed goes into a secret: the platform's secure keyboard entry, while the window has the keyboard.
    bool secret_input = false;
    // Another number whenever what is typed goes somewhere else than before: what an input method has under way was for
    // the place before, and core has it given up.
    std::uint32_t text_epoch = 0;
};

struct Input {
    InputKind kind = InputKind::key_down;
    std::uint32_t modifiers = 0, key_code = 0, key_sym = 0;
    bool repeated = false, composing = false;
    std::string text;
    float x = 0.0f, y = 0.0f, dx = 0.0f, dy = 0.0f;
    std::uint32_t button = 0, scroll_phase = 0;
    bool focused = false;
    std::uint32_t width_px = 0, height_px = 0;
    float scale = 1.0f;
    // Minor 1. button is 0 for the left (or only) one, 1 for the right, 2 for the middle; minor 0 is sent the left one's
    // events alone. A pointer that leaves the window with no button held is pointer_leave, at -1, -1.
    // On pointer_down and pointer_up, which click of a run it is: 1, 2 for a double click, 3...
    std::uint32_t clicks = 0;
    // On scroll: a wheel's lines, kScrollLinePoints points each in dx and dy.
    bool scroll_lines = false;
    // On composing text: the marked text's selection, in bytes of the whole marked text.
    std::uint32_t selection_start = 0, selection_end = 0;
    // On paste, and drop at x, y: everything the clipboard or the drag held, for the application to choose from. text;
    // the files' paths; an image as PNG, image_bytes long, in the file behind the message's handle; or read_failed.
    std::vector<std::string> files = {};
    std::uint64_t image_bytes = 0;
    bool read_failed = false;
};

struct Message {
    MessageKind kind = MessageKind::heartbeat;
    Hello hello;
    HelloReply hello_reply;
    Ready ready;
    Heartbeat heartbeat;
    Handover handover;
    Channel channel;
    ProcessRequest process_request;
    ProcessNotice process_notice;
    FrameTick frame_tick;
    Surface surface;
    Input input;
    platform::Handle handle;
};

struct Limits {
    std::uint32_t major = kInterfaceMajor, minor = kInterfaceMinor;
    std::size_t max_frame_bytes = kMaxFrameBytes;
    int io_timeout_ms = 5000;
    RescueChord rescue;
    bool enforce_target_state_epoch = false;
    std::uint64_t target_min_state_epoch = 0, target_current_state_epoch = 0;
};

const char* kind_name(MessageKind kind);
// The exit status of an application side whose open was refused by what a person can mend (its configuration does not
// read, another process holds its lock): the build is not at fault. `core app` then says REFUSED and the reason on its
// standard output, and the supervisor neither counts a crash nor shuns the build (core/supervisor/supervisor.h).
inline constexpr int kOpenRefusedExit = 78;

// What an application's server says between its hello and its ready while it opens its store: once a second, on a channel
// message of this name. Core waits for the ready as long as it goes on saying so (core/supervisor/supervisor.h). One that
// cannot open closes the channel with the reason, which Nexus.app shows (app/engine/application_pair.h).
inline constexpr char kOpeningChannel[] = "nexus.runtime.opening";

const char* phase_name(Phase phase);
bool valid_rescue_chord(const RescueChord& rescue);
bool is_rescue_chord(const Input& input, const RescueChord& rescue = RescueChord{});

Status check_manifest(const Manifest& manifest, std::uint32_t core_major = kInterfaceMajor,
                      std::uint32_t core_minor = kInterfaceMinor);
Status check_hello_reply(const Hello& sent_hello, const HelloReply& reply,
                         std::uint32_t expected_major = kInterfaceMajor);
Status check_state_epoch_compat(std::uint64_t cand_min, std::uint64_t cand_cur, std::uint64_t target_min, std::uint64_t target_cur);
Status check_rollback_compat(const Manifest& candidate, const Manifest& rollback_target);
Status encode_manifest(const Manifest& manifest, std::vector<std::uint8_t>& out);
Status decode_manifest(const void* data, std::size_t size, Manifest& out);

// `minor` is what the reader speaks: a later minor's fields are left out, and a message with no form in it is refused.
// Refused too_long past max_frame_bytes, as Session::send then is, with nothing sent and the session as it was: a paste
// of more paths than a frame holds is dropped by its sender, and ends nothing.
Status encode_message(const Message& message, std::size_t max_frame_bytes, std::vector<std::uint8_t>& out,
                      std::uint32_t minor = kInterfaceMinor);
Status decode_message(const void* data, std::size_t size, Message& out);

// Makes `message`, an input, what a peer of `minor` can be sent: a paste's text is minor 0's text, and what it has no
// form for (a drop, a leave, a button that is not the left; a paste of files or an image alone) is false: send nothing.
bool input_for_minor(Message& message, std::uint32_t minor);

class Session {
public: explicit Session(Role role, Limits limits = Limits{});
    Session(Session&& o) noexcept;
    Session& operator=(Session&& o) noexcept;

    Phase phase() const { return phase_.load(std::memory_order_acquire); }
    bool has_peer() const { return has_peer_.load(std::memory_order_acquire); }
    Side peer_side() const { return peer_side_.load(std::memory_order_acquire); }
    const Hello& peer_hello() const { return peer_hello_; }
    // From here on, for each message: a hello may be given longer.
    void set_io_timeout(int ms) { limits_.io_timeout_ms = ms; }
    // The minor both sides speak: the lower of the two, 0 before the handshake.
    std::uint32_t agreed_minor() const { return minor_.load(std::memory_order_acquire); }
    std::uint64_t hello_count() const { return hello_count_.load(std::memory_order_acquire); }
    std::uint64_t delivered_count() const { return delivered_count_.load(std::memory_order_acquire); }

    // Waits for the connection to take it, up to Limits::io_timeout_ms; what post() kept goes first.
    Status send(const platform::Handle& connection, const Message& message);
    // Never waits (on Windows as write_some_now): what the connection does not take now is kept here, in order, and
    // flush() sends more of it. A peer that does not read costs the sender no time; how much may wait for it (unsent)
    // is the sender's to bound.
    Status post(const platform::Handle& connection, Message message);
    Status flush(const platform::Handle& connection);
    std::size_t unsent() const { return unsent_bytes_ + (unsent_.empty() ? 0 : 1); }  // a descriptor alone counts too
    Status recv(const platform::Handle& connection, Message& out);
    Status poll_recv(const platform::Handle& connection, Message& out, bool& ready);
    Status accept_hello(const platform::Handle& connection, Hello& out_hello);
    Status client_handshake(const platform::Handle& connection, const Hello& hello, HelloReply* out_reply = nullptr);

private: Status check_limits() const;
    Status validate_send(const Message& message) const;
    Status validate_recv(const Message& message);
    Status encode_frame(const Message& message, std::vector<std::uint8_t>& out) const;
    void sent(const Message& message);
    Status fail_transport(const Status& s);
    struct Unsent {
        std::vector<std::uint8_t> bytes;
        std::size_t at = 0;
        platform::Handle handle;    // goes after the bytes
    };
    std::deque<Unsent> unsent_;
    std::size_t unsent_bytes_ = 0;
    bool handle_waited_for_ = false;    // rx_buf_ holds a whole frame whose handle has not come, since handle_since_
    std::chrono::steady_clock::time_point handle_since_{};
    Status validate_rx_header(std::uint32_t& out_len);
    Status poll_recv_with_timeout(const platform::Handle& connection, Message& out, bool& ready, int handle_timeout_ms);
    std::vector<std::uint8_t> rx_buf_;

    Role role_;
    Limits limits_;
    std::atomic<Phase> phase_{Phase::awaiting_hello};
    std::atomic<bool> has_peer_{false}, hello_sent_{false}, hello_reply_sent_{false}, refusal_sent_{false};
    std::atomic<Side> peer_side_{Side::server};
    Hello peer_hello_;
    std::atomic<std::uint64_t> hello_count_{0}, delivered_count_{0};
    std::atomic<std::uint32_t> minor_{0};
    std::vector<std::uint8_t> send_buf_, recv_buf_, decode_region_;
};

}  // namespace nexus::core::interface
