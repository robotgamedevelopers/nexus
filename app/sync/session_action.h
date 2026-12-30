// The person's acts on a session, up from the window to the server (v1.0.80 src/sync/actions.h). Each is a sync command
// of its own name, applied exactly once across a lost link (ServerSync's dedup) and answered by its CommandResult. The
// handler decides only whether the act may be asked; it is carried out after its commit from the same durable queue as
// the person's prompts (prompt_outbox.h), so a stop sent after a prompt is done after it, and one sent before, before.
//
// Which window asked is the connection's (ServerSync's bound client); a payload names the session, never who asks.
#pragma once

#include "sync.h"

#include <string>
#include <string_view>

namespace nexus::app::sync {

// v1 ActionKind::Stop: the blank slate of the session's AI. No text.
inline constexpr const char* kCmdSessionStop = "session.stop";
// v1 ActionKind::TakeQueue: the AI is given every queued prompt as one message. No text.
inline constexpr const char* kCmdSessionTakeQueue = "session.take_queue";
// v1 ActionKind::SetModel and SetEffort: `text`, or the harness's default when it is empty, from the next turn on
// (app/drivers/session_settings.cpp says which harnesses learn it).
inline constexpr const char* kCmdSessionSetModel = "session.set_model";
inline constexpr const char* kCmdSessionSetEffort = "session.set_effort";

// v1 ActionKind::SetAccount: `text`, an account linked to the session's AI, or "+next" and "+previous", from its next
// turn on (app/drivers/session_account.cpp).
inline constexpr const char* kCmdSessionSetAccount = "session.set_account";
// v1 ActionKind::Close with kArchiveClose: the session leaves every window and its driver ends; a load brings it back.
// No text.
inline constexpr const char* kCmdSessionClose = "session.close";
// v1 ActionKind::Load: the archived session is open again, under its own ID. No text.
inline constexpr const char* kCmdSessionLoad = "session.load";

// v1 ActionKind::Create with a source session, and the opening prompt that follows it (Action::opening): a new session of
// `ai` on the account, model and effort of `like` (an open session of its; empty: the AI's primary). Its answer is the
// name of the request, under which the roster says the session's ID or why there is none.
inline constexpr const char* kCmdSessionNew = "session.new";
// The opening prompt, `text`, by itself: the window sends it once the session is made and its page still in view. A person
// who has closed or left the page by then starts nothing, and an AI they stopped stays stopped (v1 sendAfterCreate).
inline constexpr const char* kCmdSessionOpening = "session.opening";

struct NewSessionRequest {
    std::string ai;
    std::string like;
    std::string name;       // its own from the start; empty for none
    std::string opening;    // sent to the AI first, as the person's, and shown nowhere; empty for nothing, or for one the
                            // window sends itself (kCmdSessionOpening), as every window does now
};

[[nodiscard]] store::Bytes encode_new_session_payload(const NewSessionRequest& req);
// False for malformed bytes, a `like` that is no session ID, a name that is none, and an opening past kMaxPromptBytes.
// The name comes back as /name would keep it.
[[nodiscard]] bool decode_new_session_payload(store::ByteSpan data, NewSessionRequest& out);

inline constexpr std::uint16_t kSessionActionFormatVersion = 1u;

[[nodiscard]] bool is_session_action(std::string_view command) noexcept;

struct SessionActionRequest {
    std::string session_id;
    std::string text;
};

[[nodiscard]] store::Bytes encode_session_action_payload(const SessionActionRequest& req);
// False for malformed bytes, a session id that is not canonical, text past kMaxPromptBytes, and text on an act that
// carries none.
[[nodiscard]] bool decode_session_action_payload(std::string_view command, store::ByteSpan data,
                                                 SessionActionRequest& out);

// Queues each act above when `validator` lets this window ask it of this session; any other command goes to `fallback`,
// or is refused with none.
[[nodiscard]] ServerSync::CommandHandler make_session_action_command_handler(PromptSessionValidator validator,
                                                                             ServerSync::CommandHandler fallback = {});

}  // namespace nexus::app::sync
