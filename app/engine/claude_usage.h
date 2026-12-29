// What a Claude account has used (Codex's and Antigravity's: vendor_usage.h), looked up when a person asks (/usage, or their own switch to the account), as v1.0.81
// does it (src/server/nexus-claude-auth `usage`, src/server/server.cpp refreshSubscriptionUsage, src/sync/hub.cpp
// usageState and answerPendingUsage, src/sync/credit_checks.h).
//
// The rules (AGENTS.md, "nexus puts no load on a provider's paid account that no person asked for"): one lookup at a time
// for an account, at most one in kEveryMs, and one more once its reset time has come; never on a timer, at a start or at the
// server's own switch. A /usage that starts a lookup, or asks while one is on its way, is answered once, when it ends or
// after kAnswerMs, with what is known then; an older reading never answers first (Glenn, 2026-12-28: "first one was 0%
// (stale) and i had to do it again to get the real values."). With none on its way the last reading answers at once. A
// lookup's end is one line in the log, and never shown.
//
// Unlike v1, an access token that has ended is renewed first, by the one renewer (claude_renewals.h look): an account that
// nobody used for a day has one, and v1 then showed nothing until an AI started on the account. The lookup itself renews
// nothing and never sees the refresh token.
#pragma once

#include "app/outbound/outbound.h"
#include "nexus/vault/types.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::engine {

// The percentages used (-1: not said), rounded up, and when a used-up window of the account's own comes back (Unix
// seconds; 0: none is used up, or no time is given). A Fable limit gives no such time: it is a model's.
struct ClaudeUsageReading {
    int weekly = -1;
    int fable = -1;
    int short_window = -1;
    std::uint64_t reset_s = 0;
    bool any() const { return weekly >= 0 || fable >= 0 || short_window >= 0; }
};
// The endpoint's answer. Nothing: it is no JSON object.
std::optional<ClaudeUsageReading> read_claude_usage(std::string_view body);
// A number of seconds or an ISO 8601 instant as whole Unix seconds, rounded up; 0 for anything else.
std::uint64_t claude_reset_instant(std::string_view iso);

// The provider's usage endpoint: one GET with the access token.
class UsageEndpoint {
public:
    struct Answer {
        int status = 0;    // 0: no whole answer came
        std::string body;
        std::string why;   // for the log; never a token
    };
    virtual ~UsageEndpoint() = default;
    virtual Answer usage(const vault::SecretBytes& access_token, const std::atomic<bool>& cancel) = 0;
};
class HttpsUsageEndpoint final : public UsageEndpoint {
public:
    static constexpr std::uint64_t kLookupMs = 15000;  // v1 kUsageLookupSeconds
    static constexpr const char* kUrl = "https://api.anthropic.com/api/oauth/usage";
    HttpsUsageEndpoint(outbound::TlsBackend& backend, outbound::ClockMsFn clock, std::string url = kUrl)
        : backend_(backend), clock_(std::move(clock)), url_(std::move(url)) {}
    Answer usage(const vault::SecretBytes& access_token, const std::atomic<bool>& cancel) override;

private:
    outbound::TlsBackend& backend_;
    outbound::ClockMsFn clock_;
    std::string url_;
};
// Over this build's TLS library. With none linked every lookup fails, and says why.
std::shared_ptr<UsageEndpoint> make_system_usage_endpoint();

// Who asked, and what each account's lookup is at. Pure, on the engine's loop; time is an argument. models/UsageAsks.tla
// is the model, bound by app/tests/usage_asks_walk.cpp.
class ClaudeUsageAsks {
public:
    static constexpr std::uint64_t kEveryMs = 5ULL * 60 * 1000;  // v1 kLookupEveryMs
    static constexpr std::uint64_t kAnswerMs = 20ULL * 1000;     // v1: the lookup's 15 s and a margin

    // A person asks about `account`. True: a lookup is wanted now, and the caller begins it (renewing, sent or over).
    // False: one is on its way, or the rule allows none.
    bool ask(const std::string& account, std::uint64_t now_ms);
    void renewing(const std::string& account);                    // it waits for the account's renewal
    void sent(const std::string& account, std::uint64_t now_ms);  // the provider is asked
    bool waits_for_renewal(const std::string& account) const;
    bool in_flight(const std::string& account) const;             // the provider is being asked
    bool on_its_way(const std::string& account) const;
    // `session` asks: whatever /usage of its own still waits is this one now. Said before ask(), whose lookup may end
    // within the call. Then waits(), if a lookup is on its way; if none is, it is answered at once and never again.
    void asks_anew(const std::string& session);
    // `session`'s /usage waits for its account's lookup, from now_ms. It has one entry and is answered once, whatever
    // accounts it is moved to.
    void waits(const std::string& session, std::uint64_t now_ms);
    bool waiting(const std::string& session) const;  // for the walk
    // The account a session is on now: the answers below are drawn from it.
    using On = std::function<std::string(const std::string& session)>;
    // `account`'s lookup ended, however: the sessions to answer. `reset_s` is the reading's, nothing when there is none.
    // Every session that waits is looked at, for it may have been moved since it asked. One whose account has a lookup on
    // its way waits on: an older reading never answers first. One on `account`, or on an account asked within kEveryMs, is
    // answered, as its /usage would be at once. One on an account that was not asked is not, and waits no more.
    std::vector<std::string> over(const std::string& account, std::optional<std::uint64_t> reset_s, std::uint64_t now_ms,
                                  const On& on);
    // The sessions that have waited kAnswerMs: they wait no more, and are answered by the same rule but for the wait.
    std::vector<std::string> waited_out(std::uint64_t now_ms, const On& on);

private:
    enum class At : std::uint8_t { rest, renewing, sent };
    struct Account {
        At at = At::rest;
        std::optional<std::uint64_t> last_ms;  // when the provider was last asked
        std::uint64_t reset_ms = 0;
    };
    bool asked_lately(const std::string& account, std::uint64_t now_ms) const;
    std::map<std::string, Account> accounts_;
    std::map<std::string, std::uint64_t> waiting_;  // by session: when it last asked
};

}  // namespace nexus::app::engine
