// nexus application, layer A7: nexus_duty, the AI's own presence (docs/coming-back.md), ported from v1's
// Hub::setDuty (src/sync/hub.cpp). The broker checks the call and names the caller; a DutyHost keeps the presence and
// holds other AIs' messages while the AI is off (the A9 bus: app/broker/bus_duty_host.h).
#pragma once

#include <string>

#include "app/broker/ledger_view.h"
#include "app/broker/json.h"
#include "app/broker/ssh_github.h"
#include "app/broker/traits.h"

namespace nexus::app::broker {

// One checked nexus_duty call. ai and session_id come from the server-bound caller, never from the arguments.
// An empty state asks what the presence is; until and note are then not used (as in v1).
struct DutyAsk {
    std::string ai;
    std::string session_id;
    std::string state;  // "", "on", "available" or "off"
    std::string until;  // "", "+<n>m", "+<n>h" or a UTC time "YYYY-MM-DDTHH:MM:SSZ"
    std::string note;   // "", or one line of at most kMaxDutyNoteBytes
    bool has_note = false;
};

struct [[nodiscard]] DutyAnswer {
    bool ok = false;
    std::string text;  // the answer to the AI when ok, else why it was refused
};

class DutyHost {
public:
    virtual ~DutyHost() = default;
    virtual DutyAnswer duty(const DutyAsk& ask) = 0;
};

// A checked nexus_bus_status read or presence write. The caller is the connection, not a field of this.
struct PeerBusQuery {
    std::string action;
    std::string id;
    std::string name;
    std::string text;
    std::string taking;
    bool has_text = false;
    bool has_taking = false;
    bool has_on = false;
    bool has_off = false;
    std::string on;
    std::string off;
};

class PeerBusHost {
public:
    virtual ~PeerBusHost() = default;
    virtual DutyAnswer peer_send(const CallerContext& caller, const std::string& to,
                                 const std::string& subject, const std::string& body, const std::string& reply_to) = 0;
    // What the bus and the session manager know is in flight for the caller, for nexus_own list. Not ok: the refusal.
    virtual DutyAnswer peer_ledger(const CallerContext& caller, LedgerView& out) = 0;
    // delivery, who, pending, show agents, show codex-agents, show codex-wake, status, notify.
    virtual DutyAnswer peer_query(const CallerContext& caller, const PeerBusQuery& query) = 0;
    virtual bool is_outside_recipient(const std::string&) const { return false; }
};

inline constexpr std::size_t kMaxDutyNoteBytes = 200;

// The answers v1 gives (src/sync/hub.cpp Hub::setDuty), shared by every DutyHost.
inline constexpr const char* kDutyOffAnswer =
    " Other AIs' messages wait for you: nexus holds theirs and tells each sender so; the person's prompts still "
    "come. Nothing is lost. Come back with nexus_duty on (or available).";
inline constexpr const char* kDutyAvailableAnswer =
    " Messages still come and wake you when idle, but never into a turn you are in.";
inline constexpr const char* kDutyStateRefusal = "Give state as on, available or off (or none, to ask what it is).";
inline constexpr const char* kDutyUntilRefusal =
    "Give until as +<n>m or +<n>h from now, or a UTC time after now such as 2026-12-01T18:00:00Z.";
inline constexpr const char* kDutyNoteRefusal = "Give the note as one line of at most 200 bytes.";
// The Claude driver's (drivers/claude/src/bus-sender.ts): v2's MCP server is the layer that refuses it now.
inline constexpr const char* kDutyNoStateRefusal = "Give until and note with a state.";
inline constexpr const char* kDutyCallerRefusal = "Ask from a configured nexus AI's conversation.";
// Session 0 is a call that came over no session's endpoint (seat_endpoints.h binds the rest).
inline constexpr const char* kSeatUnbound = "This call came from no open session, so it has no mail and can send none.";
inline constexpr const char* kSessionNotCallers = "This session is not this AI's.";

// The checks, in v1's order: the schema's (unknown keys, strings), until or note without a state (the driver's), the
// caller, state, until's shape. Until's time and the note (v1 oneLine) are the host's, so until stays before note.
BrokerInfraResult handle_duty(const CallerContext& caller, const JsonValue& args, DutyHost* host);

}  // namespace nexus::app::broker
