// nexus application, layer A7: nexus_duty, the AI's own presence (docs/coming-back.md), ported from v1's
// Hub::setDuty (src/sync/hub.cpp). The broker checks the call and names the caller; a DutyHost keeps the presence and
// holds other AIs' messages while the AI is off (the A9 bus: app/broker/bus_duty_host.h).
#pragma once

#include <string>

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

inline constexpr std::size_t kMaxDutyNoteBytes = 200;

// The answers v1 gives (src/sync/hub.cpp Hub::setDuty), shared by every DutyHost.
inline constexpr const char* kDutyOffAnswer =
    " Other AIs' messages wait for you: nexus holds theirs and tells each sender so; the person's prompts still "
    "come. Nothing is lost. Come back with nexus_duty on (or available).";
inline constexpr const char* kDutyAvailableAnswer =
    " Messages still come and wake you when idle, but never into a turn you are in.";

// The checks are v1's tools.json schema and Hub::setDuty's: unknown keys, state, until's shape, note's one line.
BrokerInfraResult handle_duty(const CallerContext& caller, const JsonValue& args, DutyHost* host);

}  // namespace nexus::app::broker
