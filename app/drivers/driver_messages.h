// What the person is told of a driver's failure, as v1.0.80 tells it (src/server/driver_messages.h): each error has a
// message id, by its code and the words of its cause, and most ids are not told in the transcript at all: the log has
// them, and a session that is broken shows its state cursor red. The few that are told get a plain sentence
// (scripts/views/driver_messages.star), with the technical text after it, one click away
// (SessionSnapshot::TranscriptItem::detail_start). No OS, no time.
#pragma once

#include "protocol.h"

#include <string>
#include <string_view>

namespace nexus::app::drivers {

inline constexpr std::string_view kUnrecognized = "unrecognized";
// The code of the server's own reports of a failed driver, and of its notices that it stopped starting one and that a
// session begins afresh, beside the drivers' codes (driver_error_code_name).
inline constexpr std::string_view kServerCode = "server";
inline constexpr std::string_view kStartsHeldCode = "starts-held";
inline constexpr std::string_view kSessionFreshCode = "session-fresh";

// A driver's error code as the driver protocol names it (v1 src/driver/protocol.cpp errorCodeName).
[[nodiscard]] std::string_view driver_error_code_name(proto::ErrorCode code) noexcept;

// The message id of an error of `code` whose cause is `cause`: the first rule that matches wins, ASCII case ignored.
[[nodiscard]] std::string_view driver_message_id(std::string_view code, std::string_view cause);

// Shown: in the transcript. Quiet: logged alone. Broken: logged, and the state cursor is red until it works again.
enum class MessageShown { Shown, Quiet, Broken };
[[nodiscard]] MessageShown driver_message_shown(std::string_view id);

// The cause as a sentence for a message that quotes it: without the launcher's prefix, its first letter upper-case.
[[nodiscard]] std::string cause_in_words(std::string_view cause);

}  // namespace nexus::app::drivers
