// Engine Layer A9: Narrow abstract traits binding BusEngine cleanly to A2 (StoreBackend),
// A8 (WakeSink), A3 (SecretScanner), and deterministic Clock.
#pragma once

#include "types.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::bus {

class Clock {
public:
    virtual ~Clock() = default;
    virtual std::uint64_t now_ms() const = 0;
};

class ManualClock final : public Clock {
public:
    explicit ManualClock(std::uint64_t initial_ms = 1'796'000'000'000ull) : now_(initial_ms) {}
    std::uint64_t now_ms() const override { return now_.load(std::memory_order_acquire); }
    void set(std::uint64_t ms) { now_.store(ms, std::memory_order_release); }
    void advance(std::uint64_t delta_ms) { now_.fetch_add(delta_ms, std::memory_order_acq_rel); }

private:
    std::atomic<std::uint64_t> now_;
};

class SystemClock final : public Clock {
public:
    std::uint64_t now_ms() const override {
        const auto now = std::chrono::system_clock::now().time_since_epoch();
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
        return ms > 0 ? static_cast<std::uint64_t>(ms) : 0ULL;
    }
};

struct ScanFinding {
    std::string rule;
    std::size_t offset = 0;
    std::size_t length = 0;
};

struct [[nodiscard]] ScanResult {
    bool clean = true;
    std::string redacted_text;
    std::vector<ScanFinding> findings;
};

enum class SecretPolicy : std::uint8_t { Refuse = 0, Redact = 1 };

struct ScanScratch {
    std::vector<ScanFinding> raw;
};

// A3 boundary: scans outbound/inbound bus text for credentials and secret tokens.
// Must never embed matched secret bytes into diagnostic rule names or error strings.
class SecretScanner {
public:
    virtual ~SecretScanner() = default;
    virtual ScanResult scan(std::string_view text, SecretPolicy policy) const = 0;
    virtual void scan_into(std::string_view text, SecretPolicy policy,
                           ScanScratch& /*scratch*/, ScanResult& out) const {
        out = scan(text, policy);
    }
};

class BuiltinSecretScanner final : public SecretScanner {
public:
    void add_known_secret(std::string rule_name, std::string secret_value);
    ScanResult scan(std::string_view text, SecretPolicy policy) const override;
    void scan_into(std::string_view text, SecretPolicy policy,
                   ScanScratch& scratch, ScanResult& out) const override;

private:
    mutable std::mutex mu_;
    std::vector<std::pair<std::string, std::string>> known_;
};

struct StoredState {
    std::uint64_t version = 0;
    std::string encoded_bytes;
};

struct KeyedSnapshot {
    std::uint64_t meta_version = 0;
    bool has_meta = false;
    std::string meta_bytes;
    std::map<std::string, std::string> messages;
    std::map<std::string, std::string> wakes;
    std::map<std::string, std::string> board;
    bool has_legacy = false;
    std::string legacy_bytes;
    std::map<std::string, std::string> quarantine;
    // Notices owed (bus.aside_owed, "<kind>/<key>" -> "newer" | "corrupt"): written by the commit that moves a
    // record into bus.quarantine, erased once the person has been told, so a restart in between still tells.
    std::map<std::string, std::string> aside_owed;
    // Ids of the messages the outside bus has given (bus.seen, one record each): they grow with every one, so the
    // meta record, written at every commit, does not hold them.
    std::set<std::string> seen;
};

struct KeyedDelta {
    std::string meta_bytes;
    std::map<std::string, std::string> msg_puts;
    std::vector<std::string> msg_dels;
    std::map<std::string, std::string> wake_puts;
    std::vector<std::string> wake_dels;
    std::map<std::string, std::string> board_puts;
    std::vector<std::string> board_dels;
    // Copies of set-aside records, keyed "<kind>/<key>", plus removals when a later
    // load revives one. Nothing ever deletes from the quarantine kind otherwise.
    std::map<std::string, std::string> quarantine_puts;
    std::vector<std::string> quarantine_dels;
    std::map<std::string, std::string> aside_owed_puts;
    std::vector<std::string> aside_owed_dels;
    std::vector<std::string> seen_puts;  // never taken out
    bool delete_legacy = false;
};

// A backend's commit codes for a store that can no longer write (row 3.8, ENG-4 / BUS-9). kStoreUncertain: the
// commit failed after its batch reached the log, so it may or may not be durable; the store must be reopened (a
// server restart) to learn which, and a caller must not take it as "nothing written". kStoreFailed: the store
// refuses every write until it is reopened; nothing of this commit was written.
inline constexpr const char kStoreUncertain[] = "store_uncertain";
inline constexpr const char kStoreFailed[] = "store_failed";

// A2 boundary: compare-and-swap versioned store persistence.
class StoreBackend {
public:
    virtual ~StoreBackend() = default;
    virtual Status load(StoredState& out) = 0;
    virtual Status commit(std::uint64_t expected_version, const StoredState& next) = 0;

    // Optional keyed per-record transactional interface (bus.meta, bus.msg, bus.wake, bus.board).
    virtual bool supports_keyed() const { return false; }
    virtual bool peek_keyed_version(std::uint64_t& /*out_version*/) const { return false; }
    // A count that moves whenever something other than a bus commit writes a bus record without bus.meta (an
    // import, a repair, a test planting a record): the meta version alone cannot show such a write, so a kept
    // decoded state is the store's only while this count is also unchanged. Read it before a load. A backend
    // whose every bus write goes through commit_keyed (which moves the meta version) keeps 0.
    virtual std::uint64_t outside_generation() const { return 0; }
    virtual Status load_keyed(KeyedSnapshot& /*out*/) {
        return Status::Refused("unsupported", "keyed store backend not supported", "use legacy blob backend");
    }
    virtual Status commit_keyed(std::uint64_t /*expected_meta_version*/, const KeyedDelta& /*delta*/) {
        return Status::Refused("unsupported", "keyed store backend not supported", "use legacy blob backend");
    }
    // Optional point read (swap row 3.1): the meta record and the one message record stored under message_id,
    // reading no other record. out.messages holds that record, or nothing when there is none; out.has_legacy
    // says a single-record bus is still waiting to be migrated. A backend that cannot read one record answers
    // "unsupported", and the caller reads the whole snapshot instead.
    virtual Status load_keyed_message(const std::string& /*message_id*/, KeyedSnapshot& /*out*/) {
        return Status::Refused("unsupported", "keyed point reads not supported", "load the whole snapshot");
    }
    // commit_keyed that also says the meta version the commit made, so the bus can keep what it wrote decoded
    // (swap row 3.1). 0 means not known: the bus then reads the store again next time.
    virtual Status commit_keyed_versioned(std::uint64_t expected_meta_version, const KeyedDelta& delta,
                                          std::uint64_t& new_meta_version) {
        new_meta_version = 0;
        return commit_keyed(expected_meta_version, delta);
    }
};

class MemoryStoreBackend final : public StoreBackend {
public:
    Status load(StoredState& out) override {
        std::lock_guard<std::mutex> lock(mu_);
        out = state_;
        return Status::Ok();
    }

    Status commit(std::uint64_t expected_version, const StoredState& next) override {
        std::lock_guard<std::mutex> lock(mu_);
        if (conflict_once_) {
            conflict_once_ = false;
            return Status::Refused("cas_conflict", "store version conflicted during commit", "reload and retry");
        }
        if (state_.version != expected_version) {
            return Status::Refused("cas_conflict", "expected version mismatch", "reload latest state and retry");
        }
        state_.version = expected_version + 1;
        state_.encoded_bytes = next.encoded_bytes;
        has_legacy_ = !state_.encoded_bytes.empty();
        has_meta_ = false;
        meta_bytes_.clear();
        messages_.clear();
        wakes_.clear();
        board_.clear();
        seen_.clear();
        ++commits_;
        return Status::Ok();
    }

    bool supports_keyed() const override {
        std::lock_guard<std::mutex> lock(mu_);
        return !legacy_mode_;
    }

    bool peek_keyed_version(std::uint64_t& out_version) const override {
        std::lock_guard<std::mutex> lock(mu_);
        if (legacy_mode_ || !has_meta_) return false;
        out_version = meta_version_;
        return true;
    }

    Status load_keyed(KeyedSnapshot& out) override {
        std::lock_guard<std::mutex> lock(mu_);
        out = KeyedSnapshot{};
        out.meta_version = meta_version_;
        out.has_meta = has_meta_;
        out.meta_bytes = meta_bytes_;
        out.messages = messages_;
        out.wakes = wakes_;
        out.board = board_;
        out.quarantine = quarantine_;
        out.aside_owed = aside_owed_;
        out.seen = seen_;
        out.has_legacy = has_legacy_;
        out.legacy_bytes = state_.encoded_bytes;
        return Status::Ok();
    }

    Status load_keyed_message(const std::string& message_id, KeyedSnapshot& out) override {
        std::lock_guard<std::mutex> lock(mu_);
        if (legacy_mode_) return StoreBackend::load_keyed_message(message_id, out);
        out = KeyedSnapshot{};
        out.meta_version = meta_version_;
        out.has_meta = has_meta_;
        out.meta_bytes = meta_bytes_;
        if (const auto it = messages_.find(message_id); it != messages_.end()) out.messages.insert(*it);
        out.has_legacy = has_legacy_;
        return Status::Ok();
    }

    Status commit_keyed(std::uint64_t expected_meta_version, const KeyedDelta& delta) override {
        std::lock_guard<std::mutex> lock(mu_);
        return commit_keyed_locked(expected_meta_version, delta);
    }

    Status commit_keyed_versioned(std::uint64_t expected_meta_version, const KeyedDelta& delta,
                                  std::uint64_t& new_meta_version) override {
        std::lock_guard<std::mutex> lock(mu_);
        const Status s = commit_keyed_locked(expected_meta_version, delta);
        new_meta_version = s.ok ? meta_version_ : 0;
        return s;
    }

    void inject_conflict_once() {
        std::lock_guard<std::mutex> lock(mu_);
        conflict_once_ = true;
    }

private:
    Status commit_keyed_locked(std::uint64_t expected_meta_version, const KeyedDelta& delta) {
        if (conflict_once_) {
            conflict_once_ = false;
            return Status::Refused("cas_conflict", "store version conflicted during commit", "reload and retry");
        }
        if (meta_version_ != expected_meta_version) {
            return Status::Refused("cas_conflict", "expected meta version mismatch", "reload latest state and retry");
        }
        meta_version_ = expected_meta_version + 1;
        has_meta_ = true;
        meta_bytes_ = delta.meta_bytes;
        for (const auto& kv : delta.msg_puts) messages_[kv.first] = kv.second;
        for (const auto& id : delta.msg_dels) messages_.erase(id);
        for (const auto& kv : delta.wake_puts) wakes_[kv.first] = kv.second;
        for (const auto& id : delta.wake_dels) wakes_.erase(id);
        for (const auto& kv : delta.board_puts) board_[kv.first] = kv.second;
        for (const auto& id : delta.board_dels) board_.erase(id);
        for (const auto& kv : delta.quarantine_puts) quarantine_[kv.first] = kv.second;
        for (const auto& id : delta.quarantine_dels) quarantine_.erase(id);
        for (const auto& kv : delta.aside_owed_puts) aside_owed_[kv.first] = kv.second;
        for (const auto& id : delta.aside_owed_dels) aside_owed_.erase(id);
        seen_.insert(delta.seen_puts.begin(), delta.seen_puts.end());
        if (delta.delete_legacy) {
            has_legacy_ = false;
            state_.encoded_bytes.clear();
            state_.version = 0;
        }
        last_commit_puts_ = delta.msg_puts.size() + delta.wake_puts.size() + delta.board_puts.size();
        last_commit_dels_ = delta.msg_dels.size() + delta.wake_dels.size() + delta.board_dels.size();
        ++commits_;
        return Status::Ok();
    }

public:
    void set_legacy_mode(bool on) {
        std::lock_guard<std::mutex> lock(mu_);
        legacy_mode_ = on;
    }

    void seed_legacy_blob(std::string bytes) {
        std::lock_guard<std::mutex> lock(mu_);
        state_.version = 1;
        state_.encoded_bytes = std::move(bytes);
        has_legacy_ = true;
        has_meta_ = false;
        meta_version_ = 0;
        meta_bytes_.clear();
        messages_.clear();
        wakes_.clear();
        board_.clear();
        seen_.clear();
    }

    bool has_legacy_blob() const {
        std::lock_guard<std::mutex> lock(mu_);
        return has_legacy_;
    }

    std::size_t last_commit_puts() const {
        std::lock_guard<std::mutex> lock(mu_);
        return last_commit_puts_;
    }

    std::size_t last_commit_dels() const {
        std::lock_guard<std::mutex> lock(mu_);
        return last_commit_dels_;
    }

    std::uint64_t commit_count() const {
        std::lock_guard<std::mutex> lock(mu_);
        return commits_;
    }

private:
    mutable std::mutex mu_;
    StoredState state_;
    bool legacy_mode_ = false;
    bool has_legacy_ = false;
    bool has_meta_ = false;
    std::uint64_t meta_version_ = 0;
    std::string meta_bytes_;
    std::map<std::string, std::string> messages_;
    std::map<std::string, std::string> quarantine_;
    std::map<std::string, std::string> aside_owed_;
    std::set<std::string> seen_;
    std::map<std::string, std::string> wakes_;
    std::map<std::string, std::string> board_;
    bool conflict_once_ = false;
    std::uint64_t commits_ = 0;
    std::size_t last_commit_puts_ = 0;
    std::size_t last_commit_dels_ = 0;
};

struct WakeDeliveryRequest {
    std::uint64_t session_id = 0;
    std::string recipient_ai;
    std::string recipient_address;
    std::vector<std::string> message_ids;
    std::string prompt;
    // What the person sees of each message in it: its sender on the first line, then its text (scheduler.h
    // shown_messages).
    std::vector<std::string> bus_shown;
    bool peer_talk = true;
    bool is_turn_open_steer = false;
    std::uint64_t expected_attempt = 0;
    // The batch holds a message never given to the sink before (BusMessage::turn == 0): a new prompt, which may try a
    // driver whose starts are held again (v1 supervisor.cpp:927-932). A retry of one tried before is not.
    bool new_mail = false;
    // The batch holds a message from another AI, not only timed notes: only that starts a driver that is not running
    // (row 2.6). What a wake alone may start is row 2.7's (t-sp-wakes).
    bool peer_mail = false;
};

// WakeDeliveryOutcome::retry_at_ms: not again until new mail for the session, or a change of its AI's holds.
inline constexpr std::uint64_t kRetryOnNewMail = ~std::uint64_t{0};

struct WakeDeliveryOutcome {
    enum class Kind { AcceptedInTurn, DispatchedPendingConfirm, BusyRetryLater, FailedStart };
    Kind kind = Kind::DispatchedPendingConfirm;
    std::string vendor_turn_id;
    std::string detail;
    // BusyRetryLater and FailedStart: the clock millisecond before which the bus tries this session no more (0: at
    // the next pass, as before; kRetryOnNewMail: on new mail or a change of holds). Kept in memory only: a server
    // that starts again tries at once, as v1 does (its failed-start count is not durable either).
    std::uint64_t retry_at_ms = 0;
};

// A8 boundary: wakes a session driver and probes ambiguous in-flight turns after driver exit.
class WakeSink {
public:
    // MayHaveAccepted: the driver was about to be given the attempt, or had it, and nothing tells which. The message
    // becomes Unknown: never given again as new, never told DELIVERED; the AI is told of it at once, as a notice
    // with none of its content (row 2.10, WakeSink::tell).
    enum class ReconcileProbe { StillPending, ConfirmedAccepted, ConfirmedNotAccepted, MayHaveAccepted };
    virtual ~WakeSink() = default;
    virtual WakeDeliveryOutcome deliver(const WakeDeliveryRequest& req) = 0;
    // What deliver() would answer now without taking anything, where the sink knows it beforehand: FailedStart (no
    // driver runs) or BusyRetryLater. Asked before a take, which writes every message it takes, twice: mail for an AI
    // that is down is asked about on every pass and must not be written on every pass. Nothing: try.
    virtual std::optional<WakeDeliveryOutcome> refuses_now(std::uint64_t /*session_id*/,
                                                           const std::string& /*recipient_ai*/, bool /*steer*/) {
        return std::nullopt;
    }
    virtual ReconcileProbe probe_attempt(std::uint64_t session_id, std::uint64_t attempt_id,
                                         const std::string& message_id) = 0;
    // Row 2.10: tell the recipient a nexus notice (never a message's content). True once it was given; false when it
    // cannot be given now, and the bus tells it again later. A sink that tells nothing answers false.
    virtual bool tell(std::uint64_t session_id, const std::string& recipient_ai, const std::string& notice) {
        (void)session_id;
        (void)recipient_ai;
        (void)notice;
        return false;
    }
};

class NullWakeSink final : public WakeSink {
public:
    WakeDeliveryOutcome deliver(const WakeDeliveryRequest&) override {
        return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::DispatchedPendingConfirm, {}, {}};
    }
    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return ReconcileProbe::StillPending;
    }
};

} // namespace nexus::app::bus
