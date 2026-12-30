#pragma once

#include "json.h"
#include "protocol.h"
#include "status.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace nexus::app::drivers {

// What a provider's refusal of a turn means (v1.0.80 backends.py 70-229): the account's usage used up, a rate limit or
// an overload, or neither. It is read from the failure's own fields and from the words it opens with, never from words
// somewhere inside it: "You have exhausted your quota on this model" is one model's, and leaves the account usable.

// "Resets in 1h29m53s" as a time, Unix seconds, `now_ms` the time now; none when the words give none for certain.
std::optional<std::uint64_t> reset_in(std::string_view said, std::uint64_t now_ms);

proto::Error usage_limit_error(std::uint64_t turn, std::optional<std::uint64_t> resets_at = std::nullopt);
proto::Error rate_limit_error(Harness harness, std::uint64_t turn);

// The JSON-RPC error that ended a turn. Always an Error for it: usage-limit, rate-limit, or the harness's failure in its
// own words.
proto::Error provider_refusal(Harness harness, const JsonValue& error, std::uint64_t turn, std::uint64_t now_ms);

// Grok can refuse a prompt in its completion, the notice or the result's _meta, with errorKind.
std::optional<proto::Error> grok_completion_refusal(const JsonValue& fields, std::uint64_t turn);

// The gateway's words for a rate limit or overload in an Antigravity failure, and no quota's.
bool antigravity_throttled(std::string_view words);
// One model's quota, or an enterprise user's: a refusal of its own, never the account's limit or a throttle.
bool antigravity_quota_words(std::string_view words);

// v1 driver.py redacted(): one line, every address and every run of 24 or more characters that could be a key replaced.
// The manager's own redactor reads the line as well; it knows the kinds of key it was taught.
std::string without_keys(std::string_view text);

} // namespace nexus::app::drivers
