// nexus core, layer 1: the portable part of the Windows handle handoff (win32.cpp send_handle and
// recv_handle_timeout), so that a walk can run it over a fake of the OS (core/tests/handoff_walk.cpp, checked by
// models/CoreHandoffTrace.tla against models/CoreHandoff.tla).
//
// The sender stages a private duplicate of the handle in its own process and writes a frame: 'H', the staged
// handle's value, and a fresh random nonce. Two named objects carry the handoff, named by the sender's pid, the
// handle value and the nonce: a one-shot claim (whoever takes it, the receiver to duplicate or the sender to cancel,
// is the only one that may) and the ACK, which the receiver sets after its duplicate. The receiver duplicates the
// staged handle into itself and never closes anything in the sender: only the owner of a handle closes it. The
// sender closes its staged duplicate when the ACK is set, or when its deadline passes or its channel closes and it
// takes the claim itself, or when the receiver that took the claim has died. The nonce in the names means a stale or
// replayed frame, or one naming a handle value since reused, opens nothing and so can neither take nor ACK another
// handoff.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace nexus::core::platform::handoff {

constexpr std::size_t nonce_bytes = 16;
constexpr std::size_t frame_bytes = 1 + 8 + nonce_bytes;
constexpr unsigned char frame_tag = 'H';

using Nonce = std::array<unsigned char, nonce_bytes>;

struct Frame {
    std::uint64_t handle = 0;
    Nonce nonce{};
};

// The frame as written: the tag, the handle value (the sender's byte order: both ends are one machine), the nonce.
inline void encode(const Frame& frame, unsigned char out[frame_bytes]) {
    out[0] = frame_tag;
    std::memcpy(out + 1, &frame.handle, sizeof frame.handle);
    std::memcpy(out + 1 + sizeof frame.handle, frame.nonce.data(), nonce_bytes);
}

// False for a frame that names no handle: another tag, a zero value, or one that is negative as a signed pointer
// (a pseudo-handle such as INVALID_HANDLE_VALUE or GetCurrentProcess()).
inline bool decode(const unsigned char in[frame_bytes], Frame& frame) {
    if (in[0] != frame_tag) return false;
    std::memcpy(&frame.handle, in + 1, sizeof frame.handle);
    std::memcpy(frame.nonce.data(), in + 1 + sizeof frame.handle, nonce_bytes);
    return frame.handle != 0 && static_cast<std::int64_t>(frame.handle) > 0;
}

enum class Object { claim, ack };

// A handoff's object name, without the namespace prefix (win32.cpp puts it in the session's Local\ namespace):
// nx-hc-<pid>-<handle>-<nonce in hex> for the claim, nx-ha-... for the ACK.
inline std::string object_name(Object object, std::uint32_t sender_pid, const Frame& frame) {
    static const char hex[] = "0123456789abcdef";
    std::string name = object == Object::claim ? "nx-hc-" : "nx-ha-";
    name += std::to_string(sender_pid) + "-" + std::to_string(frame.handle) + "-";
    for (unsigned char b : frame.nonce) {
        name += hex[b >> 4];
        name += hex[b & 0xf];
    }
    return name;
}

// What the sender does with one staged duplicate when its wait for the ACK ends (the ACK set, or `deadline`: the
// deadline passed or the channel closed): keep it (the receiver holds the claim and is between its duplicate and
// its ACK), or close it, and why. Os (the sender's view of one handoff) answers:
//   bool acked()           the ACK is set
//   bool take_claim()      takes the claim if it is free (atomically: one of the two sides wins)
//   bool receiver_alive()  the receiving process has not ended
enum class Settle { keep, acked, expired, orphaned };

template <class Os>
Settle settle(Os& os, bool deadline) {
    if (os.acked()) return Settle::acked;
    if (!deadline) return Settle::keep;
    if (os.take_claim()) return Settle::expired;  // the receiver can no longer take it
    if (!os.receiver_alive()) return Settle::orphaned;  // it took the claim and died before its ACK
    return Settle::keep;
}

// The receiver's take, in its one order. Os (the receiver's view of the handoff the frame names) answers:
//   bool open()        opens both objects by the frame's name; false when nothing is named so
//   bool take_claim()  takes the claim if it is free
//   bool duplicate()   duplicates the staged handle into the receiver, never closing the sender's
//   void set_ack()     sets the ACK
//   void close()       closes the objects it opened
// The ACK is set whether or not the duplicate succeeded: either way the sender may close its own copy now.
enum class Take { taken, unknown, claimed, failed };

template <class Os>
Take take(Os& os) {
    if (!os.open()) return Take::unknown;
    if (!os.take_claim()) {
        os.close();
        return Take::claimed;
    }
    const bool duplicated = os.duplicate();
    os.set_ack();
    os.close();
    return duplicated ? Take::taken : Take::failed;
}

}  // namespace nexus::core::platform::handoff
