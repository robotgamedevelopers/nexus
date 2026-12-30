// Engine Layer A10: Crash-Safe Window Prompt Outbox & Replicated Session Status (L3a).
// Bridges WindowSync::send_command("session.submit_prompt") -> ServerSync atomic tx ->
// durable outbox (Queued -> Dispatching -> erased) -> post-commit DriverSessionManager::submit_prompt,
// and replicates terminal failure / uncertain-dispatch status in kKindSessionStatus ("session_status")
// beside the transcript, a head (kKindSessionTranscript) and entry records (transcript_log.h).
#pragma once

#include "sync.h"
#include "session_cursor.h"
#include "session_called.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::sync {

// Forward declaration for the include order `session_cursor.h -> sync.h -> prompt_outbox.h`,
// where `session_cursor.h` has not yet reached `struct SyncedTranscriptEntry` when `sync.h`
// pulls in `prompt_outbox.h`. `SessionProjectionInput::transcript_entries` relies on C++17
// incomplete-type support in `std::vector` until `session_cursor.h` finishes defining it.
struct SyncedTranscriptEntry;
class TranscriptLog;

inline constexpr const char* kKindPromptOutbox = "__sync_prompt_outbox";
inline constexpr const char* kKindSessionPromptQueue = "session_prompt_queue";
inline constexpr const char* kKindSessionPromptsApplied = "session_prompts_applied";
inline constexpr const char* kKindSessionName = "session_name";
inline constexpr const char* kKindSessionStatus = "session_status";
inline constexpr const char* kCmdSessionSubmitPrompt = "session.submit_prompt";

inline constexpr std::uint16_t kSubmitPromptFormatVersion = 1u;
inline constexpr std::uint8_t kSessionStatusFormatVersion = 1u;
inline constexpr std::uint8_t kPromptOutboxFormatVersion = 1u;
// A row that carries an act on a session (session_action.h) and not a prompt; a prompt's row stays version 1.
inline constexpr std::uint8_t kActionOutboxFormatVersion = 2u;

inline constexpr std::size_t kMaxPromptSessionIdBytes = 128u;
inline constexpr std::size_t kMaxPromptBytes = 256u * 1024u;
inline constexpr std::size_t kMaxStatusCodeBytes = 64u;
inline constexpr std::size_t kMaxStatusMessageBytes = 4096u;

// Collision-free request_id derived from ServerSync's actual dedup identity
// (client_id, client_epoch, cmd_seq): "<len(client_id)>:<client_id>:<16-hex epoch>:<16-hex seq>".
// Returns true iff `sid` is a canonical positive decimal uint64 string ("1", "42", ...; no leading '0', sign, or whitespace).
[[nodiscard]] bool parse_canonical_session_id(std::string_view sid, std::uint64_t& out_sid) noexcept;

// A command's request id, which goes where every window reads: by the window's public name when the server gives one.
std::string command_request_id(const SyncCommand& cmd);
[[nodiscard]] std::string make_prompt_request_id(std::string_view client_id,
                                                 std::uint64_t client_epoch,
                                                 std::uint64_t cmd_seq);

struct SubmitPromptRequest {
    std::string session_id;
    std::string prompt;
};

struct SubmitPromptAck {
    std::string request_id;
    std::uint64_t enqueue_seq = 0;      // its place in the outbox, which only grows
};

struct PromptValidationLimits {
    std::size_t max_session_id_bytes = kMaxPromptSessionIdBytes;
    std::size_t max_prompt_bytes = kMaxPromptBytes;
};

[[nodiscard]] store::Bytes encode_submit_prompt_payload(const SubmitPromptRequest& req);
[[nodiscard]] bool decode_submit_prompt_payload(store::ByteSpan data,
                                                SubmitPromptRequest& out,
                                                const PromptValidationLimits& limits = {});

[[nodiscard]] store::Bytes encode_submit_prompt_ack(const SubmitPromptAck& ack);
[[nodiscard]] bool decode_submit_prompt_ack(store::ByteSpan data, SubmitPromptAck& out);

// The name the session menu shows, and that /name alone answers with (v1 sessionLabel, src/sync/tab_sessions.cpp):
// the person's own (session_name, SessionInfo::name), else the harness's (session_called, SessionInfo::harnessName),
// else the prompt's (SessionInfo::promptName, then the first person line). "Let's begin" names nothing. Empty shows
// as the configured label. A name set or cleared is silent. session_name is never rewritten from the other parts.
[[nodiscard]] std::string read_session_name(const store::Store& store, const std::string& session_id);
// The harness's name and the prompt's, copied from an import once, beside session_name and never over it.
// Copies import.v1_session's harness name and prompt name into session_called where that key has none yet. Leaves
// session_name and the import record as they are.
[[nodiscard]] store::Status note_imported_session_names(store::Store& store);
// The name a session with none of its own takes from the person's prompt; empty for one that gives none (a command).
[[nodiscard]] std::string session_name_of_prompt(std::string_view prompt);
// The text /name would keep; empty for text that is no name.
[[nodiscard]] std::string session_name_as_kept(std::string_view text);
[[nodiscard]] std::string read_replicated_session_name(const WindowSync& win, std::uint64_t session_id);

// Replicated per-session live/error status (separate kind "session_status" so v1 readers of
// "session_transcript" remain 100% compatible). Key in A2 Store: session_id string (e.g. "1").
struct SessionStatusRecord {
    std::string session_id;
    std::uint64_t open_turn_id = 0;
    bool driver_alive = false;
    bool driver_down = false;
    bool sign_in_held = false;
    bool credits_out = false;
    bool has_terminal_error = false;
    bool uncertain_dispatch = false;
    std::optional<std::int32_t> last_exit_status;
    std::string error_code;
    std::string error_message;
    std::string uncertain_request_id;

    bool operator==(const SessionStatusRecord& o) const noexcept {
        return session_id == o.session_id &&
               open_turn_id == o.open_turn_id &&
               driver_alive == o.driver_alive &&
               driver_down == o.driver_down &&
               sign_in_held == o.sign_in_held &&
               credits_out == o.credits_out &&
               has_terminal_error == o.has_terminal_error &&
               uncertain_dispatch == o.uncertain_dispatch &&
               last_exit_status == o.last_exit_status &&
               error_code == o.error_code &&
               error_message == o.error_message &&
               uncertain_request_id == o.uncertain_request_id;
    }
    bool operator!=(const SessionStatusRecord& o) const noexcept { return !(*this == o); }
};

[[nodiscard]] store::Bytes encode_session_status_record(const SessionStatusRecord& rec);
[[nodiscard]] bool decode_session_status_record(store::ByteSpan data, SessionStatusRecord& out);

[[nodiscard]] std::optional<SessionStatusRecord> read_replicated_session_status(
    const WindowSync& win, std::string_view session_id);
[[nodiscard]] std::optional<SessionStatusRecord> read_replicated_session_status(
    const WindowSync& win, std::uint64_t session_id);

[[nodiscard]] store::Status write_session_status_record(store::Store& store,
                                                        const SessionStatusRecord& rec);

// Window-side helper: a session's replicated transcript, its head and entry records assembled
// (transcript_log.h); a head written before that layout is read as it is.
[[nodiscard]] bool read_replicated_session_transcript(const WindowSync& win,
                                                      std::uint64_t session_id,
                                                      std::uint64_t& out_open_turn_id,
                                                      std::vector<SyncedTranscriptEntry>& out_entries);

// The newest prompt of a session's that the state the window holds has applied, by its place in the outbox (the ack's
// enqueue_seq): taken, queued or failed, what came of it was published before this said so (v1.0.80's nextAction). 0: none.
[[nodiscard]] std::uint64_t read_prompts_applied(const WindowSync& win, std::uint64_t session_id);

// The place of the last prompt or act that was put in the outbox, done or not. 0: none.
[[nodiscard]] std::uint64_t last_outbox_place(const store::Store& store);

// Crash-safe prompt outbox state machine:
//   1. CommandHandler (inside ServerSync's atomic A2 tx): writes state = Queued.
//   2. Drain step A (A2 tx BEFORE external submit_prompt): transitions Queued -> Dispatching.
//   3. External call (NO store tx held): DriverSessionManager::submit_prompt(...).
//   4. Drain step B (A2 tx AFTER external call): erases Dispatching row & publishes outcome.
//   5. Startup recovery (Engine::open() BEFORE drain): any Dispatching row is NEVER auto-replayed;
//      it is erased and surfaced as visibly uncertain (uncertain_dispatch = true).
enum class PromptOutboxState : std::uint8_t {
    Queued = 0,
    Dispatching = 1,
};

struct PromptOutboxRecord {
    std::string store_key;  // A2 Store key in kKindPromptOutbox (not serialized inside value)
    std::uint64_t enqueue_seq = 0;
    PromptOutboxState state = PromptOutboxState::Queued;
    std::string request_id;
    std::string client_id;
    std::uint64_t client_epoch = 0;
    std::uint64_t cmd_seq = 0;
    std::string session_id;
    std::string prompt;
    // Empty for a prompt; else the command name of an act on the session (session_action.h), `prompt` its text.
    std::string action;
    bool again = false;     // the server that was handing it over died, and it was put back: that is done once
};

[[nodiscard]] store::Bytes encode_prompt_outbox_record(const PromptOutboxRecord& rec);
[[nodiscard]] bool decode_prompt_outbox_record(store::ByteSpan data, PromptOutboxRecord& out);

// Validates session existence + ownership/authorization inside the ServerSync command transaction.
// Must return Status::ok() to allow enqueue; non-ok sets CommandResult{accepted=false, code=st.code, payload=st.message}.
using PromptSessionValidator = std::function<Status(const SyncCommand&, const SubmitPromptRequest&, store::Transaction&)>;

struct PromptDispatchOutcome {
    bool ok = false;
    std::uint64_t turn_id = 0;
    std::string error_code;
    std::string error_message;
};

using PromptDispatchFn = std::function<PromptDispatchOutcome(const PromptOutboxRecord&)>;
// True: the row stays as it is, queued, and what comes after it goes on.
using PromptHoldFn = std::function<bool(const PromptOutboxRecord&)>;
using PromptOutcomeFn = std::function<store::Status(const PromptOutboxRecord&, const PromptDispatchOutcome&)>;
using PromptUncertainFn = std::function<store::Status(const PromptOutboxRecord&)>;

// Enqueues a validated SubmitPromptRequest as Queued inside `tx` (same tx as ServerSync dedup).
[[nodiscard]] store::Status enqueue_prompt_in_tx(store::Transaction& tx,
                                                 const SyncCommand& cmd,
                                                 const SubmitPromptRequest& req,
                                                 std::string& out_request_id,
                                                 std::uint64_t* out_enqueue_seq = nullptr);

// The same, for an act on the session: cmd.name, with its text.
[[nodiscard]] store::Status enqueue_action_in_tx(store::Transaction& tx,
                                                 const SyncCommand& cmd,
                                                 const std::string& session_id,
                                                 const std::string& text,
                                                 std::string& out_request_id,
                                                 std::uint64_t* out_enqueue_seq = nullptr);

// Whether that act on that session waits in the outbox.
[[nodiscard]] bool action_waits_in_tx(const store::Transaction& tx, const std::string& session_id, std::string_view action);

// Builds a ServerSync::CommandHandler for kCmdSessionSubmitPrompt.
// Fails closed (Code::Refused) if `validator` is empty.
// If `fallback` is provided, non-prompt commands are forwarded to it; otherwise refused.
[[nodiscard]] ServerSync::CommandHandler make_submit_prompt_command_handler(
    PromptSessionValidator validator,
    PromptValidationLimits limits = {},
    ServerSync::CommandHandler fallback = {});

// What became of a prompt that was being handed over: Taken, the driver's stored record holds it, and it is done; Again, it
// never came that far, and goes in its place as if it had not been tried (v1 stores a prompt in the step that counts it,
// hub.cpp applyMessage, so none is lost and none goes twice), but once only: one that is caught there a second time may be
// what ends the server, and is Uncertain; Always, the same however often: a stop is never lost; Uncertain, nobody can say.
enum class PromptFate { Uncertain, Taken, Again, Always };
using PromptFateFn = std::function<PromptFate(const PromptOutboxRecord&)>;

// Startup recovery: scans kKindPromptOutbox. A prompt in Dispatching state goes as `fate` says; without one, or Uncertain,
// it is erased and reported as visibly uncertain (never auto-replayed). `fate` settles what Taken leaves to do. Queued rows are left for drain_prompt_outbox().
// An act on a session (PromptOutboxRecord::action) in Dispatching state goes back to Queued, in its place, and is done
// again, before anything sent after it: a stop is never lost, and a setting or a stop set twice is as set once (v1
// counts an action in the step that does it, so one cut short by a crash is applied again).
// Returns count of recovered uncertain rows.
[[nodiscard]] store::Status recover_prompt_outbox(store::Store& store,
                                                  const PromptUncertainFn& on_uncertain,
                                                  std::size_t* out_uncertain_count = nullptr,
                                                  const PromptFateFn& fate = {});

// Low-level atomic two-phase steps (also useful for deterministic crash-injection tests):
//   claim_next_queued_prompt: finds oldest Queued row and commits Queued -> Dispatching.
//   complete_dispatching_prompt: erases a Dispatching row after the external call returns.
[[nodiscard]] store::Status claim_next_queued_prompt(store::Store& store,
                                                     std::optional<PromptOutboxRecord>& out_claimed,
                                                     const PromptHoldFn& hold = {});
// The prompts that wait in the outbox, oldest first; no act on a session is among them.
[[nodiscard]] store::Status waiting_prompts(store::Store& store, std::vector<PromptOutboxRecord>& out);
[[nodiscard]] store::Status complete_dispatching_prompt(store::Store& store,
                                                        const std::string& store_key);

// Post-commit drain: loops claim_next_queued_prompt -> dispatch_fn -> complete_dispatching_prompt -> on_outcome.
// Returns count of drained rows in out_dispatched (if non-null).
[[nodiscard]] store::Status drain_prompt_outbox(store::Store& store,
                                                const PromptDispatchFn& dispatch_fn,
                                                const PromptOutcomeFn& on_outcome = {},
                                                std::size_t* out_dispatched = nullptr,
                                                const PromptHoldFn& hold = {});

// Standalone value input for projecting a driver session into its transcript records
// and kKindSessionStatus (terminal failure + uncertain dispatch), with zero dependency on app/drivers.
// The engine supplies the driver snapshot and any pending prompt delivery error.
struct SessionProjectionInput {
    std::uint64_t session_id = 0;
    std::string session_id_str;  // if empty, std::to_string(session_id) is used
    std::uint64_t open_turn_id = 0;
    std::vector<SyncedTranscriptEntry> transcript_entries;
    std::vector<std::string> queued_person_prompts;
    // The last place in the outbox of those among them that wait there still (an import that is held): said with them, in one
    // commit, so that the window that sent one stops showing its own. 0: none.
    std::uint64_t prompts_applied = 0;
    std::string growing_text;
    bool growing_peer = false;
    bool growing_continuing = false;
    bool driver_alive = false;
    bool driver_down = false;
    bool sign_in_held = false;
    bool credits_out = false;
    bool last_turn_errored = false;
    std::string last_error_code;
    std::string last_error_message;
    std::optional<std::int32_t> last_exit_status;
    bool uncertain_dispatch = false;
    std::string uncertain_request_id;
};

[[nodiscard]] bool decode_session_prompt_queue(store::ByteSpan bytes, std::vector<std::string>& out);

// Publish transcript, person prompt queue, and live status together. An unchanged projection is a no-op.
// The transcript is appended to (transcript_log.h): only the entries that changed and the head are
// written. `log` remembers what is stored so unchanged entries are not read back; without one the
// stored entries are read from the store on each call.
[[nodiscard]] store::Status publish_session_projection(store::Store& store,
                                                       const SessionProjectionInput& input,
                                                       bool* out_changed = nullptr,
                                                       TranscriptLog* log = nullptr);

}  // namespace nexus::app::sync
