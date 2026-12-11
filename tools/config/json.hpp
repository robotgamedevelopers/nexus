#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::config {

enum class JsonKind { Null, Bool, Int, Double, String, Array, Object };

struct Json {
    JsonKind kind = JsonKind::Null;
    bool boolean = false;
    int64_t int_val = 0;
    double double_val = 0.0;
    std::string str;
    std::vector<Json> arr;
    std::vector<std::pair<std::string, Json>> obj;

    static Json make_null() { return Json{}; }
    static Json make_bool(bool b) {
        Json j;
        j.kind = JsonKind::Bool;
        j.boolean = b;
        return j;
    }
    static Json make_int(int64_t v) {
        Json j;
        j.kind = JsonKind::Int;
        j.int_val = v;
        j.double_val = static_cast<double>(v);
        return j;
    }
    static Json make_double(double v) {
        Json j;
        j.kind = JsonKind::Double;
        j.double_val = v;
        return j;
    }
    static Json make_string(std::string s) {
        Json j;
        j.kind = JsonKind::String;
        j.str = std::move(s);
        return j;
    }
    static Json make_array(std::vector<Json> a = {}) {
        Json j;
        j.kind = JsonKind::Array;
        j.arr = std::move(a);
        return j;
    }
    static Json make_object(std::vector<std::pair<std::string, Json>> o = {}) {
        Json j;
        j.kind = JsonKind::Object;
        j.obj = std::move(o);
        return j;
    }

    const Json* find(std::string_view key) const;
    const Json* find_ci(std::string_view key) const;
};

bool json_parse(std::string_view in, Json& out, std::string& error);
bool json_valid(std::string_view in);

// Encode a JSON string with SetEscapeHTML(false) semantics; when escape_odd_runes
// is true, U+2028..U+202E and U+2066..U+2069 are emitted as \uXXXX.
std::string json_quote(std::string_view s, bool escape_odd_runes = false);

// Escape odd runes in already-encoded JSON text.
std::string escape_odd_runes(std::string_view s);

// Compact JSON encoding (sorts object keys when sort_keys is true, matching Go maps).
std::string json_dump(const Json& v, bool sort_keys = true, bool escape_odd = false);
std::string json_dump_indent(const Json& v, bool sort_keys = true);

std::string json_marshal_string_array(const std::vector<std::string>& a);
std::string json_marshal_string_map(const std::map<std::string, std::string>& m);
std::string json_marshal_opt_string_map(bool present, const std::map<std::string, std::string>& m);

}  // namespace nexus::config
