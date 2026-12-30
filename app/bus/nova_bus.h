// The bridge's transport, the half that runs nothing: the nova-bus send command for one outbound message, and how
// its end is sorted into a RelayOutcome, both as v1's relay (src/server/bus_relay.cpp BusRelay::command, outcome)
// at v1.0.80. The engine runs the command walled, off the loop (app/engine walled runner), and hands its end here.
// Also the outside bus's own name and id rules, which the bus applies where an outside name or id is shown.
#pragma once

#include "bridge.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::bus {

// v1's deadline for one nova-bus send (src/server/bus_relay.h kDeadlineSeconds): inside the 30 s a driver waits.
inline constexpr std::uint64_t kNovaBusSendDeadlineS = 15;
// A name on the outside bus: v1 src/sync/bus_peer.h busPeerName (at most 128 bytes, these characters).
inline constexpr std::size_t kMaxBusPeerBytes = 128;
bool bus_peer_name(std::string_view name);
// An id on the outside bus ("1796003830024-0"): v1 src/sync/hub.cpp busId (digits with one inner '-'), at most 64
// bytes (v1 BusRelay::outcome's bound on the id nova-bus prints).
bool outside_bus_id(std::string_view id);

// v1.0.80 kPrefixedBusNamesDefault (src/server/home.h): bare --as <ai> by default unless prefixed names are turned on.
inline constexpr bool kPrefixedBusNamesDefault = false;

// The name a v2 AI goes by on the outside bus: <name> by default, or nexus/<name> with prefixed names (v1 outsideBusName).
std::string outside_bus_name(std::string_view ai, bool prefixed = kPrefixedBusNamesDefault);
// The words a nova-bus verb takes to act as ai: {"--as", <name>}, plus "--nexus-server" when prefixed (v1 outsideBusAs).
std::vector<std::string> outside_bus_as(std::string_view ai, bool prefixed = kPrefixedBusNamesDefault);
// Unix milliseconds stamped at the start of an outside bus stream id ("1796003830024-0"), or nullopt (v1 busStreamMs).
std::optional<std::uint64_t> outside_bus_stream_ms(std::string_view id);
// "Sent: <UTC>" or "Sent: at a time not known" when unix_ms == 0 (v1 busSentLine).
std::string outside_bus_sent_line(std::uint64_t unix_ms);

// One nova-bus send: its arguments after the program (send --as <name> [--nexus-server] --to <to> [--re <id>] --
// <subject> -) and what goes on its standard input (the body and a newline). A reply id is passed only when it is
// an outside bus id: nova-bus takes no other.
struct NovaBusSend {
    std::vector<std::string> args;
    std::string stdin_text;
};
// Refused bad_name, with the words its sender is told (finish Refused), for a recipient or sender that is not an
// outside bus name, or that begins with '-' and would be read as a flag (v1 src/sync/hub.cpp sendBus).
Status nova_bus_send(const OutboundMail& mail, bool prefixed, NovaBusSend& out);
inline Status nova_bus_send(const OutboundMail& mail, NovaBusSend& out) {
    return nova_bus_send(mail, kPrefixedBusNamesDefault, out);
}

// How a nova-bus send ended, as the runner reports it.
struct NovaBusSendEnd {
    bool launched = false;   // the program ran
    bool timed_out = false;  // cut at its deadline
    bool signaled = false;   // ended by a signal (exit_code is the signal)
    int exit_code = -1;
    std::string out;
    std::string err;
};

// What finish is given: the outcome, and its words (Relayed: the outside bus's id for it, if nova-bus printed one;
// Unknown: how it was cut; Refused: the cause).
struct RelayVerdict {
    RelayOutcome outcome = RelayOutcome::Unknown;
    std::string words;
};
// v1's sorting: exit 0 is relayed; a timeout or a signal is unknown (it may have been appended); any other end is
// refused for good (nova-bus refused it, or it could not be run), told to the sender with nova-bus's own words.
RelayVerdict sort_nova_bus_send(const OutboundMail& mail, const NovaBusSendEnd& end,
                                std::uint64_t deadline_s = kNovaBusSendDeadlineS);

}  // namespace nexus::app::bus
