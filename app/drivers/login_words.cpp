#include "login_words.h"

#include <array>
#include <cctype>
#include <string>
#include <utility>

namespace nexus::app::drivers {

namespace {

std::string lowered(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

// reach.ts / reach.py, in their order: the first sign found is the one said.
struct Sign {
    std::string_view why;
    std::string_view word;
};
constexpr std::string_view kTokenValid = "the harness says its token may still be valid";
constexpr std::string_view kNoDns = "no DNS answer";
constexpr std::string_view kRefused = "connection refused";
constexpr std::string_view kNoRoute = "the network is unreachable";
constexpr std::string_view kTimedOut = "the connection timed out";
constexpr Sign kSigns[] = {
    {kTokenValid, "token may still be valid"},
    {kNoDns, "no such host"}, {kNoDns, "name or service not known"}, {kNoDns, "nodename nor servname"},
    {kNoDns, "temporary failure in name resolution"}, {kNoDns, "getaddrinfo"}, {kNoDns, "enotfound"},
    {kNoDns, "eai_again"}, {kNoDns, "dns error"}, {kNoDns, "failed to lookup address"},
    {kNoDns, "could not resolve host"},
    {kRefused, "connection refused"}, {kRefused, "econnrefused"},
    {kNoRoute, "network is unreachable"}, {kNoRoute, "no route to host"}, {kNoRoute, "enetunreach"},
    {kNoRoute, "ehostunreach"}, {kNoRoute, "network error"}, {kNoRoute, "network is down"}, {kNoRoute, "enetdown"},
    {kTimedOut, "i/o timeout"}, {kTimedOut, "etimedout"}, {kTimedOut, "connection timed out"},
    {kTimedOut, "connect timeout"},
};

proto::Error login_error(proto::ErrorCode code, std::string cause, std::optional<std::uint64_t> turn) {
    proto::Error e;
    e.code = code;
    e.cause = std::move(cause);
    e.turn = turn;
    return e;
}

} // namespace

std::optional<std::string_view> login_network_sign(std::string_view text) {
    const std::string low = lowered(text);
    for (const auto& sign : kSigns) {
        if (low.find(sign.word) != std::string::npos) return sign.why;
    }
    return std::nullopt;
}

std::optional<proto::Error> claude_login_error(std::string_view code, std::string_view said,
                                               std::optional<std::uint64_t> turn) {
    const std::string detail = said.empty() ? std::string(code) : std::string(code) + ": " + std::string(said);
    if (code == "authentication_failed") {
        if (const auto why = login_network_sign(said)) {
            return login_error(proto::ErrorCode::Unreachable,
                               "Can't reach Anthropic (" + std::string(*why) +
                                   "), so Claude's login could not be checked. It is kept (" + detail + ")",
                               turn);
        }
        return login_error(proto::ErrorCode::NoCredential, "Claude's login cannot be used (" + detail + ")", turn);
    }
    if (code == "oauth_org_not_allowed" || code == "account_on_hold" || code == "verification_required" ||
        code == "billing_error") {
        return login_error(proto::ErrorCode::NoCredential, "Claude's login cannot be used (" + detail + ")", turn);
    }
    return std::nullopt;
}

bool login_checked_by(std::string_view method) {
    return method == "authenticate" || method == "account/read" || method == "_x.ai/billing" ||
           method == "usage/refresh" || method == "session/new" || method == "session/load" ||
           method == "session/start" || method == "session/resume";
}

std::optional<proto::Error> rpc_login_refusal(std::string_view method, const JsonValue& error,
                                              std::optional<std::uint64_t> turn) {
    if (!login_checked_by(method)) return std::nullopt;
    const auto code = error.get_i64("code");
    if (!code || (*code != -32000 && *code != -32001)) return std::nullopt;
    const std::string message = error.get_str("message").value_or("");
    std::string_view detail = message;
    while (!detail.empty() && (detail.front() == '.' || detail.front() == ' ')) detail.remove_prefix(1);
    while (!detail.empty() && (detail.back() == '.' || detail.back() == ' ')) detail.remove_suffix(1);
    const std::string words = lowered(detail);
    static constexpr std::array<std::string_view, 7> kRefusals{
        "auth required", "authentication required", "unauthorized", "invalid token",
        "invalid_grant", "not authenticated", "not logged in"};
    bool refused = false;
    for (std::string_view r : kRefusals) refused = refused || words == r;
    if (!refused) return std::nullopt;
    const std::string said = "The harness refused " + std::string(method) + ": " + message.substr(0, 300);
    std::string seen = message;
    if (const JsonValue* data = error.get("data")) seen += " " + data->dump();
    if (const auto why = login_network_sign(seen)) {
        proto::Error unreachable = login_error(
            proto::ErrorCode::Unreachable,
            said + " (" + std::string(*why) + "), so the login could not be checked. It is kept.", turn);
        unreachable.ambiguous = true;
        return unreachable;
    }
    proto::Error refused_login = login_error(proto::ErrorCode::NoCredential, said, turn);
    refused_login.ambiguous = true;
    return refused_login;
}

std::optional<LoginHost> login_host(Harness harness) {
    switch (harness) {
        case Harness::Antigravity: return LoginHost{"Google", "oauth2.googleapis.com", ".gemini/antigravity-cli/log"};
        case Harness::Codex: return LoginHost{"OpenAI", "auth.openai.com", ""};
        case Harness::Grok: return LoginHost{"xAI", "auth.x.ai", ""};
        case Harness::Muse: return LoginHost{"Meta", "api.meta.ai", ""};
        case Harness::Claude:
        case Harness::Mock: break;
    }
    return std::nullopt;
}

std::string login_unreachable_text(Harness harness, std::string_view why) {
    const auto host = login_host(harness);
    if (!host) return std::string(why);
    const std::string provider(host->provider);
    return "Can't reach " + provider + " (" + std::string(host->host) + ": " + std::string(why) +
           "), so the login could not be checked. It is kept, and nexus tries again once " + provider + " answers.";
}

namespace {

// subscription's key for a plan: lowered, with ' ', '_' and '-' removed.
std::string plan_key(std::string_view plan) {
    std::string norm;
    for (char c : lowered(plan)) {
        if (c != ' ' && c != '_' && c != '-') norm += c;
    }
    return norm;
}

// The answer's error in v1's words when it is no login refusal: a harness failure (driver.py:568-576, refused).
proto::Error refused_by_harness(std::string_view method, const JsonValue& error, std::optional<std::uint64_t> turn) {
    std::string words;
    if (error.is_object()) {
        // " ".join(message.split()): whitespace runs are one space, none at either end; then at most 300 characters.
        const std::string message = error.get_str("message").value_or("");
        bool space = false;
        for (char c : message) {
            if (std::isspace(static_cast<unsigned char>(c))) {
                space = !words.empty();
            } else {
                if (space) words += ' ';
                space = false;
                words += c;
            }
        }
        if (words.size() > 300) words.resize(300);
    }
    return login_error(proto::ErrorCode::Harness,
                       words.empty() ? "The harness refused " + std::string(method) + "."
                                     : "The harness refused " + std::string(method) + ": " + words,
                       turn);
}

// One answer's error: a login refusal (rpc_login_refusal) or a harness failure.
proto::Error answer_error(std::string_view method, const JsonValue& error, std::optional<std::uint64_t> turn) {
    if (error.is_object()) {
        if (auto login = rpc_login_refusal(method, error, turn)) return std::move(*login);
    }
    return refused_by_harness(method, error, turn);
}

} // namespace

bool login_plan_is_unpaid(std::string_view plan) {
    const std::string norm = plan_key(plan);
    static constexpr std::array<std::string_view, 8> kUnpaid{
        "free", "freetier", "googleaifree", "none", "api", "apikey", "selfservebusinessusagebased",
        "enterprisecbpusagebased"};
    for (std::string_view u : kUnpaid) {
        if (norm == u) return true;
    }
    return false;
}

std::optional<proto::Error> antigravity_tier_refusal(const JsonValue& result, std::optional<std::uint64_t> turn) {
    const JsonValue* meta = result.get("_meta");
    const JsonValue* agy = meta ? meta->get("antigravity") : nullptr;
    const JsonValue* tier = agy ? agy->get("tier") : nullptr;
    if (!tier || !tier->is_object()) return std::nullopt;
    for (const char* key : {"name", "id"}) {
        if (const auto plan = tier->get_str(key); plan && login_plan_is_unpaid(*plan)) {
            return login_error(proto::ErrorCode::NoCredential,
                               "This account does not report subscription billing for chat.", turn);
        }
    }
    return std::nullopt;
}

std::optional<proto::Error> login_subscription(std::string_view provider, std::initializer_list<const JsonValue*> plans,
                                               std::optional<std::uint64_t> turn) {
    // codex_account.py:16 PERSONAL_PAID_PLANS and backends.py:372-377 PAID_PLANS, as subscription keys.
    static constexpr std::array<std::string_view, 12> kCodexPaid{
        "go", "plus", "pro", "prolite", "promax", "team", "selfservebusinessprolite", "business", "enterprise", "edu",
        "eduplus", "edupro"};
    static constexpr std::array<std::string_view, 5> kGrokPaid{
        "supergrok", "supergrokheavy", "supergrokpro", "premium", "xpremium+"};
    bool unpaid = false;
    bool paid = false;
    for (const JsonValue* plan : plans) {
        const std::string* name = plan ? plan->as_string() : nullptr;
        if (!name) continue;
        unpaid = unpaid || login_plan_is_unpaid(*name);
        const std::string key = plan_key(*name);
        if (provider == "codex") {
            for (std::string_view p : kCodexPaid) paid = paid || key == p;
        } else if (provider == "grok") {
            for (std::string_view p : kGrokPaid) paid = paid || key == p;
        }
    }
    if (unpaid) {
        return login_error(proto::ErrorCode::NoCredential,
                           "This account does not report subscription billing for chat.", turn);
    }
    if (paid) return std::nullopt;
    return login_error(proto::ErrorCode::Harness,
                       "The provider did not identify a supported paid subscription. Check the account's plan.",
                       turn);
}

std::optional<proto::Error> codex_account_answer(const JsonValue& reply, std::optional<std::uint64_t> turn) {
    if (const JsonValue* error = reply.get("error")) return answer_error("account/read", *error, turn);
    const JsonValue* result = reply.get("result");
    const JsonValue* account = result && result->is_object() ? result->get("account") : nullptr;
    if (!account) {
        // No result, or a result with no "account": v1's ["account"] raises, a harness failure.
        return login_error(proto::ErrorCode::Harness, "Codex did not report its account.", turn);
    }
    if (account->is_null() || (account->is_object() && account->get_str("type") == "apiKey")) {
        return login_error(proto::ErrorCode::NoCredential, "Codex requires a ChatGPT subscription login.", turn);
    }
    if (!account->is_object() || account->get_str("type") != "chatgpt") {
        return login_error(proto::ErrorCode::Harness, "Codex did not confirm a ChatGPT account.", turn);
    }
    return login_subscription("codex", {account->get("planType")}, turn);
}

std::optional<proto::Error> muse_account_answer(std::string_view method, const JsonValue& reply,
                                                std::optional<std::uint64_t> turn) {
    if (const JsonValue* error = reply.get("error")) return answer_error(method, *error, turn);
    const JsonValue* result = reply.get("result");
    if (!result || !result->is_object()) {
        return login_error(proto::ErrorCode::Harness,
                           method == "account/read" ? "Muse could not verify the browser-linked account."
                                                    : "Muse could not verify an active subscription.",
                           turn);
    }
    if (method == "account/read") {
        const auto state = result->get_str("state");
        if (state == "loggedOut") {
            return login_error(proto::ErrorCode::NoCredential, "Muse reports this account is signed out.", turn);
        }
        if (state == "envKey" || state == "apiKey") {
            return login_error(proto::ErrorCode::NoCredential,
                               "Muse requires a browser-linked account for subscription chat.", turn);
        }
        if (state != "accountLogin" || result->get_bool("credentialRequired") != true) {
            return login_error(proto::ErrorCode::Harness, "Muse could not verify the browser-linked account.", turn);
        }
        return std::nullopt;
    }
    const JsonValue* active = result->get("subscriptionActive");
    if (active && active->as_bool() == false) {
        return login_error(proto::ErrorCode::NoCredential, "Muse reports this account has no active subscription.",
                           turn);
    }
    if (!active || active->as_bool() != true) {
        return login_error(proto::ErrorCode::Harness, "Muse could not verify an active subscription.", turn);
    }
    return std::nullopt;
}

std::optional<proto::Error> grok_billing_answer(const JsonValue& reply, std::optional<std::uint64_t> turn) {
    if (const JsonValue* error = reply.get("error")) return answer_error("_x.ai/billing", *error, turn);
    const JsonValue* result = reply.get("result");
    if (!result || !result->is_object()) {
        return login_error(proto::ErrorCode::Harness, "Grok did not report its billing.", turn);
    }
    return login_subscription("grok", {result->get("subscription_tier")}, turn);
}

bool names_a_models_limit(std::string_view said) {
    std::string words;
    for (const char c : said.substr(0, 4096)) words += c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    for (const std::string_view own : {"'s", "\xe2\x80\x99s"}) {  // "Fable's weekly limit"
        for (std::size_t at = 0; (at = words.find("fable" + std::string(own), at)) != std::string::npos; at += 5) words.erase(at + 5, own.size());
    }
    for (const std::string_view sign : {"fable limit", "fable usage limit", "fable weekly limit", "fable credit limit", "out of fable",
                                        "limit for fable", "limit for claude fable", "limit for claude-fable", "limit reached for fable",
                                        "limit reached for claude fable", "limit reached for claude-fable",
                                        "switch to another model", "switch to a different model"}) {
        if (words.find(sign) != std::string::npos) return true;
    }
    return false;
}

proto::ErrorCode claude_limit_named(std::string_view said) {
    if (names_a_models_limit(said)) return proto::ErrorCode::ModelLimit;
    std::string words;
    for (const char c : said.substr(0, 4096)) words += c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    for (const std::string_view sign : {"weekly limit", "session limit", "subscription limit", "five-hour limit", "five hour limit",
                                        "5-hour limit", "5 hour limit", "usage limit", "out of credits", "out of usage credits",
                                        "out of subscription credits"}) {
        if (words.find(sign) != std::string::npos) return proto::ErrorCode::UsageLimit;
    }
    return proto::ErrorCode::RateLimit;
}

} // namespace nexus::app::drivers
