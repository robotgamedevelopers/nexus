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
    // Whether this session is a closed tab; false for one the bus does not know.
    bool session_archived(std::uint64_t session_id) const;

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
        std::string title = {};  // the tab's name in its AI's session menu; empty: the slug, else "new session"
        std::string down = {};   // why its driver shows broken, empty when it does not (who_for)
        bool waits = false;      // at rest, its cursor shows it at work for what it waits on (who_for)
    };
    // The server's own roster: every session with its addresses, for nexus's RPC. What an AI reads is who_for.
    std::string who(std::string_view name = {},
                    const std::map<std::uint64_t, TabSettings>& settings = {}) const;

    // nexus_bus_status who, as v1.0.80 answers it (friends.cpp). asked: "" every AI, "live", "offline", or one name, in
    // full, with what `caller` sent it and where that is. read: the engine's latest reading of every AI (update_friends).
    std::string who_for(std::string_view caller, std::string_view asked, const std::vector<FriendStatus>& read,
                        const std::map<std::uint64_t, TabSettings>& settings = {}) const;
    // The names outside nexus an AI may send to: its message bus roster (v1 Hub::busSenders_).
    using OutsideNamesFn = std::function<std::set<std::string>(const std::string& ai)>;
    void set_outside_names_fn(OutsideNamesFn fn);
    // Optional sender roster admission for inbound outside-bus mail ("sprint" is always admitted).
    using OutsideSenderAllowFn = std::function<bool(const std::string& recipient_ai, const std::string& sender_lower)>;
    void set_outside_sender_allow_fn(OutsideSenderAllowFn fn);
    // Non-silent log for refused inbound outside-bus deliveries (never receives subject or body text).
    using BridgeRefusalLogFn = std::function<void(const BridgeRefusalLog& entry)>;
    void set_bridge_refusal_log_fn(BridgeRefusalLogFn fn);
    // Optional extra engine wakeability refusal for inbound outside-bus mail (non-empty reason leaves mail on stream).
    using OutsideWakeRefusalFn = std::function<std::string(const std::string& recipient_ai, std::uint64_t session_id)>;
    void set_outside_wake_refusal_fn(OutsideWakeRefusalFn fn);
    // Shared wakeability gate for inbound outside-bus mail and sprint DEAL claiming (non-empty reason in v1's words
    // when the AI is unknown/removed, off duty, stopped/await_person, signed out, out of credits, queued, blocked, or down).
    std::string outside_wake_refusal(std::string_view recipient_ai, std::uint64_t specific_session = 0) const;
    // Stream-held outside mail observed while an AI is stopped, off duty, or unwakeable: visible in pending & who.
    void note_outside_waiting(std::string_view ai_name, std::string outside_id, std::string sender,
                              std::string subject, std::uint64_t seen_at_ms = 0, std::uint64_t target_session = 0);
    void clear_outside_waiting(std::string_view ai_name, std::string_view outside_id = {});
    std::vector<OutsideWaitingMail> outside_waiting_for_ai(std::string_view ai_name) const;
    std::vector<OutsideWaitingMail> outside_waiting_for_session(const BusState& st, std::uint64_t session_id) const;
    std::string pending_summary(std::uint64_t session_id, const std::vector<HeldByDriver>& in_driver = {}) const;

    // What an AI says of itself (nexus_bus_status status), which its friends read with who. In memory, as v1's.
    struct SaidStatus {
        std::string text;
        std::string taking;
    };
    void set_said(std::string ai_name, SaidStatus said);
    SaidStatus said_status(std::string_view ai_name) const;
    // The friend-note kinds an AI turned off, kept in the store. Turning one off lets go what is held of it.
    KindsOff notify_off(std::string_view ai_name) const;
    Status set_notify_off(std::string_view ai_name, KindsOff off);
    // The choices the store has (muted.h), and how one is kept there before it counts; without it they last this run. Called
    // with the bus locked: it may not call the bus.
    using KeepMutedFn = std::function<Status(const std::string& ai_low, KindsOff off)>;
    void set_muted(std::map<std::string, KindsOff> kept, KeepMutedFn keep);
    // The whole of nexus_bus_status notify: a comma list of kinds to turn on or off, or neither to be told the choice.
    // The answer is v1's text.
    std::string notify(std::string_view ai_name, const std::string* on, const std::string* off);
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
    // reason enough for a summary. `told` is given those that a turn asked.
    void set_due_declarations_fn(LeftRunningFn fn, LeftRunningToldFn told = {});
    // The engine's facts for the summary of `session`; and the lines each session's summaries named, as the store has them,
    // with how they are kept there (without it they last this run). Asked with the bus locked, as the two above.
    using ReturnFactsFn = std::function<void(const std::string& ai, std::uint64_t session, ReturnFacts& facts)>;
    void set_return_facts_fn(ReturnFactsFn fn);
    using KeepToldFn = std::function<void(std::uint64_t session, const std::set<std::string>& lines)>;
    void set_told_running(std::map<std::uint64_t, std::set<std::string>> kept, KeepToldFn keep);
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
    // Friend notes (friends.cpp; presence.h FriendNotes; models/FriendPush.tla). The engine reads its drivers and gives
    // the reading here whenever friends_due says so; changed: something it reads changed since it last asked.
    bool friends_due(bool changed);
    // Whether something changed since the last reading, however lately that was: a turn about to open is given the news
    // as it is now (v1 observes before it gives). False before the first reading.
    bool friends_changed(bool changed);
    void update_friends(const std::vector<FriendStatus>& read);
    // The AIs the bus did not know before this run: their friends are told of them at the first reading.
    void new_at_start(std::set<std::string> ais);
    // What would ride on the turn an AI is about to open, and when that was read. Nothing is let go until the caller says
    // the turn has them (friend_notes_given): a turn refused keeps them for the next.
    struct FriendNotesReady {
        std::vector<std::string> notes;
        std::uint64_t at_ms = 0;
    };
    FriendNotesReady friend_notes_ready(std::string_view ai_name) const;
    void friend_notes_given(std::string_view ai_name, std::uint64_t at_ms);
    std::vector<std::string> take_ready_friend_notes(std::string_view ai_name);
    // The AIs a note wakes now (a new AI joined; to an admin, a friend stalled), each with the turn of its own to open.
    // Only one at rest with nothing waiting and nothing held. Given as above.
    struct FriendWake {
        std::uint64_t session_id = 0;
        std::string ai_name;
        std::string address;
        std::string prompt;
        std::string shown;      // what the person sees of it
        std::uint64_t at_ms = 0;
    };
    std::vector<FriendWake> friend_wakes() const;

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

    // What is held for each AI, for the trace walk (app/tests/friend_push_walk.cpp) only.
    const FriendNotes& friend_notes_for_test() const { return friend_notes_; }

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
    // What a return summary said, for when the AI was given it: what it left running, all of it, whether named or counted;
    // the until times that had passed; and the account the session was on.
    struct ReturnSaid {
        std::vector<std::string> lines, due;
        std::string account;
    };
    // One call only: a rejected merged take already consumed these notices.
    struct ReplayRetry {
        std::optional<std::uint64_t> order;  // ordinary mail has rank zero
        WakeDeliveryOutcome::Split split = WakeDeliveryOutcome::Split::None;
        bool new_mail = false;
        std::string summary;
        ReturnSaid said;
    };
    // The return summary (presence.h build_return_summary), with what the AI left running: each line whole in the first
    // summary of the session that names it, and counted in later ones while it does not change (v1 hub.cpp returnSummary).
    std::string return_summary_locked(const BusState& st, std::uint64_t session_id, std::uint64_t now_ms, ReturnSaid& said,
                                      const std::set<std::uint64_t>& given = {}, std::string back = {}) const;
    // A turn opened with it, or with none because there was none to give.
    void return_said_locked(std::uint64_t session_id, const std::string& ai, const ReturnSaid& said);
    std::map<std::uint64_t, std::set<std::string>> told_running_;
    std::map<std::uint64_t, std::string> last_account_;
    DispatchReport dispatch_batch(std::uint64_t session_id, DispatchScratch& scratch, bool replay_only,
                                  ReplayRetry& retry);
    using KeyedCommit = std::function<Status(std::uint64_t, const KeyedDelta&)>;
    // send, with shown_reply_to in the prompt's "In reply to:" line when the request has no v2 reply_to of its own.
    SendReceipt send_shown(const SendRequest& req, std::string_view shown_reply_to, SendRequest* check_only = nullptr,
                           bool from_outside_bridge = false, std::string_view outside_id = {},
                           std::string_view outside_note = {});
    void log_bridge_refusal(std::string_view stream_name, std::string_view upstream_id,
                            std::string_view sender_name, std::string_view code, std::string_view reason) const;
    void note_outside_waiting_unlocked(std::string_view ai_low, std::string outside_id, std::string sender,
                                       std::string subject, std::uint64_t seen_at_ms, std::uint64_t target_session);
    void clear_outside_waiting_unlocked(std::string_view ai_low, std::string_view outside_id = {});
    std::string outside_wake_refusal_unlocked(const BusState& st,
                                              std::string_view recipient_ai,
                                              std::uint64_t specific_session,
                                              std::uint64_t& check_sid_out,
                                              OutsideWakeRefusalFn& ext_check_out,
                                              std::string& canonical_ai_out) const;
    Status mutate(const std::function<Status(BusState&)>& fn, const KeyedCommit& commit = {});
    Status mutate_writable(const std::function<Status(BusState&)>& fn, const KeyedCommit& commit = {});
    BusState load_unlocked() const;
    Status load_checked_unlocked(BusState& out) const;
    // The bus as far as one message needs it: the meta and that message alone where the store reads one record.
    Status load_for_message_unlocked(const std::string& message_id, BusState& out) const;
    // The person's prompts waiting in that session, as its driver was last read.
    std::size_t person_queued(std::uint64_t session_id) const;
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

    // friends.cpp
    const BusState* read_unlocked(BusState& scratch) const;
    void complete_friend(const BusState& st, FriendStatus& f) const;
    std::vector<FriendStatus> all_friends(const BusState& st, const std::vector<FriendStatus>& read) const;
    void read_undelivered(const BusState& st, std::uint64_t now_ms, std::vector<Undelivered>& stuck,
                          std::vector<Undelivered>& landed);
    std::vector<std::string> sent_lines(const BusState& st, std::string_view sender, std::string_view to,
                                        std::size_t most) const;
    void who_in_full(const BusState& st, const FriendStatus& f, std::string_view caller, std::uint64_t now_ms,
                     const std::map<std::uint64_t, TabSettings>& settings,
                     const std::function<void(const std::string&)>& line) const;
    // "\tpip <colour> since <time>: <why>" of a tab, observed now (#1919).
    std::string pip_text(const BusState& st, const SessionEndpoint& s, std::uint64_t now_ms,
                         const std::string& down = {}, bool waits = false) const;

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
    std::set<std::uint64_t> active_deliveries_;
    std::map<std::uint64_t, UnrecordedFinish> unrecorded_finishes_;  // by session id; one take per tab at a time
    FriendNotes friend_notes_;
    std::uint64_t started_ms_ = 0;
    bool friends_dirty_ = false;                         // something friends read of an AI changed since the last reading
    std::optional<std::uint64_t> friends_read_at_;
    std::map<std::string, std::uint64_t> stuck_seen_;    // message id -> when it was first seen undelivered
    std::set<std::string> stuck_told_;                   // those told stuck and still so
    std::map<std::string, SaidStatus> said_;             // lower(ai)
    struct StoredOutsideWaiting {
        OutsideWaitingMail mail;
        std::uint64_t target_session = 0;
    };
    std::map<std::string, std::vector<StoredOutsideWaiting>> outside_waiting_;  // lower(ai)
    OutsideNamesFn outside_names_fn_;
    OutsideSenderAllowFn outside_sender_allow_fn_;
    BridgeRefusalLogFn bridge_refusal_log_fn_;
    OutsideWakeRefusalFn outside_wake_refusal_fn_;
    std::map<std::string, KindsOff> muted_;              // lower(ai) -> the kinds it turned off
    KeepMutedFn keep_muted_fn_;
    ReliesOnFn relies_on_fn_;
    LeftRunningFn left_running_fn_;
    LeftRunningToldFn left_running_told_fn_;
    LeftRunningFn due_declarations_fn_;
    LeftRunningToldFn due_told_fn_;
    SummaryWaitsFn summary_waits_fn_;
    ReturnFactsFn return_facts_fn_;
    KeepToldFn keep_told_fn_;
    OutsideRelayFn outside_relay_fn_;
    RedactorFn redactor_;
    BusFault fault_ = BusFault::None;
    mutable DecodedCache cache_;
};

} // namespace nexus::app::bus
