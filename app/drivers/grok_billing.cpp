// Grok's billing (v1.0.80 backends.py grok_quota 672-695, grok_reset_query 2806-2808; driver.py ask_reset 1371-1389 and
// grok_refused 1391-1412). It is read when the session opens, for the plan's included usage; and once for each prompt
// refused with no reason, or for usage with no reset time, because Grok 1.0.100 refuses a prompt on an account whose included credits are used up with
// a bare "Internal error" (5 December 2026). Used up and no on-demand billing: the account is out, until the period's
// end. Anything else, or no answer in kGrokBillingWaitMs: the refusal stays what it was. An earlier answer decides
// nothing: the period may have ended since. models/GrokRefusal.tla.
#include "adapters.h"
#include "provider_refusal.h"

#include <cmath>
#include <utility>

namespace nexus::app::drivers {
namespace {

// _instant: RFC 3339, or a number of seconds or milliseconds.
std::optional<double> instant(const JsonValue* value) {
    if (!value) return std::nullopt;
    if (const auto* text = value->as_string()) {
        const auto at = utc_seconds(*text);
        return at ? std::optional<double>(static_cast<double>(*at)) : std::nullopt;
    }
    if (value->as_double() || value->as_u64()) {
        const double n = value->as_double().value_or(static_cast<double>(value->as_u64().value_or(0)));
        if (std::isfinite(n)) return n > 1e11 ? n / 1000 : n;
    }
    return std::nullopt;
}

} // namespace

bool HarnessAdapter::is_grok_billing_id(const JsonValue& doc) {
    const auto id = doc.get_str("id");
    return id && id->rfind("nexus-billing-", 0) == 0;
}

void HarnessAdapter::ask_grok_billing() {
    grok_billing_id_ = "nexus-billing-" + std::to_string(++grok_billing_seq_);
    JsonValue::Object o;
    o["jsonrpc"] = "2.0";
    o["id"] = grok_billing_id_;
    o["method"] = "_x.ai/billing";
    o["params"] = JsonValue::object();
    agent_replies_.push_back(JsonValue(std::move(o)).dump());
}

std::optional<HarnessAdapter::GrokUsedUp> HarnessAdapter::read_grok_billing(
    const JsonValue& billing, std::vector<proto::DriverMessage>& events_out) {
    const JsonValue* config = billing.get("config");
    const JsonValue* period = config && config->is_object() ? config->get("currentPeriod") : nullptr;
    const auto used = config && config->is_object() ? config->get_double("creditUsagePercent") : std::nullopt;
    if (!used || !std::isfinite(*used) || !period || !period->is_object()) return std::nullopt;
    const auto start = instant(period->get("start"));
    const auto end = instant(period->get("end"));
    if (!start || !end || *end <= *start) return std::nullopt;
    const double days = (*end - *start) / 86400;
    const double minutes = days >= 6.5 && days <= 7.5     ? 10080
                           : days >= 27.5 && days <= 31.5 ? 43200
                                                          : std::nearbyint(days * 1440);
    // The period's end is when the credits come back; nothing else is read as a reset.
    std::optional<GrokUsedUp> up;
    if (*used >= 100) {
        up.emplace();
        if (*end >= 1 && *end <= 9007199254740992.0) up->resets_at = static_cast<std::uint64_t>(*end);
        // With on-demand billing on, the owner pays for usage past the plan: nothing is claimed.
        up->account_out = billing.get_bool("on_demand_enabled") != true;
    }
    if (minutes >= 1 && minutes <= 525600 && *used >= 0 && *used <= 2147483647.0) {
        proto::Quota quota;
        quota.minutes = static_cast<unsigned>(minutes);
        quota.used_percent = static_cast<unsigned>(std::nearbyint(*used));
        if (up) quota.resets_at = up->resets_at;
        events_out.push_back(std::move(quota));
    }
    return up;
}

bool HarnessAdapter::grok_billing_answered(const JsonValue& doc, std::vector<proto::DriverMessage>& events_out) {
    if (!is_grok_billing_id(doc)) return false;
    if (doc.get_str("id") != grok_billing_id_) return true;  // of a question given up on
    grok_billing_id_.clear();
    std::optional<GrokUsedUp> up;
    if (const JsonValue* result = doc.get("result"); result && result->is_object()) up = read_grok_billing(*result, events_out);
    if (grok_refusal_) settle_grok_refusal(up, events_out);
    return true;
}

bool HarnessAdapter::hold_grok_refusal(const proto::Error& refusal, std::uint64_t now_ms) {
    const bool limit = refusal.code == proto::ErrorCode::UsageLimit;
    if (!refusal.turn || (limit ? refusal.resets_at.has_value() : refusal.code != proto::ErrorCode::Harness)) return false;
    agent_request_log_.push_back("grok refused session/prompt: " + refusal.cause.substr(0, 300));
    if (grok_billing_id_.empty()) ask_grok_billing();
    grok_refusal_ = refusal;
    grok_refused_ms_ = now_ms;
    return true;
}

void HarnessAdapter::settle_grok_refusal(const std::optional<GrokUsedUp>& up,
                                         std::vector<proto::DriverMessage>& events_out) {
    proto::Error refusal = std::move(*grok_refusal_);
    grok_refusal_.reset();
    if (refusal.code == proto::ErrorCode::UsageLimit) {
        if (up) refusal.resets_at = up->resets_at;
    } else if (up && up->account_out) {
        agent_request_log_.push_back("grok's billing says the included credits are used up: out of credits");
        refusal = usage_limit_error(*refusal.turn, up->resets_at);
    }
    events_out.push_back(std::move(refusal));
}

void HarnessAdapter::check_grok_refusal(std::uint64_t now_ms, std::vector<proto::DriverMessage>& events_out) {
    if (!grok_refusal_ || (now_ms >= grok_refused_ms_ && now_ms - grok_refused_ms_ < kGrokBillingWaitMs)) return;
    grok_billing_id_.clear();
    agent_request_log_.push_back("grok gave no answer to _x.ai/billing in time: no reset time read");
    settle_grok_refusal(std::nullopt, events_out);
}

} // namespace nexus::app::drivers
