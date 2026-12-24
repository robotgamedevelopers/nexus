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

bool login_plan_is_unpaid(std::string_view plan) {
    std::string norm;
    for (char c : lowered(plan)) {
        if (c != ' ' && c != '_' && c != '-') norm += c;
    }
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

} // namespace nexus::app::drivers
