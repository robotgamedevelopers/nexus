// What a session is, apart from its transcript and queue (swap row t-sp-window-data, part 4): the AI it is
// with, the harness its driver runs, and the account, model and effort its turns run with. v1.0.80 carries
// these in every window's state as SessionInfo (src/sync/sessions.h: aiName, harness, account, model,
// effort); the window shows them in the tab's menu, /info and the account picker. Facts only: an empty
// account, model or effort is the harness's default, as in v1. Written by the server from the driver's
// session (app/engine/session_facts.h) when it changes; erased when the session closes.
#pragma once

#include "store.h"

#include <cstdint>
#include <optional>
#include <string>

namespace nexus::app::sync {

class WindowSync;

inline constexpr const char* kKindSessionInfo = "session_info";

struct SessionInfoRecord {
    std::uint64_t session_id = 0;
    std::string ai;
    std::string harness;
    std::string account;
    std::string model;
    std::string effort;
    bool operator==(const SessionInfoRecord& o) const noexcept {
        return session_id == o.session_id && ai == o.ai && harness == o.harness && account == o.account &&
               model == o.model && effort == o.effort;
    }
};

[[nodiscard]] store::Bytes encode_session_info_record(const SessionInfoRecord& rec);
[[nodiscard]] bool decode_session_info_record(store::ByteSpan data, SessionInfoRecord& out);
[[nodiscard]] std::optional<SessionInfoRecord> read_replicated_session_info(const WindowSync& win,
                                                                            std::uint64_t session_id);

}  // namespace nexus::app::sync
