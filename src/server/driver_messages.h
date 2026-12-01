// Driver errors in plain words. A driver's error (docs/driver-protocol.md: a code, a cause and a fix) and the
// server's own reports of a driver that failed (it crashed, broke the protocol, did not say hello, kept failing to
// start) are, to the person, raw text from deep inside nexus. Each is given a message id by the server policy's rules
// (policy/rules/server/classify.star, docs/policy.md "Classifying driver errors"), by its code and the words of its
// cause: this file hands the two over and takes the id back. The server policy words each id (policy/rules/config.json
// driver_messages, conversation.star's "driver_error" notice), naming the AI and its harness, saying what is
// happening and what the person can do. The transcript shows that sentence, and the technical text one click away
// (sync::SessionEntry::detailStart).
//
// Every error string the drivers emit (drivers/rpc/nexus_rpc, drivers/claude, policy/nexus_policy.py) and the server's
// own maps to an id other than kUnrecognized: tests/server/driver_messages_test.cpp reads the drivers' sources and
// fails on a string it does not map, so a new error string comes with its words.
//
// No OS, no time. The rules are read from the applied server bundle (classifyWith) or this build's packaged rules.

#pragma once

#include <functional>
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

// The code of the server's notice that an AI starts a fresh harness session, given a summary of the conversation (its
// account or working folder changed: Supervisor::startDriver). Told in the log only.
inline constexpr std::string_view kSessionFreshCode = "session-fresh";

// The server policy bundle the rules are read from (nexus-server's policy.bundle.json), asked at each classification,
// so an applied edit of classify.star changes the next error's id with no rebuild and no restart. Unset, or a path to
// no file: this build's packaged rules. nexus-server sets it at start and clears it (an empty function) as it ends.
void classifyWith(std::function<std::string()> bundlePath);

// The message id of an error of `code` whose cause (or the server's whole report) is `cause`: the server policy's
// decide("driver_message"). Rules are tried in order, the first that matches wins; matching ignores ASCII case. An
// applied policy that fails or answers no id is said in the log, and the packaged rules answer; kUnrecognized when
// neither does. The view stays valid for the life of the process.
std::string_view driverMessageId(std::string_view code, std::string_view cause);

// Every id driverMessageId can give, kUnrecognized among them: the policy must word each.
std::vector<std::string_view> driverMessageIds();

// What the person is told of a failure with this id. Glenn, live, 2026-11-29: "Hide these. they don't really add value
// to me. they are just noise." and "if the session is broken, just make the cursor red. the end." So a failure is
// never a transcript item: it goes to the server log with its cause, and a broken session shows its state cursor red.
//   Shown   - an answer to something the person just asked for (a model, an effort, a setting, a pasted image, a
//             conversation that restarts fresh): not a failure of the session, so it stays a notice.
//   Quiet   - the server stopping, or a session that starts afresh with a summary: logged, shown nowhere, and the session is not broken (it is idle again when the
//             server is back).
//   Broken  - everything else (sign-in needed, a limit, a harness that failed or will not start, a crash, a turn that
//             ended in an error): logged, and the session's state cursor is red until it works again.
enum class MessageShown { Shown, Quiet, Broken };
MessageShown driverMessageShown(std::string_view id);

// The cause as a sentence for a message that quotes it ({cause}): without the launcher's "Nexus driver policy: "
// prefix, and its first letter upper-case.
std::string causeInWords(std::string_view cause);

// A harness's name as the person knows it: "codex" is "Codex". Empty: "harness".
std::string harnessName(std::string_view harness);

} // namespace nexus::server
