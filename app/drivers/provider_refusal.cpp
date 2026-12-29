#include "provider_refusal.h"

#include <string>
#include <vector>

namespace nexus::app::drivers {
namespace {

constexpr std::uint64_t kLatestResetSeconds = 32ULL * 24ULL * 3600ULL;  // LATEST_RESET_SECONDS

bool space(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
bool digit(char c) { return c >= '0' && c <= '9'; }
bool letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool word(char c) { return digit(c) || letter(c) || c == '_' || (static_cast<unsigned char>(c) & 0x80) != 0; }

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    }
    return out;
}

// `needle` in `hay`, a whole word of it at each end (\b).
bool has_word(std::string_view hay, std::string_view needle) {
    for (std::size_t at = hay.find(needle); at != std::string_view::npos; at = hay.find(needle, at + 1)) {
        const std::size_t end = at + needle.size();
        if ((at == 0 || !word(hay[at - 1])) && (end == hay.size() || !word(hay[end]))) return true;
    }
    return false;
}

bool throttle_status(std::optional<std::uint64_t> status) { return status == 429u || status == 503u || status == 529u; }

// The failure's data when it has one, else the failure itself (`error.get("data", error)`).
const JsonValue& fields_of(const JsonValue& error) {
    const JsonValue* data = error.get("data");
    return data ? *data : error;
}

// A failure's words: its message, its data's, and the data itself when that is a string.
std::vector<std::string> words_of(const JsonValue& error) {
    std::vector<std::string> out;
    if (auto said = error.get_str("message")) out.push_back(*said);
    const JsonValue& fields = fields_of(error);
    if (&fields == &error) return out;
    if (const auto* said = fields.as_string()) out.push_back(*said);
    else if (fields.is_object()) {
        if (auto said_too = fields.get_str("message")) out.push_back(*said_too);
    }
    return out;
}

// Without the warning sign and spaces a harness puts before a notice (_unmarked).
std::string_view unmarked(std::string_view said) {
    while (!said.empty() && space(said.front())) said.remove_prefix(1);
    for (;;) {
        if (said.substr(0, 3) == "\xe2\x9a\xa0" || said.substr(0, 3) == "\xef\xb8\x8f") said.remove_prefix(3);
        else break;
    }
    while (!said.empty() && space(said.front())) said.remove_prefix(1);
    return said;
}

// QUOTA_PHRASES: the words a provider opens with when the account's usage is used up, whole up to a stop.
bool opens_with_quota(Harness harness, std::string_view said) {
    std::vector<std::string_view> phrases;
    if (harness == Harness::Antigravity) {
        phrases = {"individual quota reached", "out of credits", "out of ai credits",
                   "your ai credits balance is too low to continue"};
    } else if (harness == Harness::Grok) {
        phrases = {"usage limit reached", "usage balance exhausted", "out of credits"};
    } else if (harness == Harness::Codex) {
        phrases = {"usage limit reached", "you've hit your usage limit", "you've reached your usage limit",
                   "you have hit your usage limit", "you have reached your usage limit"};
    } else if (harness == Harness::Muse) {
        phrases = {"out of credits"};
    }
    std::string low = lower(unmarked(said));
    while (!low.empty() && space(low.back())) low.pop_back();
    for (const std::string_view p : phrases) {
        if (low.compare(0, p.size(), p) != 0) continue;
        if (low.size() == p.size() || low[p.size()] == '.' || low[p.size()] == '!' || low[p.size()] == ':') return true;
    }
    return false;
}

std::optional<std::string> grok_kind(const JsonValue& fields) {
    for (const char* key : {"errorKind", "kind", "code"}) {
        const JsonValue* v = fields.is_object() ? fields.get(key) : nullptr;
        if (!v || v->is_null()) continue;
        if (const auto* s = v->as_string(); s && !s->empty()) return *s;
        if (!v->as_string()) return std::nullopt;
    }
    return std::nullopt;
}
bool grok_quota_kind(const std::string& kind) {
    return kind == "usage_limit_reached" || kind == "usage_pool_exhausted";
}

// turn_quota.
bool out_of_usage(Harness harness, const JsonValue& error) {
    const auto code = error.get_i64("code");
    if (code == 401 || code == 403) return false;
    const JsonValue& fields = fields_of(error);
    if (harness == Harness::Muse) {
        const JsonValue* quota = fields.is_object() ? fields.get("quota") : nullptr;
        return quota && quota->is_object() && quota->get_str("limitKind") == "tierLimit";
    }
    if (harness == Harness::Codex && fields.is_object()) {
        if (const JsonValue* info = fields.get("codexErrorInfo"); info && !info->is_null()) {
            return fields.get_str("codexErrorInfo") == "usageLimitExceeded";
        }
    }
    if (harness == Harness::Grok) {
        if (const auto kind = grok_kind(fields)) return grok_quota_kind(*kind);
    }
    for (const auto& said : words_of(error)) {
        if (opens_with_quota(harness, said)) return true;
    }
    return false;
}

// turn_throttle.
bool throttled(Harness harness, const JsonValue& error) {
    if (harness == Harness::Muse) return false;  // its HTTP status comes only with turn/retryScheduled
    const JsonValue& fields = fields_of(error);
    const bool by_status = throttle_status(error.get_u64("code"));
    if (harness == Harness::Antigravity) {
        std::string words;
        for (const auto& said : words_of(error)) words += said + " ";
        if (fields.is_object()) {
            words += fields.get_str("reason").value_or("") + " " + fields.get_str("status").value_or("");
        }
        return antigravity_quota_words(words) ? false : by_status || antigravity_throttled(words);
    }
    if (by_status) return true;
    if (!fields.is_object()) return false;
    if (harness == Harness::Grok) {
        if (fields.get("errorKind")) return fields.get_str("errorKind") == "rate_limited";
        const auto kind = fields.get_str("kind").value_or("");
        return kind == "rate_limited" || kind == "global_rate_limit" || kind == "service_unavailable" ||
               kind == "concurrency_limit";
    }
    const JsonValue* info = fields.get("codexErrorInfo");
    if (!info) return false;
    if (const auto* name = info->as_string()) return *name == "rateLimitExceeded" || *name == "serverOverloaded";
    if (const auto* object = info->as_object()) {
        for (const auto& [_, detail] : *object) {
            if (detail.is_object() && throttle_status(detail.get_u64("httpStatusCode"))) return true;
        }
    }
    return false;
}

} // namespace

std::optional<std::uint64_t> reset_in(std::string_view said, std::uint64_t now_ms) {
    const std::string low = lower(said);
    for (std::size_t at = low.find("reset"); at != std::string::npos; at = low.find("reset", at + 1)) {
        if (at > 0 && word(low[at - 1])) continue;
        std::size_t i = at + 5;
        if (i < low.size() && low[i] == 's') ++i;
        const auto spaces = [&] {
            const std::size_t from = i;
            while (i < low.size() && space(low[i])) ++i;
            return i > from;
        };
        if (!spaces() || low.compare(i, 2, "in") != 0) continue;
        i += 2;
        if (!spaces()) continue;
        std::uint64_t seconds = 0;
        int parts = 0;
        std::size_t end = i;  // past the last whole part
        while (parts < 4) {
            std::uint64_t n = 0;
            int digits = 0;
            while (i < low.size() && digit(low[i]) && digits < 6) {
                n = n * 10 + static_cast<std::uint64_t>(low[i++] - '0');
                ++digits;
            }
            if (digits == 0 || digits > 5) break;
            (void)spaces();
            const char unit = i < low.size() ? low[i] : '\0';
            const std::uint64_t each = unit == 'd' ? 86400 : unit == 'h' ? 3600 : unit == 'm' ? 60 : unit == 's' ? 1 : 0;
            if (each == 0) break;
            ++i;
            seconds += n * each;
            ++parts;
            (void)spaces();
            end = i;
        }
        // Cut off in a word ("in 3 hours"), it is no time.
        if (parts == 0 || (end < low.size() && letter(low[end]))) continue;
        if (seconds == 0 || seconds > kLatestResetSeconds) return std::nullopt;
        return now_ms / 1000 + seconds;
    }
    return std::nullopt;
}

bool antigravity_quota_words(std::string_view words) {
    const std::string low = lower(words);
    return has_word(low, "quota_exhausted") || has_word(low, "gemini_enterprise_user_quota_exhausted") ||
           has_word(low, "stop_reason_quota_exhausted") || has_word(low, "quota on this model");
}

bool antigravity_throttled(std::string_view words) {
    if (antigravity_quota_words(words)) return false;
    return has_word(words, "RATE_LIMIT_EXCEEDED") || has_word(words, "MODEL_CAPACITY_EXHAUSTED") ||
           has_word(words, "RESOURCE_EXHAUSTED") ||
           words.find("rpc error: code = ResourceExhausted desc =") != std::string_view::npos;
}

proto::Error usage_limit_error(std::uint64_t turn, std::optional<std::uint64_t> resets_at) {
    proto::Error error;
    if (turn != 0) error.turn = turn;
    error.code = proto::ErrorCode::UsageLimit;
    error.cause = "The provider reports that this account has exhausted its included usage.";
    error.resets_at = resets_at;
    return error;
}

proto::Error rate_limit_error(Harness harness, std::uint64_t turn) {
    proto::Error error;
    if (turn != 0) error.turn = turn;
    error.code = proto::ErrorCode::RateLimit;
    error.cause = "The " + std::string(harness_name(harness)) + " provider reported a rate limit or overload.";
    return error;
}

proto::Error provider_refusal(Harness harness, const JsonValue& failure, std::uint64_t turn, std::uint64_t now_ms) {
    if (out_of_usage(harness, failure)) {
        std::optional<std::uint64_t> at;
        const JsonValue& fields = fields_of(failure);
        if (harness == Harness::Antigravity) {
            for (const auto& said : words_of(failure)) {
                if (!at) at = reset_in(said, now_ms);
            }
        } else if (harness == Harness::Muse) {
            const auto ms = fields.get("quota")->get_u64("resetsAtMs");
            if (ms && *ms > 0 && *ms <= (std::uint64_t{1} << 53) * 1000) at = *ms / 1000;
        }
        return usage_limit_error(turn, at);
    }
    if (throttled(harness, failure)) return rate_limit_error(harness, turn);
    proto::Error error;
    if (turn != 0) error.turn = turn;
    error.code = proto::ErrorCode::Harness;
    error.cause = failure.get_str("message").value_or("harness JSON-RPC error");
    return error;
}

std::optional<proto::Error> grok_completion_refusal(const JsonValue& fields, std::uint64_t turn) {
    if (!fields.is_object()) return std::nullopt;
    if (const auto kind = grok_kind(fields); kind && grok_quota_kind(*kind)) return usage_limit_error(turn);
    if (throttled(Harness::Grok, fields)) return rate_limit_error(Harness::Grok, turn);
    return std::nullopt;
}

} // namespace nexus::app::drivers
