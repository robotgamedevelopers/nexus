#pragma once

#include "../store/store.h"
#include "meter.h"
#include "status.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace nexus::app::drivers {

inline constexpr std::uint64_t kMaxResetAtSeconds = std::uint64_t{1} << 53;

struct CreditBookEntry {
    std::string account;
    std::uint64_t reset_at_s = 0;
};

// Durable `app/store` backed out-of-credits book (`kind = "credits_book"`).
class CreditsBook {
public:
    static inline constexpr std::string_view kKind = "credits_book";

    static Status record_out(store::Store& st, const std::string& account, std::uint64_t reset_at_s);
    static Status record_back(store::Store& st, const std::string& account);
    // The same writes staged in a caller's transaction, so the book and the sessions it holds commit together (row 3.8,
    // as v1 flushes one batch). takes: whether record_out/stage_out would accept the entry at all.
    static bool takes(const std::string& account, std::uint64_t reset_at_s);
    static Status stage_out(store::Transaction& tx, const std::string& account, std::uint64_t reset_at_s);
    static Status stage_back(store::Transaction& tx, const std::string& account);
    static Status expire(store::Store& st, std::uint64_t now_s, std::vector<std::string>* expired_accounts = nullptr);
    static std::uint64_t until(const store::Store& st, const std::string& account, std::uint64_t now_s);
    static std::vector<CreditBookEntry> entries(const store::Store& st, std::uint64_t now_s);
};

// Per-session credit hold and resetAt auto-wakeup state machine (`OutOfCredits.tla` parity).
class SessionCredits {
public:
    void limit_reported(std::optional<std::uint64_t> reset_at_s, const std::string& account);
    void exhausted();
    // A limit that names no reset keeps the stored time (ResetKept): when that time has passed it is not a hold
    // any more, so drop it and let out_without_reset() read true again.
    void drop_past_reset(std::uint64_t now_ms);
    void answered();
    void throttled(std::optional<std::uint64_t> reset_at_s);
    void account_changed();

    bool out() const { return out_; }
    std::uint64_t reset_at() const { return reset_at_; }
    std::uint64_t wait_until() const { return wait_until_; }
    const std::string& out_account() const { return out_account_; }
    std::uint64_t last_woke_reset_at() const { return last_woke_reset_at_; }

    // Out with no reset time ahead (exhausted with no valid reset reported): the queue waits for a new
    // prompt. Nothing waiting is spent as its own check — neither by the refusal's own drain nor by later polls,
    // a process ending, or a server restart. No new persisted bit: out_ and reset_at_ already persist (sessions.cpp
    // save/restore), and the pass a newly accepted explicit person prompt brings is in-memory only (Runtime).
    bool out_without_reset() const { return out_ && reset_at_ == 0; }
    // Held (v1.0.80 src/server/credits.h:86-112): out with a reset time the harness gave that has not come, or a
    // provider's stated wait not yet passed. Then nothing but the person's own prompt goes to the account. With no
    // reset time nothing is timed-held: a new prompt or wake is the check, while old queued prompts wait for one
    // (out_without_reset). Fallback credits play no part in the hold (v1 reads them only for the admin start's 0%
    // check, hub.cpp:5490-5506).
    bool held_out(std::uint64_t now_ms) const;
    bool waits(std::uint64_t now_ms) const;
    bool holds(std::uint64_t now_ms) const;

    // Automated sends (wakes, bus deliveries, recoveries) MUST check `can_auto_send`: false while held. The harness
    // and the account's fallback credits are not read (see holds); the arguments stay for the callers' sake.
    bool can_auto_send(std::uint64_t now_ms, Harness harness, bool account_has_fallback) const;

    // The reset time has come (v1 Supervisor::liftCreditsHold): true once per reset time, so what waited goes then.
    // The out itself stays until a turn answers (v1 credits.h:91-94, "the bubble stays until Done(Ok)").
    bool check_reset_auto_wake(std::uint64_t now_ms);

    // Restores state across swap/restart from persistent book (`outAtStart`).
    void restore(bool out, std::uint64_t reset_at_s, std::string account, std::uint64_t last_woke_reset_at = 0);

private:
    bool out_ = false;
    std::uint64_t reset_at_ = 0;
    std::string out_account_;
    std::uint64_t reported_ = 0;
    std::string reported_account_;
    std::uint64_t wait_until_ = 0;
    std::uint64_t last_woke_reset_at_ = 0;
};

struct AdminStartCheckInput {
    bool is_requester_admin = false;
    bool driver_down = false;
    bool sign_in_held = false;
    bool no_credential = false;
    bool model_limit_pending = false;
    bool credits_out = false;
    std::uint64_t reset_at_s = 0;
    Harness harness = Harness::Claude;
    bool account_has_fallback = false;
    std::string model;
    std::vector<MeterQuota> quota;
};

// Validates `adminStart`: refuses non-admins, sign-in holds, out-of-credits, and 0%-quota windows unless
// account/harness has fallback credits (Antigravity `useG1Credits` / extra credits).
Status can_admin_start(const AdminStartCheckInput& in);

} // namespace nexus::app::drivers
