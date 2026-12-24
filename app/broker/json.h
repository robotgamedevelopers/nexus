// nexus application, layer A7: standalone native C++17 JSON parser and serializer (zero Prax/Node/Python).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::broker {

enum class JsonKind { null_v, bool_v, int_v, double_v, string_v, array_v, object_v };

struct JsonValue {
    using Array = std::vector<JsonValue>;
    using Object = std::vector<std::pair<std::string, JsonValue>>;

    JsonKind kind = JsonKind::null_v;
    bool bool_val = false;
    std::int64_t int_val = 0;
    double double_val = 0.0;
    std::string string_val;
    Array array_val;
    Object object_val;

    static JsonValue make_null();
    static JsonValue make_bool(bool v);
    static JsonValue make_int(std::int64_t v);
    static JsonValue make_double(double v);
    static JsonValue make_string(std::string v);
    static JsonValue make_array();
    static JsonValue make_object();

    bool is_null() const { return kind == JsonKind::null_v; }
    bool is_bool() const { return kind == JsonKind::bool_v; }
    bool is_int() const { return kind == JsonKind::int_v; }
    bool is_number() const { return kind == JsonKind::int_v || kind == JsonKind::double_v; }
    bool is_string() const { return kind == JsonKind::string_v; }
    bool is_array() const { return kind == JsonKind::array_v; }
    bool is_object() const { return kind == JsonKind::object_v; }

    const JsonValue* find(std::string_view key) const;
    JsonValue* mutable_find(std::string_view key);
    void set(std::string key, JsonValue value);

    bool get_string(std::string_view key, std::string& out) const;
    bool get_int(std::string_view key, std::int64_t& out) const;
    bool get_bool(std::string_view key, bool& out) const;
    double as_double() const;
};

bool parse_json(std::string_view text, JsonValue& out, std::string& why, bool reject_duplicate_keys = false,
                std::size_t max_bytes = 1024u * 1024u, int max_depth = 64);

std::string dump_json(const JsonValue& value);

}  // namespace nexus::app::broker
