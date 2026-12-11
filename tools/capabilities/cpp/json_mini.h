// Minimal standalone C++17 RFC 8259 JSON parser and string serializer (no HTML escaping).
#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::capabilities::detail {

struct JsonMember;

struct JsonValue {
    enum class Kind { null_v, bool_v, number_v, string_v, array_v, object_v };

    Kind kind = Kind::null_v;
    bool bool_val = false;
    std::string string_val;
    std::vector<JsonValue> array_val;
    std::vector<JsonMember> object_val;

    JsonValue();
    JsonValue(const JsonValue&);
    JsonValue(JsonValue&&) noexcept;
    JsonValue& operator=(const JsonValue&);
    JsonValue& operator=(JsonValue&&) noexcept;
    ~JsonValue();

    const JsonValue* find(std::string_view key) const;
};

struct JsonMember {
    std::string key;
    JsonValue value;
};

bool parse_json(std::string_view text, JsonValue& out, std::string& err, std::size_t max_depth = 10000);
std::string json_quote(std::string_view s);

}  // namespace nexus::capabilities::detail
