#pragma once

// Usage per account, kept in the store so that it survives a restart (swap row 2.11, t-sp-children-usage).
//
// v1.0.80 kept the same facts in the hub's memory and lost them at every restart:
// - each account's quota windows, by (minutes, model): the percentage used and when it was read
//   (src/sync/hub.h:1389-1390 quota_, written by Hub::reportQuota, src/sync/hub.cpp:3850-3861), for a subscription
//   account only (hub.cpp:3853), at most 16 an account; window 0 is the "reached its limit" mark a usage-limit stop
//   leaves (src/server/drivers.cpp:3382), and any later reading under 100% of a real window takes it away; a turn
//   answered with no error takes it away too (Hub::reportAnswered, hub.cpp:4074-4079);
// - a usage lookup's reading of the weekly, Fable and short windows, a window it did not read being dropped
//   (Hub::setVerifiedQuota, hub.cpp:3837-3848, from usageLooked, hub.cpp:4033-4045), and whether the account runs on
//   past its included usage (creditsAvailable_);
// - what is left of an account for a model (the friends line's credits left, hub.cpp:1357-1369) and its first spent
//   window (Hub::zeroQuotaWindow, hub.cpp:5494-5506);
// - each session's own usage (Supervisor::sessionUsage_, src/server/supervisor.cpp:1306-1317 and 1544-1553): the
//   harness's session totals replace the kept ones; a done adds its tokens only while the harness never reported
//   totals; a /clear starts it again (supervisor.cpp:612-615). The rpc driver made those totals itself
//   (drivers/rpc/nexus_rpc/health.py Meter): a prompt's own count is added, Grok's live counts are replaced by its
//   turn's summary, and an ACP usage_update gives the context and the cost only (backends.py:2613-2620). The session
//   manager says which a harness's message is (sessions.cpp record_usage_*).
// - an account's login going (a refused or missing login: hub.cpp:4132-4133, 4164-4165; a sign-out: 4560) forgets
//   its windows and fallback credits.
//
// v2 keeps the book in memory as v1 did, and writes it to the store (kinds kAccountKind and kSessionKind) only when a
// number in it changes: a percentage, the fallback credits, the limit mark, a token count, the context or the cost. A
// reading's time alone never writes: it is kept in memory and written with the next real change. Every change since
// the last flush() is written in one commit; the session manager flushes once per driver event.
//
// The words a person sees of it are the scripts' (scripts/), never this file's: only numbers are kept here.
//
// No time, no OS: the time now is an argument. Model: models/UsageBook.tla, bound to this code by
// tests/usage_book_walk.cpp (models/UsageBookTrace.tla).

#include "../store/store.h"
#include "protocol.h"
#include "status.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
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
    std::string login;                // the login the readings were made under (UsageBook::login_key), "" unknown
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
    // The usage-limit mark (window 0, v1 drivers.cpp:3382).
    static inline constexpr unsigned kLimitMinutes = 0;

    // `max_windows` is kMaxWindows; the trace walk alone runs the book at the model's bound.
    explicit UsageBook(store::Store& st, std::size_t max_windows = kMaxWindows);

    // Reads every kept record into memory. Records that cannot be read are left out.
    Status load();
    // Every change since the last flush, in one commit; nothing at all when nothing changed.
    Status flush();
    // How many commits flush() has made (for the tests that count writes).
    std::uint64_t commits() const { return commits_; }

    // ---- Accounts (each a no-op for an account that is not billed by subscription, as v1's) ----
    // Hub::reportQuota: a window's reading. A reading of a real window under 100% takes the limit mark away.
    Status report_quota(const std::string& account, bool subscription, unsigned minutes, unsigned used_percent,
                        const std::string& model, std::uint64_t now_ms);
    // A usage-limit stop on `account`: the mark, at 100%.
    Status limit_reached(const std::string& account, bool subscription, std::uint64_t now_ms);
    // Hub::reportAnswered: a turn on `account` was answered with no error; the limit mark goes.
    Status answered(const std::string& account);
    // Hub::setVerifiedQuota: a lookup read the weekly (10080 min), Fable (10080 min, "Fable") and short (300 min)
    // windows, each -1 when not read (then dropped), and whether the account runs on past its included usage.
    Status set_verified(const std::string& account, bool subscription, int weekly, int fable, int short_window,
                        bool fallback_credits, std::uint64_t now_ms);
    // A lookup read the windows of the account's models: they take the place of every model's kept window. One whose name
    // or number is not a window's is left out.
    Status replace_models(const std::string& account, bool subscription, const std::vector<proto::Quota>& models,
                          std::uint64_t now_ms);
    // A harness said the account has fallback credits (proto::Quota has_fallback_credits).
    Status set_fallback(const std::string& account, bool subscription, bool fallback_credits);
    // The account's login went: everything known of its usage goes with it.
    Status forget(const std::string& account);
    // The accounts accounts.json names, each with its login (login_key): any other's readings go, and none is kept
    // for it; an account whose login changed loses what was known under the old one (v1 Hub::take,
    // hub.cpp:3757-3760 sameLogin, 3771-3778, 3852-3853). Until called, every account is taken.
    Status set_known_accounts(const std::map<std::string, std::string>& accounts);
    // v1 sameLogin: the same login is the same provider and, for Claude, the same email.
    static std::string login_key(std::string_view provider, std::string_view email);

    std::optional<AccountUsage> account(const std::string& account) const;
    std::vector<AccountUsage> accounts() const;

    // ---- Sessions ----
    // The harness's totals for the session (v1 session-usage): each field given replaces the kept one; tokens given
    // mark the session as reporting totals.
    Status session_totals(const std::string& session, const std::string& account, const proto::Usage& u,
                          std::optional<double> cost_usd);
    // The context and the cost only (an ACP usage_update): no tokens.
    Status session_context(const std::string& session, const std::string& account, const proto::Usage& u,
                           std::optional<double> cost_usd);
    // One prompt's own count, added (v1 acp_usage: Antigravity's silent-steer prompt).
    Status session_add(const std::string& session, const std::string& account, const proto::Usage& u);
    // A count that a turn's summary will replace (v1 add_live_tokens: Grok's response_completed). Kept in memory.
    Status session_live(const std::string& session, const std::string& account, const proto::Usage& u);
    // Supervisor's done: the session's cost when given; the turn's tokens added unless the harness reports totals.
    // A turn's live counts go: replaced by its usage when it has one, else added (v1 commit/finalize_live_tokens).
    Status turn_done(const std::string& session, const std::string& account, const std::optional<proto::Usage>& u,
                     std::optional<double> cost_usd);
    // The conversation started over (/clear, not a compaction), or the session is gone: its usage goes.
    Status session_cleared(const std::string& session);
    // Every session record but these goes (sessions the manager no longer has).
    Status keep_sessions(const std::set<std::string>& sessions);

    std::optional<SessionUsageRecord> session(const std::string& session) const;
    AccountTokens account_tokens(const std::string& account) const;

private:
    struct Live {
        std::uint64_t input = 0, output = 0, cache_read = 0, cache_write = 0;
        bool any = false;
    };
    SessionUsageRecord& session_for(const std::string& session, const std::string& account);
    void settle_session(const std::string& session, bool existed, const SessionUsageRecord& before);
    bool known(const std::string& account) const { return !known_ || known_->count(account) > 0; }
    AccountUsage& account_for(const std::string& account);
    void index_session(const SessionUsageRecord& r, const std::string& old_account);

    store::Store& st_;
    std::size_t max_windows_;
    std::map<std::string, AccountUsage> accounts_;
    std::map<std::string, SessionUsageRecord> sessions_;
    std::map<std::string, std::set<std::string>> by_account_; // account -> its sessions
    std::map<std::string, Live> live_;                        // in memory only, as v1's
    std::set<std::string> dirty_accounts_;
    std::set<std::string> dirty_sessions_;
    std::set<std::string> stored_accounts_; // keys present in the store
    std::set<std::string> stored_sessions_;
    std::uint64_t commits_ = 0;
    std::optional<std::map<std::string, std::string>> known_; // account -> login_key
};

// One driver event into the book, as v1 counted it for each harness (drivers/rpc/nexus_rpc/health.py Meter and
// backends.py; the Claude driver's done): a Quota is a window's reading; a Usage is Grok's live count
// (response_completed, replaced by its turn's summary), Antigravity's, Muse's or Codex's one prompt or one call
// (added; Codex's when its update carries no total), or the nexus protocol's session totals (Mock); a MeterUpdate
// is Codex's thread totals (thread/tokenUsage) or, for an ACP harness or Muse, the context and the cost only
// (usage_update); a Done is the turn's own count. Anything else is nothing to the book. The caller flushes.
void feed_usage(UsageBook& book, Harness harness, const std::string& session, const std::string& account,
                bool subscription, const proto::DriverMessage& msg, std::uint64_t now_ms);

// Hub::accountHasFallbackCredits: Antigravity always has them; any other harness when its account says so.
bool usage_has_fallback(const AccountUsage* usage, Harness harness);

// The friends line's credits left (src/sync/hub.cpp:1357-1369): the least percentage left of the windows that apply
// to `model` (a window for another model does not), 0 at the limit mark; none when no window applies, and none of
// either when the account has fallback credits.
std::optional<unsigned> usage_least_left(const AccountUsage& usage, std::string_view model, Harness harness);

// Hub::zeroQuotaWindow: the first spent (>= 100%) window that applies to `model`, unless fallback credits.
std::optional<UsageWindow> usage_zero_window(const AccountUsage& usage, std::string_view model, Harness harness);

} // namespace nexus::app::drivers
