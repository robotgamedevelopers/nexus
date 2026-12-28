#pragma once

// What nexus asks a Muse host once its session is open and before the first prompt, one request at a time, each after the
// answer to the one before, as v1's muse() does (drivers/rpc/nexus_rpc/backends.py:2888-2908 and muse_sweep, :1009-1043):
//   session/setApprovalMode   a conversation begun with another mode is set to the one nexus answers for;
//   session/setModel          a resumed conversation on another model than the one chosen;
//   view/subscribe            from the cursor the open gave;
//   subagent/list, and subagent/close for each child it holds that has not ended: Muse runs sub-agents in the host's own
//                             process, so none can be running yet, and each keeps a slot until it is closed.
// A refusal of one of the first three fails the start; the roster's are logged, and the next start tries again.
// The model is models/MuseHost.tla, with the initialize, initialized and open before it (sessions.cpp) and the model
// change before a prompt after it.

#include "json.h"

#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>

namespace nexus::app::drivers {

inline constexpr std::string_view kMuseApprovalMode = "promptUnmatched";

class MuseBoot {
public:
    MuseBoot() = default;
    // open: the result of session/start or session/resume; model: the one chosen for the session, "" for none; ended: why
    // the last host ended, "" where that is not known.
    MuseBoot(const JsonValue& open, std::string session, std::string_view model, std::string ended = {});

    bool done() const { return calls_.empty(); }
    const std::string& method() const { return calls_.front().method; }
    // The line of the request that is next. command_id: an id of its own, for those that change something.
    std::string line(std::uint64_t req_id, const std::string& command_id) const;
    // Its answer. The words of a refusal that fails the start; else nothing, and the next request is due. log: what the
    // server's log is told.
    std::optional<std::string> answered(const JsonValue& doc, std::string* log);

private:
    struct Call {
        std::string method;
        JsonValue::Object params;
    };
    std::string session_;
    std::string ended_;
    std::deque<Call> calls_;
};

// session/setModel's request (muse_model, backends.py:2845-2849: the model is a struct, not a string).
std::string muse_set_model_line(std::uint64_t req_id, const std::string& command_id, std::string_view session,
                                std::string_view model);
// v1's words for a refused call (driver.py refused()): the harness's own message in one line, cut.
std::string refused_words(std::string_view method, const JsonValue* error);
// An MSP command id: a UUIDv7 of now_ms and 62 random bits, so that no two hosts of one conversation use the same.
std::string new_muse_command_id(std::uint64_t now_ms);

}  // namespace nexus::app::drivers
