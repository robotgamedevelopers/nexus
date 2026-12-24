// nexus core, layer 6: the core/application interface (docs/design/nexus-2.md, "The core/application interface").
// Versioned binary framing over layer 1's stream and handle passing, backed by core/schema/Core.schema (zero JSON),
// keeping version checks, pre-hello/duplicate-hello guards, bounded frames, and the structural rescue-chord guard so no
// application window can ever receive or swallow the rescue chord. Bound to core/models/CoreInterface.tla.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include "platform/platform.h"

namespace nexus::core::interface {

using platform::Status;

inline constexpr std::uint32_t kInterfaceMajor = 1, kInterfaceMinor = 0;
inline constexpr std::size_t kMaxFrameBytes = std::size_t(16) << 20;

std::uint64_t schema_build();

enum class Side : std::uint8_t { server = 1, window = 2 };
enum class MessageKind : std::uint8_t {
    hello = 1, hello_reply, ready, heartbeat, handover, channel, process_request, process_notice, frame_tick, surface, input
};
enum class ChannelOp : std::uint8_t { open = 1, data, close };
enum class ProcessOp : std::uint8_t { spawn = 1, hold, lend, stop };
enum class ProcessNoticeOp : std::uint8_t { spawned = 1, held, lent, stopped, exited, failed };
enum class SurfaceKind : std::uint8_t { iosurface = 1, dma_buf, shm, dxgi };
enum class InputKind : std::uint8_t {
    key_down = 1, key_up, text, pointer_down, pointer_up, pointer_move, pointer_cancel, scroll, resize, focus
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

struct FrameTick {
    std::uint64_t frame_number = 0;
    std::uint32_t width_px = 0, height_px = 0;
    float width_logical = 0.0f, height_logical = 0.0f, scale = 1.0f;
};

struct Surface {
    std::uint64_t frame_number = 0;
    std::uint32_t width_px = 0, height_px = 0;
    float scale = 1.0f;
    SurfaceKind kind = SurfaceKind::shm;
    std::uint32_t stride = 0, format = 0;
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

Status encode_message(const Message& message, std::size_t max_frame_bytes, std::vector<std::uint8_t>& out);
Status decode_message(const void* data, std::size_t size, Message& out);

class Session {
public: explicit Session(Role role, Limits limits = Limits{});
    Session(Session&& o) noexcept;
    Session& operator=(Session&& o) noexcept;

    Phase phase() const { return phase_.load(std::memory_order_acquire); }
    bool has_peer() const { return has_peer_.load(std::memory_order_acquire); }
    Side peer_side() const { return peer_side_.load(std::memory_order_acquire); }
    const Hello& peer_hello() const { return peer_hello_; }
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
    std::vector<std::uint8_t> send_buf_, recv_buf_, decode_region_;
};

}  // namespace nexus::core::interface
