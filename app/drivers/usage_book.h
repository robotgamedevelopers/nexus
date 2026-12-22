#pragma once

// Usage per account, kept in the store so that it survives a restart (swap row 2.11, t-sp-children-usage).
//
// v1.0.80 kept the same facts in the hub's memory and lost them at every restart:
// - each account's quota windows, by (minutes, model): the percentage used and when it was read
//   (src/sync/hub.h:1389-1390 quota_, written by Hub::reportQuota, src/sync/hub.cpp:3850-3861), at most 16 a
//   account; window 0 is the "reached its limit" mark a usage-limit stop leaves (src/server/drivers.cpp:3316), and
//   any later reading under 100% of a real window takes it away; a turn answered with no error takes it away too
//   (Hub::reportAnswered, src/sync/hub.cpp:4074-4079);
// - a usage lookup's reading of the weekly, Fable and short windows, a window it did not read being dropped
//   (Hub::setVerifiedQuota, src/sync/hub.cpp:3837-3848), and whether the account runs on past its included usage
//   (creditsAvailable_);
// - what is left of an account for a model (the friends line's credits left, src/sync/hub.cpp:1357-1369) and its
//   first spent window (Hub::zeroQuotaWindow, src/sync/hub.cpp:5494-5506);
// - each session's own usage, its context and tokens and cost (Supervisor::sessionUsage_,
//   src/server/supervisor.cpp:1306-1317 and 1544-1553): a session-usage report sets each field it carries; a turn's
//   done adds its tokens only while the harness has never reported the session's own totals; a /clear (not a
//   compaction) starts it again (src/server/supervisor.cpp:612-615).
// - an account's login going (signed out, refused, or another login: src/sync/hub.cpp:3775-3778, 4132-4133,
//   4164-4165, 4560) forgets its windows and fallback credits.
//
// v2 keeps each as a store record (kinds kAccountKind and kSessionKind), so the per-account sums and the windows a
// person's /usage and a friend's `who` read are there after a restart. The words a person sees of them are the
// scripts' (scripts/), never this file's: only numbers are kept and answered here.
//
// No time, no OS: the time now is an argument. Model: models/UsageBook.tla, bound to this code by
// tests/usage_book_walk.cpp (models/UsageBookTrace.tla).

#include "../store/store.h"
#include "protocol.h"
#include "status.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::drivers {

// One quota window of an account: its length in minutes (0: the usage-limit mark), the model it is for ("" for
// every model), the percentage used, and when it was read (ms since 1970).
struct UsageWindow {
    unsigned minutes = 0;
    std::string model;
    unsigned used_percent = 0;
    std::uint64_t observed_ms = 0;
    bool operator==(const UsageWindow& o) const {
        return minutes == o.minutes && model == o.model && used_percent == o.used_percent &&
               observed_ms == o.observed_ms;
    }
};

struct AccountUsage {
    std::string account;
    std::vector<UsageWindow> windows; // ordered by (minutes, model), as v1's std::map
    bool fallback_credits = false;    // the account runs on past its included usage (Codex credits, Claude extra)
};

// One session's own usage (v1 sync::SessionUsage).
struct SessionUsageRecord {
    std::string session;
    std::string account;
    std::optional<std::uint64_t> context_used;
    std::optional<std::uint64_t> context_window;
    std::uint64_t input_tokens = 0;
    std::uint64_t output_tokens = 0;
    std::uint64_t cache_read_tokens = 0;
    std::uint64_t cache_write_tokens = 0;
    bool has_tokens = false;
    bool saw_session_tokens = false; // the harness reported the session's own totals: a done adds nothing more
    std::optional<double> cost_usd;
};

// The sum of every kept session's usage on one account.
struct AccountTokens {
    std::uint64_t input_tokens = 0;
    std::uint64_t output_tokens = 0;
    std::uint64_t cache_read_tokens = 0;
    std::uint64_t cache_write_tokens = 0;
    bool has_tokens = false;
    std::optional<double> cost_usd;
    std::size_t sessions = 0;
};

class UsageBook {
public:
    static inline constexpr std::string_view kAccountKind = "usage_account";
    static inline constexpr std::string_view kSessionKind = "usage_session";
    // v1's bound: at most 16 windows an account (src/sync/hub.cpp:3859, the driver's own at
    // src/server/supervisor.cpp:1301-1304). A window already kept is always updated.
    static inline constexpr std::size_t kMaxWindows = 16;
    // The usage-limit mark (window 0, v1 drivers.cpp:3316).
    static inline constexpr unsigned kLimitMinutes = 0;

    // Hub::reportQuota: a window's reading. A reading of a real window under 100% takes the limit mark away.
    // `max_windows` is kMaxWindows; the trace walk alone runs it at the model's capacity.
    static Status report_quota(store::Store& st, const std::string& account, unsigned minutes, unsigned used_percent,
                               const std::string& model, std::uint64_t now_ms,
                               std::size_t max_windows = kMaxWindows);
    // A usage-limit stop on `account` (v1 drivers.cpp:3316): the mark, at 100%.
    static Status limit_reached(store::Store& st, const std::string& account, std::uint64_t now_ms,
                                std::size_t max_windows = kMaxWindows);
    // Hub::reportAnswered: a turn on `account` was answered with no error; the limit mark goes.
    static Status answered(store::Store& st, const std::string& account);
    // Hub::setVerifiedQuota: a lookup read the weekly (10080 min), Fable (10080 min, "Fable") and short (300 min)
    // windows, each -1 when not read (then dropped), and whether the account runs on past its included usage.
    static Status set_verified(store::Store& st, const std::string& account, int weekly, int fable, int short_window,
                               bool fallback_credits, std::uint64_t now_ms, std::size_t max_windows = kMaxWindows);
    // A harness said the account has fallback credits (proto::Quota has_fallback_credits).
    static Status set_fallback(store::Store& st, const std::string& account, bool fallback_credits);
    // The account's login went: everything known of its usage goes with it.
    static Status forget(store::Store& st, const std::string& account);

    static std::optional<AccountUsage> account(const store::Store& st, const std::string& account);
    static std::vector<AccountUsage> accounts(const store::Store& st);

    // Supervisor's session-usage message: each field it carries replaces the kept one.
    static Status session_usage(store::Store& st, const std::string& session, const std::string& account,
                                const proto::Usage& u, std::optional<double> cost_usd);
    // Supervisor's done: the session's cost when given; the turn's tokens added unless the harness reports totals.
    static Status turn_done(store::Store& st, const std::string& session, const std::string& account,
                            const std::optional<proto::Usage>& u, std::optional<double> cost_usd);
    // The conversation started over (/clear, not a compaction): the session's usage starts again.
    static Status session_cleared(store::Store& st, const std::string& session);
    static std::optional<SessionUsageRecord> session(const store::Store& st, const std::string& session);
    static AccountTokens account_tokens(const store::Store& st, const std::string& account);
};

// Hub::accountHasFallbackCredits: Antigravity always has them; any other harness when its account says so.
bool usage_has_fallback(const AccountUsage* usage, Harness harness);

// The friends line's credits left (src/sync/hub.cpp:1357-1369): the least percentage left of the windows that apply
// to `model` (a window for another model does not), 0 at the limit mark; none when no window applies, and none of
// either when the account has fallback credits.
std::optional<unsigned> usage_least_left(const AccountUsage& usage, std::string_view model, Harness harness);

// Hub::zeroQuotaWindow: the first spent (>= 100%) window that applies to `model`, unless fallback credits.
std::optional<UsageWindow> usage_zero_window(const AccountUsage& usage, std::string_view model, Harness harness);

} // namespace nexus::app::drivers
