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

// A2 boundary: compare-and-swap versioned store persistence.
class StoreBackend {
public:
    virtual ~StoreBackend() = default;
    virtual Status load(StoredState& out) = 0;
    virtual Status commit(std::uint64_t expected_version, const StoredState& next) = 0;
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
        ++commits_;
        return Status::Ok();
    }

    void inject_conflict_once() {
        std::lock_guard<std::mutex> lock(mu_);
        conflict_once_ = true;
    }

    std::uint64_t commit_count() const {
        std::lock_guard<std::mutex> lock(mu_);
        return commits_;
    }

private:
    mutable std::mutex mu_;
    StoredState state_;
    bool conflict_once_ = false;
    std::uint64_t commits_ = 0;
};

struct WakeDeliveryRequest {
    std::uint64_t session_id = 0;
    std::string recipient_ai;
    std::string recipient_address;
    std::vector<std::string> message_ids;
    std::string prompt;
    bool peer_talk = true;
    bool is_turn_open_steer = false;
    std::uint64_t expected_attempt = 0;
};

struct WakeDeliveryOutcome {
    enum class Kind { AcceptedInTurn, DispatchedPendingConfirm, BusyRetryLater, FailedStart };
    Kind kind = Kind::DispatchedPendingConfirm;
    std::string vendor_turn_id;
    std::string detail;
};

// A8 boundary: wakes a session driver and probes ambiguous in-flight turns after driver exit.
class WakeSink {
public:
    enum class ReconcileProbe { StillPending, ConfirmedAccepted, ConfirmedNotAccepted };
    virtual ~WakeSink() = default;
    virtual WakeDeliveryOutcome deliver(const WakeDeliveryRequest& req) = 0;
    virtual ReconcileProbe probe_attempt(std::uint64_t session_id, std::uint64_t attempt_id,
                                         const std::string& message_id) = 0;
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
