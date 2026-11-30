// Driver errors in plain words. A driver's error (docs/driver-protocol.md: a code, a cause and a fix) and the
// server's own reports of a driver that failed (it crashed, broke the protocol, did not say hello, kept failing to
// start) are, to the person, raw text from deep inside nexus. Each is given a message id here, by its code and the
// words of its cause; the server policy words each id (policy/rules/config.json driver_messages, conversation.star's
// "driver_error" notice), naming the AI and its harness, saying what is happening and what the person can do. The
// transcript shows that sentence, and the technical text one click away (sync::SessionEntry::detailStart).
//
// Every error string the drivers emit (drivers/rpc/nexus_rpc, drivers/claude, policy/nexus_policy.py) and the server's
// own maps to an id other than kUnrecognized: tests/server/driver_messages_test.cpp reads the drivers' sources and
// fails on a string it does not map, so a new error string comes with its words.
//
// No OS, no time.

#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace nexus::server {

// The id of an error no rule maps: worded generally ("<AI>'s <harness> reported a problem").
inline constexpr std::string_view kUnrecognized = "unrecognized";

// The code the server gives its own reports of a failed driver (Supervisor::abandon), beside the drivers' codes
// (driver::errorCodeName: protocol, no-credential, session-not-found, harness, usage-limit, model-limit, other).
inline constexpr std::string_view kServerCode = "server";

// The code of the server's notice that it stopped starting a driver after kMaxFailedStarts failures in a row; its cause
// is the last failure's.
inline constexpr std::string_view kStartsHeldCode = "starts-held";

// The message id of an error of `code` whose cause (or the server's whole report) is `cause`. Rules are tried in
// order, the first that matches wins; matching ignores ASCII case.
std::string_view driverMessageId(std::string_view code, std::string_view cause);

// Every id driverMessageId can give, kUnrecognized among them: the policy must word each.
std::vector<std::string_view> driverMessageIds();

// The cause as a sentence for a message that quotes it ({cause}): without the launcher's "Nexus driver policy: "
// prefix, and its first letter upper-case.
std::string causeInWords(std::string_view cause);

// A harness's name as the person knows it: "codex" is "Codex". Empty: "harness".
std::string harnessName(std::string_view harness);

} // namespace nexus::server
