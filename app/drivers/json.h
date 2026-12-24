#pragma once

#include "status.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace nexus::app::drivers {

inline constexpr std::size_t kDefaultMaxJsonBytes = 64u * 1024u * 1024u;
inline constexpr std::size_t kDefaultMaxJsonDepth = 64;
// No limit on the number of values in a document unless the caller names one (row 2.18: the vendor reader does).
inline constexpr std::size_t kUnlimitedJsonValues = static_cast<std::size_t>(-1);
// The refusal parse_json gives a document past its value limit, so a caller can tell it from any other bad document.
inline constexpr std::string_view kJsonValueLimitRefusal = "JSON document holds more values than its limit";

// Strict RFC 8259 JSON DOM (zero Prax, zero external JSON deps). Rejects duplicate object keys and invalid UTF-8/escapes.
struct JsonValue {
    using Array = std::vector<JsonValue>;
    using Object = std::map<std::string, JsonValue>;
    using Storage = std::variant<std::nullptr_t, bool, std::int64_t, double, std::string, Array, Object>;

    Storage data{nullptr};

    JsonValue() = default;
    JsonValue(std::nullptr_t) : data(nullptr) {}
    JsonValue(bool b) : data(b) {}
    JsonValue(int i) : data(static_cast<std::int64_t>(i)) {}
    JsonValue(std::int64_t i) : data(i) {}
    JsonValue(std::uint64_t u);
    JsonValue(double d) : data(d) {}
    JsonValue(const char* s) : data(std::string(s ? s : "")) {}
    JsonValue(std::string s) : data(std::move(s)) {}
    JsonValue(Array a) : data(std::move(a)) {}
    JsonValue(Object o) : data(std::move(o)) {}

    bool is_null() const { return std::holds_alternative<std::nullptr_t>(data); }
    bool is_bool() const { return std::holds_alternative<bool>(data); }
    bool is_int() const { return std::holds_alternative<std::int64_t>(data); }
    bool is_number() const { return is_int() || std::holds_alternative<double>(data); }
    bool is_string() const { return std::holds_alternative<std::string>(data); }
    bool is_array() const { return std::holds_alternative<Array>(data); }
    bool is_object() const { return std::holds_alternative<Object>(data); }

    std::optional<bool> as_bool() const;
    std::optional<std::int64_t> as_i64() const;
    std::optional<std::uint64_t> as_u64() const;
    std::optional<double> as_double() const;
    const std::string* as_string() const;
    const Array* as_array() const;
    const Object* as_object() const;
    Object* as_object_mut();

    const JsonValue* get(std::string_view key) const;
    std::optional<std::string> get_str(std::string_view key) const;
    std::optional<std::int64_t> get_i64(std::string_view key) const;
    std::optional<std::uint64_t> get_u64(std::string_view key) const;
    std::optional<double> get_double(std::string_view key) const;
    std::optional<bool> get_bool(std::string_view key) const;

    static JsonValue object() { return JsonValue(Object{}); }
    static JsonValue array() { return JsonValue(Array{}); }

    bool operator==(const JsonValue& o) const { return data == o.data; }
    bool operator!=(const JsonValue& o) const { return data != o.data; }

    std::string dump() const;
};

// max_values bounds how many JSON values (scalars, arrays and objects, every one counted) the document may hold, so
// what parsing it costs in memory is bounded too, not only its length; a document past it is refused.
Status parse_json(std::string_view text, JsonValue& out, std::size_t max_bytes = kDefaultMaxJsonBytes,
                  std::size_t max_depth = kDefaultMaxJsonDepth, std::size_t max_values = kUnlimitedJsonValues);

// A vendor CLI's line, read as v1 read it (Python's json.loads in Rpc.read, JSON.parse in the Agent SDK), so that a line
// v1 took is never a line that ends the turn: a lone surrogate escape reads as U+FFFD (a tool result cut inside an
// emoji), a field given twice takes its last value, a number past a double's range reads as infinity, NaN, Infinity and
// -Infinity read as such, and nesting goes to 1,000 levels (Python's limit).
inline constexpr std::size_t kMaxVendorJsonDepth = 1000;
Status parse_vendor_json(std::string_view text, JsonValue& out, std::size_t max_bytes, std::size_t max_values);

} // namespace nexus::app::drivers
