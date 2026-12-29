// What a Claude account has used (Codex's and Antigravity's: vendor_usage.h), looked up when a person asks (/usage, or their own switch to the account), as v1.0.81
// does it (src/server/nexus-claude-auth `usage`, src/server/server.cpp refreshSubscriptionUsage, src/sync/hub.cpp
// usageState and answerPendingUsage, src/sync/credit_checks.h).
//
// The rules (AGENTS.md, "nexus puts no load on a provider's paid account that no person asked for"): one lookup at a time
// for an account, at most one in kEveryMs, and one more once its reset time has come; never on a timer, at a start or at the
// server's own switch. A /usage is answered at once with what is known, and the same card is written again, where it
// stands, when the lookup it started or found on its way has read the provider (Glenn, 2026-12-28: "Make sure usage pops up
// right away with the current values, and then updates as the result comes back in (newer values)"). A card is of the
// account it was asked on, wherever its conversation is by then. With no figures known there is no card yet (AGENTS.md "The
// usage card"): the lookup's end draws it, if the conversation is still on that account. A lookup that failed ends
// it the same way, with what is known by then: figures a turn brought meanwhile, or the ones it shows. Its end is one line
// in the log, and never shown.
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

    // A person asks about `account`. True: a lookup is wanted now, and the caller begins it (renewing, sent or over).
    // False: one is on its way, or the rule allows none.
    bool ask(const std::string& account, std::uint64_t now_ms);
    void renewing(const std::string& account);                    // it waits for the account's renewal
    void sent(const std::string& account, std::uint64_t now_ms);  // the provider is asked
    bool waits_for_renewal(const std::string& account) const;
    bool in_flight(const std::string& account) const;             // the provider is being asked
    bool on_its_way(const std::string& account) const;
    // A /usage of `session` on `account`, whose lookup is on its way: `card` is what it was answered with, 0 for no card yet.
    void shows(const std::string& account, const std::string& session, std::uint64_t card);
    struct Card {
        std::string session;
        std::uint64_t card = 0;  // 0: none was drawn, and it is drawn now
    };
    // The account a session is on now.
    using On = std::function<std::string(const std::string& session)>;
    // `account`'s lookup ended, however: the cards that were asked on it, which nothing changes any more after this.
    // `reset_s` is the reading's, nothing when there is none. A session with no card yet gets one, and
    // none when it has left the account: the card would stand under another account's name.
    std::vector<Card> over(const std::string& account, std::optional<std::uint64_t> reset_s, const On& on);
    bool open(const std::string& account, const std::string& session) const;  // for the walk

private:
    enum class At : std::uint8_t { rest, renewing, sent };
    struct Account {
        At at = At::rest;
        std::optional<std::uint64_t> last_ms;  // when the provider was last asked
        std::uint64_t reset_ms = 0;
        std::vector<Card> cards;               // the /usage its lookup answers
    };
    std::map<std::string, Account> accounts_;
};

}  // namespace nexus::app::engine
