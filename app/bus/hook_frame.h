// One delivery from a nova-bus hook's --exec helper, decoded (roadmap row 6.1, t-sp-bridge, the inbound side): the
// outside bus's id, the sender, the reply id or "-", the subject and the body, tab-separated and escaped (\t \n \r
// \\), ended by a line feed. As v1's decoder (src/server/bus_frame.cpp BusFrame::feed at v1.0.80), with the same
// bounds: the ids at most 64 bytes and stream ids ("1796003830024-0"), the sender and the subject at most one driver
// line (1 MiB) each, the sender an envelope sender (a peer name's characters, or one holding '/', which the bridge
// then refuses: it is read whole so that it is acknowledged and refused, never left to block the inbox), no escape in
// the sender, no unescaped carriage return, nothing after the line feed. No body is refused for its size (v1, owner
// 2026-11-30). It decodes incrementally: a chunk may end anywhere, inside an escape included.
//
// v1 stages a body past 4 KiB to an unlinked file as it arrives; v2 holds it in memory, because the bridge hands it
// to BusEngine::receive_bridge as a string and the bus keeps it in its record (InboundMail::body). Nothing here reads
// or writes a file, runs a program or waits.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace nexus::app::bus {

// v1's bounds (src/server/bus_frame.cpp kLimits): the ids 64 bytes, the sender and the subject a driver line each
// (src/driver/protocol.h kMaxLineBytes).
inline constexpr std::size_t kHookIdBytes = 64;
inline constexpr std::size_t kHookLineBytes = std::size_t{1} << 20;

// One delivery, whole.
struct HookDelivery {
    std::string id;        // the outside bus's id for it on this inbox
    std::string from;      // the sender's name on the outside bus
    std::string reply_to;  // the id it answers; empty for "-"
    std::string subject;
    std::string body;
    bool operator==(const HookDelivery& o) const {
        return id == o.id && from == o.from && reply_to == o.reply_to && subject == o.subject && body == o.body;
    }
};

// A stream id: digits, one '-', digits, neither side empty (v1 bus_frame.cpp streamId).
bool hook_stream_id(std::string_view s);
// A sender an envelope may name: a peer name's characters, of any length, or '/' (v1 sync/bus_peer.h
// busEnvelopeSender).
bool hook_envelope_sender(std::string_view s);

class HookFrame {
public:
    enum class Fed : std::uint8_t {
        Ok = 0,      // taken; more may follow until ended()
        Invalid = 1  // not a delivery: a malformed envelope, a field past its bound, or bytes after its end
    };
    Fed feed(std::string_view bytes);
    // Drops what was decoded and starts again (a cut delivery).
    void reset();
    bool ended() const { return ended_; }
    // Whole once ended().
    const HookDelivery& delivery() const { return msg_; }
    HookDelivery take() { return std::move(msg_); }
    // The part of the body decoded so far, taken out: a long one is written away as it comes, never held whole.
    std::string take_body() { return std::exchange(msg_.body, {}); }

private:
    HookDelivery msg_;
    bool ended_ = false;
    bool escaped_ = false;
    bool invalid_ = false;
    std::size_t field_ = 0;
};

// The whole of one delivery's bytes decoded at once: false when they are not exactly one delivery.
bool decode_hook_delivery(std::string_view bytes, HookDelivery& out);

}  // namespace nexus::app::bus
