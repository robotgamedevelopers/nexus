#pragma once

// How each vendor CLI says its login cannot be used, as v1.0.80's drivers read it (roadmap row 2.5, t-sp-sign-in).
// Only typed codes and exact refusals count; free text never does, and words that say the network failed make it
// "unreachable" (the login kept) instead.

#include "json.h"
#include "protocol.h"

#include <initializer_list>
#include <optional>
#include <string_view>

namespace nexus::app::drivers {

// v1 reach.ts:8-16 and reach.py:41-50: why the text says the provider could not be reached, or nothing.
std::optional<std::string_view> login_network_sign(std::string_view text);

// Where a harness's login is checked or refreshed (v1 reach.py PROVIDERS and LOGS): its provider as the person knows it,
// the host, and the harness's own log directory under its account home, empty for none. Nothing for Claude, whose words
// say it all (reach.ts), and Mock.
struct LoginHost {
    std::string_view provider;
    std::string_view host;
    std::string_view log_dir;
};
std::optional<LoginHost> login_host(Harness harness);

// What the person is told while that host cannot be reached (v1 unreachable_text). `why`: a few words, or none.
std::string login_unreachable_text(Harness harness, std::string_view why);

// v1 drivers/claude/src/driver.ts:2710-2730: Claude's assistant `error` code with the message's words. NoCredential
// for authentication_failed (Unreachable when the words say the network failed), oauth_org_not_allowed,
// account_on_hold, verification_required and billing_error; nothing for any other code.
std::optional<proto::Error> claude_login_error(std::string_view code, std::string_view said,
                                               std::optional<std::uint64_t> turn);

// v1 drivers/rpc/nexus_rpc/driver.py:540-582: a JSON-RPC error answering one of the requests that check the login
// (authenticate, account/read, _x.ai/billing, usage/refresh, session/new, session/load, session/start,
// session/resume) with code -32000 or -32001 and, lowered and stripped of '.' and ' ' at both ends, one of seven
// refusals; Unreachable when its message or data say the network failed (reach.py:172-189).
bool login_checked_by(std::string_view method);
std::optional<proto::Error> rpc_login_refusal(std::string_view method, const JsonValue& error,
                                              std::optional<std::uint64_t> turn);

// v1 backends.py:380-392: a plan name or id that is no paid subscription for chat (lowered, ' ', '_' and '-'
// removed: free, freetier, googleaifree, none, api, apikey, selfservebusinessusagebased, enterprisecbpusagebased).
bool login_plan_is_unpaid(std::string_view plan);

// Antigravity's session/new or session/load result: its `_meta.antigravity.tier` (name or id) unpaid
// (v1 backends.py:2241-2248) is NoCredential.
std::optional<proto::Error> antigravity_tier_refusal(const JsonValue& result, std::optional<std::uint64_t> turn);

// v1 backends.py:380-392 (subscription) with :372-377 (PAID_PLANS) and codex_account.py:16 (PERSONAL_PAID_PLANS):
// the plan names a provider ("codex", "grok") reported, each a string or skipped. One unpaid (login_plan_is_unpaid)
// is NoCredential; else one of the provider's paid plans is signed in (nothing); else, none of them known (or none
// given), a harness failure: the turn fails and the login is kept.
std::optional<proto::Error> login_subscription(std::string_view provider, std::initializer_list<const JsonValue*> plans,
                                               std::optional<std::uint64_t> turn);

// The account checks v1 makes before a turn, each read from the harness's whole JSON-RPC answer (its `result` or its
// `error`). Nothing: signed in, go on. NoCredential: the login cannot be used. Unreachable or Harness: the turn fails
// and the login is kept. An error answer is rpc_login_refusal's when it is one of its refusals, else a harness failure
// in v1's words (driver.py:272-276, refused).
//   Codex, account/read: backends.py:1736-1745 (no account or an API key account: NoCredential; any type but
//     "chatgpt": a harness failure; then its planType through login_subscription("codex")).
//   Muse, account/read then usage/refresh: muse_account.py:444-457 (subscription_tier).
//   Grok, _x.ai/billing after session/new or session/load: backends.py:2252-2253 (subscription_tier through
//     login_subscription("grok")).
std::optional<proto::Error> codex_account_answer(const JsonValue& reply, std::optional<std::uint64_t> turn);
std::optional<proto::Error> muse_account_answer(std::string_view method, const JsonValue& reply,
                                                std::optional<std::uint64_t> turn);
std::optional<proto::Error> grok_billing_answer(const JsonValue& reply, std::optional<std::uint64_t> turn);

// Whether Claude's words for a refused turn say that the model in use is out, and not the account (v1
// drivers/claude/src/driver.ts:2730-2739): "You've reached your Fable limit", "You're out of usage credits. Switch to
// another model to continue."
bool names_a_models_limit(std::string_view said);
// Which limit Claude's words beside its error "rate_limit" name: a model's, the account's, or neither (the same lines).
proto::ErrorCode claude_limit_named(std::string_view said);

} // namespace nexus::app::drivers
