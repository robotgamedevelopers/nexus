// Minimal RFC-8259 JSON parser and string encoder for tools/sprint.
// No HTML escaping of '<', '>', '&' so hint placeholders stay readable (<card>).
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace nexus::sprint_tool {

struct JsonValue {
    enum class Kind { Null, Bool, Int, Double, String, Array, Object };
    Kind kind = Kind::Null;
    bool b = false;
    std::int64_t i = 0;
    double d = 0.0;
    std::string s;
    std::vector<JsonValue> arr;
    std::map<std::string, JsonValue> obj;

    bool is_null() const { return kind == Kind::Null; }
    bool is_bool() const { return kind == Kind::Bool; }
    bool is_int() const { return kind == Kind::Int; }
    bool is_number() const { return kind == Kind::Int || kind == Kind::Double; }
    bool is_string() const { return kind == Kind::String; }
    bool is_array() const { return kind == Kind::Array; }
    bool is_object() const { return kind == Kind::Object; }
};

bool parse_json(const std::string& input, JsonValue& out, std::string& err);

// Case-insensitive lookup in a JSON object (matching Go encoding/json struct decoding):
// exact key match wins over case-folded match.
const JsonValue* json_find_ci(const JsonValue& obj, const std::string& key);

// JSON string encoding without HTML escaping.
std::string json_quote(const std::string& s);
std::string json_quote_array(const std::vector<std::string>& items);

}  // namespace nexus::sprint_tool
