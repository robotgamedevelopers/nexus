// Grok's billing (v1.0.80 backends.py grok_quota 672-695, grok_reset_query 2806-2808; driver.py ask_reset 1371-1389 and
// grok_refused 1391-1412). Ported from rowan/v2-drivers-acp without Grok's own turns: the plan's included usage is
// read from the account check's answer when the session opens (adapters.cpp account_check_answered), and once for
// each prompt refused with no reason, or for usage with no reset time, because Grok 1.0.100 refuses a prompt on an
// account whose included credits are used up with a bare "Internal error" (5 December 2026). Used up and no
// on-demand billing: the account is out, until the period's end. Anything else, or no answer in
// kGrokBillingWaitMs: the refusal stays what it was. An answer that said used up stands until that end or until a
// turn is answered, so the billing is asked once while the account is out (Glenn, 1 December 2026); any other answer
// is of its moment, and the next refusal asks again. Trade, recorded as such: a stored "used up" answer may be
// reused for a later refusal after on-demand billing is turned on; asking again would cost one billing question per
// refused prompt, against Glenn's "once". Any answered prompt clears the stored answer.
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
        if (!at) return std::nullopt;
        // "...T00:00:00-08:00": the offset is the clock's lead over UTC.
        double offset = 0;
        const std::size_t sign = text->find_last_of("+-");
        if (sign != std::string::npos && sign > text->find('T') && text->size() - sign == 6 && (*text)[sign + 3] == ':') {
            const auto two = [&](std::size_t k) { return ((*text)[k] - '0') * 10 + ((*text)[k + 1] - '0'); };
            offset = (two(sign + 1) * 3600 + two(sign + 4) * 60) * ((*text)[sign] == '-' ? -1 : 1);
        }
        return static_cast<double>(*at) - offset;
    }
    if (value->as_double() || value->as_u64()) {
        const double n = value->as_double().value_or(static_cast<double>(value->as_u64().value_or(0)));
        if (std::isfinite(n)) return n > 1e11 ? n / 1000 : n;
    }
    return std::nullopt;
}

// v1 driver.py redacted(): one line, every address and every run of 24 or more characters that could be a key replaced.
// The manager's own redactor reads the line as well; it knows the kinds of key it was taught.
std::string without_keys(std::string_view text) {
    const auto space = [](char c) { return c == ' ' || (c >= '\t' && c <= '\r'); };
    const auto parts = [&](char c) { return space(c) || std::string_view("\"'<>(),;:").find(c) != std::string_view::npos; };
    const auto token = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               std::string_view("_-+/=.~").find(c) != std::string_view::npos;
    };
    std::string out;
    for (std::size_t i = 0; i < text.size();) {
        if (parts(text[i])) {
            if (!space(text[i])) out += text[i];
            else if (!out.empty() && out.back() != ' ') out += ' ';
            ++i;
            continue;
        }
        std::size_t end = i;
        while (end < text.size() && !parts(text[end])) ++end;
        const std::string_view word = text.substr(i, end - i);
        i = end;
        const std::size_t at = word.find('@');
        if (at != std::string_view::npos && at > 0 && at + 1 < word.size()) {
            out += "[email]";
            continue;
        }
        for (std::size_t k = 0; k < word.size();) {
            std::size_t run = k;
            while (run < word.size() && token(word[run])) ++run;
            if (run - k >= 24) out += "[redacted]";
            else out += word.substr(k, run - k);
            if (run < word.size()) out += word[run++];
            k = run;
        }
    }
    return out;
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
    grok_used_up_ = up;
    if (grok_refusal_) settle_grok_refusal(up, events_out);
    return true;
}

bool HarnessAdapter::hold_grok_refusal(proto::Error& refusal, const JsonValue* answer, std::uint64_t now_ms) {
    const bool limit = refusal.code == proto::ErrorCode::UsageLimit;
    if (!refusal.turn || (limit ? refusal.resets_at.has_value() : refusal.code != proto::ErrorCode::Harness)) return false;
    // What it said, whole enough to know the next one by (driver.py 1399-1400); with no key in it.
    std::string said = "grok refused session/prompt: " + refusal.cause;
    if (answer) {
        said += "; code " + std::to_string(answer->get_i64("code").value_or(0));
        if (const JsonValue* data = answer->get("data")) said += "; data " + data->dump();
    }
    agent_request_log_.push_back(without_keys(said));
    if (grok_used_up_ && grok_used_up_->resets_at && *grok_used_up_->resets_at * 1000 <= now_ms) grok_used_up_.reset();
    if (grok_used_up_ && (limit ? grok_used_up_->resets_at.has_value() : grok_used_up_->account_out)) {
        refusal = usage_limit_error(*refusal.turn, grok_used_up_->resets_at);
        return false;
    }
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

void HarnessAdapter::check_grok_refusal(std::uint64_t active_turn, std::uint64_t now_ms, bool last,
                                        std::vector<proto::DriverMessage>& events_out) {
    if (!grok_refusal_ || active_turn == 0) return;
    if (grok_stop_said_) {
        // The person stopped the turn while it waited: that is how it ended (v1's cancelled turn).
        grok_refusal_.reset();
        events_out.push_back(proto::Done{active_turn, proto::Outcome::Stopped, std::nullopt, std::nullopt});
    } else if (last || now_ms < grok_refused_ms_ || now_ms - grok_refused_ms_ >= kGrokBillingWaitMs) {
        grok_billing_id_.clear();
        agent_request_log_.push_back("grok gave no answer to _x.ai/billing: no reset time read");
        settle_grok_refusal(std::nullopt, events_out);
    }
}

} // namespace nexus::app::drivers
