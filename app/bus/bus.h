// Engine Layer A9: Native Durable Bus facade binding StoreBackend (A2), WakeSink (A8),
// SecretScanner (A3), and Clock into atomic CAS transactions.
#pragma once

#include "addressing.h"
#include "presence.h"
#include "scheduler.h"
#include "traits.h"
#include "types.h"

#include <functional>
#include <optional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::bus {

struct BusOptions {
    SecretPolicy secret_policy = SecretPolicy::Refuse;
    bool auto_dispatch = false;
    bool auto_commit_sink = false;
    // Retained for source compatibility. Elapsed time cannot establish non-acceptance.
    std::uint64_t pending_lease_ms = 600000;
    // Strict by default: a record at this build's own format version that fails to
    // decode refuses the load instead of being set aside, so an encoder/decoder bug
    // fails loudly instead of quietly dropping mail from delivery. The engine turns
    // it off explicitly (a damaged record must not stop nexus opening). A newer
    // build's record is set aside either way.
    bool strict_quarantine = true;
};

struct [[nodiscard]] DispatchReport {
    Status status;
    std::size_t attempted_messages = 0;
    std::size_t delivered_messages = 0;
    std::size_t wake_failed_messages = 0;
    std::string failure_detail;
};

struct DispatchScratch {
    StoredState raw;
    BusState st;
    bool cached_valid = false;
    std::uint64_t cached_version = 0;
    std::uint64_t cached_outside = 0;  // the store's outside_generation when cached_version was read
    std::string cached_bytes;
    std::string combined;
    WakeDeliveryRequest req;
};

class BusEngine {
public:
    using ReliesOnFn = std::function<bool(const std::string&, const std::string&)>;
    using OutsideRelayFn = std::function<Status(const std::string& endpoint, const SendRequest& req)>;
    // Optional live A3 redactor hook (e.g. backed by engine's shared vault::Redactor).
    // Returns scrubbed text (equal to input iff no registered/structural secret matched).
    using RedactorFn = std::function<std::string(std::string_view)>;

    BusEngine(StoreBackend& store, Clock& clock, SecretScanner& scanner, WakeSink& sink, BusOptions opts = {});

    // Server lifecycle & registry (#1016 §0-§2)
    Status init_home(std::string server_guid, std::string epoch = "0000000000000001");
    Status set_read_only(bool ro);
    Status retire_home();
    Status register_predecessor(std::string old_guid, std::uint64_t next_session_id);
    Status add_ai(std::string name, std::string default_instance = "local",
                  std::vector<std::string> outside_endpoints = {});
    Status add_outside_endpoint(std::string ai_name, std::string endpoint_name);
    Status remove_ai(std::string name);
    // A keyed backend may include an application record in the same commit as allocation.
    // The committer receives the CAS version, bus delta, and allocated session ID.
    using SessionCommit = std::function<Status(std::uint64_t, const KeyedDelta&, std::uint64_t)>;
    Status open_session(std::string ai_name, std::uint64_t& session_id_out, std::string slug = {},
                        std::string instance = "local", bool authoritative_acceptance = false,
                        const SessionCommit& commit = {});
    Status set_session_slug(std::uint64_t session_id, std::string slug);
    Status mark_session_replied(std::uint64_t session_id);
    // Archiving is undone by restore_session alone, the person's named load; no close or archive path reaches it
    // (AppBus.tla ArchivedStaysArchived).
    // What the prune forgot while it was archived (prune.h: finished mail with both ends closed) stays forgotten.
    Status archive_session(std::uint64_t session_id);
    // An archived session of this AI's, on this machine, open again under its own ID; Ok, changing nothing, when it is
    // open. Mail its close moved to another session stays there. A short address taken meanwhile stays with its taker.
    Status restore_session(std::uint64_t session_id, std::string_view ai_name);

    // Messaging & bridge (#1016 §3, bridge spec, secret scan)
    SendReceipt send(const SendRequest& req);
    // Whether send() would take the message now, and what it would send (subject and body as the secret scan leaves
    // them). Nothing is stored and nothing is sent: for a caller that must commit work of its own first.
    Status check_send(SendRequest& req);
    // Forgets the upstream ids with this prefix, for a sender that will never use them again. kOwnUpstreamPrefix is this
    // server's own: a bridge message that carries it is refused, so no peer can spend an id before we use it.
    static constexpr const char* kOwnUpstreamPrefix = "script/";
    Status forget_upstream_ids(std::string_view prefix);
    SendReceipt receive_bridge(const BridgeReceiveRequest& req);
    // A notice from nexus to an AI (its continuing session, or held until one opens): the bridge's word that a message
    // it relayed may or may not have reached its addressee.
    Status notice(std::string_view to_ai, std::string_view subject, std::string_view body);
    std::string delivery_status(std::string_view caller_ai, std::string_view message_id) const;
    struct TabSettings {
        std::string model;
        std::string effort;
    };
    std::string who(std::string_view name = {},
                    const std::map<std::uint64_t, TabSettings>& settings = {}) const;

    // What an AI says of itself (nexus_bus_status status). In memory, beside presence; who(name) prints it.
    struct SaidStatus {
        std::string text;
        std::string taking;
    };
    void set_said(std::string ai_name, SaidStatus said);
    SaidStatus said_status(std::string_view ai_name) const;
    // Friend-note kinds this AI has turned off (bitmask of NoteKind). In memory, on RuntimeAvailability.
    std::uint32_t notify_off(std::string_view ai_name) const;
    void set_notify_off(std::string ai_name, std::uint32_t kinds_off);
    // Empty when this session's driver has never been reported.
    std::optional<DriverSessionState> driver_state(std::uint64_t session_id) const;

    // Duty, availability & FriendNotes (v1.0.35 parity)
    Status set_duty(std::string_view ai_name, Duty duty, std::string_view until_text = {},
                    std::string_view note = {}, std::uint64_t caller_session = 0,
                    std::string* return_summary_out = nullptr);
    Presence presence(std::string_view ai_name) const;
    // Whether a one-shot wake that `ai_name` set for itself is still to come and `in` holds of the session it was set in
    // (0: not known). `in` must not call the bus. Reads the state the bus holds, without a copy of it.
    bool waits_on_own_wake(std::string_view ai_name, const std::function<bool(std::uint64_t)>& in) const;

    // Stop and stay stopped (app/common/stop_rule.h; v1 #1272, #1295, Hub::blankSlate and Hub::stopped).
    // The bus half of the person's stop: the AI is stopped (durably) first; every wake it set for itself is
    // cancelled; other AIs' waiting mail is held (STOPPED); its own waiting mail is RETURNED. Idempotent.
    Status stop_by_person(std::string_view ai_name, BusBlankSlate* out = nullptr);
    // The person's prompt to the AI ends its stop; held mail is released, in order, behind that prompt.
    Status prompted_by_person(std::string_view ai_name);
    /* A ready restart: clear the stop flag and keep mail held until the person prompts. */
    Status hold_for_person(std::string_view ai_name);
    /* Whether mail is held for the person's next prompt. An unreadable store answers true. */
    bool awaiting_person(std::string_view ai_name) const;
    /* Whether the person stopped the AI (an unreadable store answers true: no turn opens on a guess). */
    bool stopped(std::string_view ai_name) const;
    void set_availability(std::string ai_name, RuntimeAvailability avail);
    // The driver-fed holds of an AI (row 2.6), from DriverSessionManager state: a change is written into its
    // availability, held mail is released or held again, and every session's retry time is cleared. No change, no
    // write. Returns whether it changed.
    bool set_driver_holds(std::string ai_name, const DriverHolds& holds);
    // #1919 producer: record that this AI's health check timed out (Unknown — never red in who).
    // Bus-side only; the engine-side checker that calls this is wired separately.
    void set_health_unknown(std::string ai_name, bool unknown);
    void on_driver_state(std::uint64_t session_id, DriverSessionState st);
    // Polls report a timestamp only when a turn changes. Retain bus delivery and
    // restart history across other polls.
    void on_driver_poll(std::uint64_t session_id, DriverSessionState st);
    void set_relies_on_fn(ReliesOnFn fn);
    // What an AI left running, one line each, for its return summary (the engine's ledger). Asked and told with the bus
    // locked: neither may call the bus.
    using LeftRunningFn = std::function<std::vector<std::string>(const std::string& ai)>;
    // `told`: the lines of it that a summary named, once the AI was given that summary.
    using LeftRunningToldFn = std::function<void(const std::string& ai, const std::vector<std::string>& lines)>;
    void set_left_running_fn(LeftRunningFn fn, LeftRunningToldFn told = {});
    // What of it is past the time the AI gave, a sentence each, for what changed in the summary: one is
    // reason enough for a summary. `told` is given every line the summary named, these among them.
    void set_due_declarations_fn(LeftRunningFn fn, LeftRunningToldFn told = {});
    // Whether a turn whose prompt has a return summary waits a little for what the summary is to say: what waits for the
    // session is then not taken yet. Asked with the bus locked, as the two above.
    using SummaryWaitsFn = std::function<bool(const std::string& ai, std::uint64_t session_id)>;
    void set_summary_waits_fn(SummaryWaitsFn fn);
    // The return summary for a turn that the person's prompt opens; that `given`, what of it the turn's prompt
    // had, is written to its driver ("" when there was none to give).
    std::string return_summary(std::uint64_t session_id) const;
    Status return_summary_given(std::uint64_t session_id, std::string_view given);
    void set_outside_relay_fn(OutsideRelayFn fn);
    void set_redactor(RedactorFn fn);
    void update_friends(const std::vector<FriendStatus>& friends,
                        const std::vector<Undelivered>& landed = {});
    std::vector<std::string> take_ready_friend_notes(std::string_view ai_name);
    std::vector<std::string> friends_to_wake(const std::function<bool(const std::string&)>& working) const;

    // Dispatch & A8 vendor turn reconciliation (#1016 §3.5)
    DispatchReport dispatch_session(std::uint64_t session_id);
    DispatchReport dispatch_session(std::uint64_t session_id, DispatchScratch& scratch, bool replay_only = false);
    std::size_t dispatch_cut_replays();
    std::size_t dispatch_all();
    Status confirm_vendor_turn(std::uint64_t session_id, std::uint64_t attempt_id, std::string vendor_turn_id);
    Status on_driver_exit(std::uint64_t session_id);
    Status reconcile_pending(std::uint64_t session_id);
    Status simulate_restart_recovery();
    // Replay peer mail by the globally unique attempts recorded in a cut turn. An unwritten attempt waits again
    // without a warning; a maybe-read attempt warns the recipient to check before acting. Matching delivered and
    // pending records are eligible. Timers and other attempts keep their normal recovery. Repeating the call is safe.
    Status give_cut_turn_again(const std::vector<std::uint64_t>& unwritten_attempts,
                               const std::vector<std::uint64_t>& maybe_read_attempts);
    Status migrate_legacy();

    // Scheduled wakes & repeating timers (at/in/every/key/cancel)
    ScheduleReceipt schedule(const ScheduleRequest& req);
    Status cancel_wake(std::string_view actor_ai, std::string_view wake_id, std::string* summary_out = nullptr);
    std::string scheduled(std::string_view ai_name, std::uint64_t caller_session = 0) const;
    std::size_t tick();

    // Shared / Directed / Private Board
    // A keyed backend may put the note's own records (its files) in the same commit as the note: the committer
    // receives the CAS version, the bus delta and the new note's id, and must commit the delta itself.
    using BoardCommit = std::function<Status(std::uint64_t, const KeyedDelta&, const std::string&)>;
    BoardPostReceipt board_post(const BoardPostRequest& req, const BoardCommit& commit = {});
    std::string board(std::string_view ai_name, bool all = false) const;
    Status board_read(std::string_view ai_name, std::string_view note_id,
                      BoardNote& note_out, std::string& formatted_out) const;
    BoardTakeReceipt board_take(std::string_view ai_name, std::string_view note_id);

    // Raw stored BusState for tests and migration (app/migration/handover.cpp) only — not an AI/user read surface.
    BusState snapshot() const;
    Status snapshot_checked(BusState& out) const;
    std::vector<BusMessage> messages_for_session(std::uint64_t session_id) const;

    // Test-only fault injection (for TLA+ trace walk rejection witnesses).
    void set_fault_for_test(BusFault fault);
    // The backend this bus commits through, for a caller that adds its own records to a bus commit
    // (app/broker/board_bus_host.cpp: a note and its files in one store transaction).
    StoreBackend& store_backend() { return store_; }

    // Set-aside records (AppBus.tla SetAside, Revive, NoticeAside). settle_set_aside makes the one commit that
    // moves every record this load sets aside into bus.quarantine and drops the quarantine copy of every record
    // it revives; with nothing to move, or a read-only home, it commits nothing. Any other commit moves them too.
    // The moving commit also writes, durably, that a notice is owed for each record (bus.aside_owed); a revival
    // drops its record's owed notice in its own commit.
    Status settle_set_aside();
    // The notices owed, from the store: what the person is still to be told. Cheap when none can be owed (none
    // written since this engine last found none), so the engine asks on every bus tick.
    std::vector<SetAsideMove> owed_set_aside_notices();
    // The person has been told of these (the notice is saved): their owed marks are erased in one commit. Called
    // only after the notice is saved, so a restart in between tells again, never never.
    Status told_set_aside(const std::vector<SetAsideMove>& told);

private:
    friend struct BusRetryWalkProbe;
    // One call only: a rejected merged take already consumed these notices.
    struct ReplayRetry {
        std::optional<std::uint64_t> order;  // ordinary mail has rank zero
        WakeDeliveryOutcome::Split split = WakeDeliveryOutcome::Split::None;
        bool new_mail = false;
        std::string summary;
        std::vector<std::string> named;  // what the AI left running, as `summary` was built of it
        std::string friend_notes;
    };
    // The return summary, with what the AI left running (`lines`: all of it, none when there is no summary): each line whole
    // in the first summary of the session that names it, and counted in later ones while it does not change (v1
    // hub.cpp returnSummary; here kept in memory, so a restarted server names each once more).
    std::string return_summary_locked(const BusState& st, std::uint64_t session_id, const ReliesOnFn& relies,
                                      bool woke_from_off_duty, std::uint64_t now_ms, std::vector<std::string>& lines) const;
    // The AI was given a summary with these lines.
    void told_running_locked(std::uint64_t session_id, const std::string& ai, const std::vector<std::string>& lines);
    std::map<std::uint64_t, std::set<std::string>> told_running_;
    DispatchReport dispatch_batch(std::uint64_t session_id, DispatchScratch& scratch, bool replay_only,
                                  ReplayRetry& retry);
    using KeyedCommit = std::function<Status(std::uint64_t, const KeyedDelta&)>;
    // send, with shown_reply_to in the prompt's "In reply to:" line when the request has no v2 reply_to of its own.
    SendReceipt send_shown(const SendRequest& req, std::string_view shown_reply_to, SendRequest* check_only = nullptr);
    Status mutate(const std::function<Status(BusState&)>& fn, const KeyedCommit& commit = {});
    Status mutate_writable(const std::function<Status(BusState&)>& fn, const KeyedCommit& commit = {});
    BusState load_unlocked() const;
    Status load_checked_unlocked(BusState& out) const;
    // The bus as far as one message needs it: the meta and that message alone where the store reads one record.
    Status load_for_message_unlocked(const std::string& message_id, BusState& out) const;
    void refresh_held_locked(BusState& st, std::uint64_t now_ms) const;
    void release_held_if_ready_locked(BusState& st, std::uint64_t now_ms) const;
    Status reconcile_state_locked(BusState& st, std::uint64_t session_id, bool driver_exited, std::uint64_t now_ms);
    // Audit 06 M1 (row 3.8 BUS-1): what the driver answered for a delivery whose finish commit was refused. The
    // take is durable (TakenPending) and the driver has its answer, so the bus keeps the answer and records it with
    // the next commit for that tab: the take guard then never holds the tab behind it, and no probe requeues it.
    struct UnrecordedFinish {
        std::uint64_t attempt_id = 0;
        WakeDeliveryOutcome outcome;
        std::uint64_t finish_ms = 0;
        std::optional<std::set<std::uint64_t>> included_unknown;
    };
    Status record_finish_locked(std::uint64_t session_id, const UnrecordedFinish& fin, DispatchReport& rep);
    Status record_unrecorded_finish_locked(std::uint64_t session_id);
    void notify_sent_and_bridge_withdraw(BusState& st, std::string_view reserved_lower);
    ScanResult scan_text(std::string_view text, SecretPolicy policy, const RedactorFn& redactor) const;
    // Row 2.10: every message whose stage is unknown and whose recipient has not been told is told, as a notice with
    // no content, through WakeSink::tell; told ones are marked. Returns how many were told.
    std::size_t tell_unknowns();

    // Swap row 3.1: the bus as the store last held it, decoded, kept while the store's meta version says nothing
    // else wrote since; an operation then decodes no record and encodes only the records it changed.
    struct DecodedCache {
        bool valid = false;
        std::uint64_t version = 0;
        std::uint64_t outside = 0;  // the store's outside_generation read before the state was read
        std::string meta_bytes;
        BusState st;
    };
    bool cache_current_unlocked() const;
    void cache_set_unlocked(std::uint64_t version, std::uint64_t outside, const std::string& meta_bytes,
                            const BusState& st) const;
    void cache_after_commit_unlocked(std::uint64_t version, std::uint64_t outside, const std::string& meta_bytes,
                                     BusState&& st) const;

    StoreBackend& store_;
    Clock& clock_;
    SecretScanner& scanner_;
    WakeSink& sink_;
    BusOptions opts_;

    mutable std::mutex mu_;
    bool aside_owed_maybe_ = true;  // false only after a load found no owed notice and no commit wrote one since
    std::map<std::string, RuntimeAvailability> avail_;
    std::map<std::string, SaidStatus> said_;
    std::map<std::string, DriverHolds> driver_holds_;
    std::map<std::uint64_t, DriverSessionState> drivers_;
    // Session -> the clock millisecond before which dispatch_session does not try it (WakeDeliveryOutcome::retry_at_ms).
    std::map<std::uint64_t, std::uint64_t> retry_at_;
    // #1919: per-session pip (colour, since it last changed, why), observed in who().
    struct PipState {
        std::string colour;
        std::uint64_t since_ms = 0;
        std::string why;
    };
    mutable std::map<std::uint64_t, PipState> pips_;
    std::set<std::uint64_t> woke_from_off_;
    std::set<std::uint64_t> active_deliveries_;
    std::map<std::uint64_t, UnrecordedFinish> unrecorded_finishes_;  // by session id; one take per tab at a time
    FriendNotes friend_notes_;
    ReliesOnFn relies_on_fn_;
    LeftRunningFn left_running_fn_;
    LeftRunningToldFn left_running_told_fn_;
    LeftRunningFn due_declarations_fn_;
    LeftRunningToldFn due_told_fn_;
    SummaryWaitsFn summary_waits_fn_;
    OutsideRelayFn outside_relay_fn_;
    RedactorFn redactor_;
    BusFault fault_ = BusFault::None;
    mutable DecodedCache cache_;
};

} // namespace nexus::app::bus
