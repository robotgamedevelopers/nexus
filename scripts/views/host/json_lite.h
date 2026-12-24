#pragma once

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <variant>
#include <vector>

namespace nexus::views::detail {

struct JsonValue;
using JsonArray = std::vector<JsonValue>;
using JsonObject = std::map<std::string, JsonValue>;

struct JsonValue {
    // uint64_t holds only a whole number above INT64_MAX, so an int from Starlark keeps every digit both ways.
    std::variant<std::nullptr_t, bool, std::string, double, int64_t, JsonArray, JsonObject, uint64_t> data;

    JsonValue() : data(nullptr) {}
    explicit JsonValue(std::nullptr_t) : data(nullptr) {}
    explicit JsonValue(bool b) : data(b) {}
    explicit JsonValue(int64_t i) : data(i) {}
    explicit JsonValue(uint64_t u) : data(u) {}
    explicit JsonValue(double d) : data(d) {}
    explicit JsonValue(std::string s) : data(std::move(s)) {}
    explicit JsonValue(const char* s) : data(s ? std::string(s) : std::string()) {}
    explicit JsonValue(JsonArray a) : data(std::move(a)) {}
    explicit JsonValue(JsonObject o) : data(std::move(o)) {}

    bool is_null() const { return std::holds_alternative<std::nullptr_t>(data); }
    bool is_bool() const { return std::holds_alternative<bool>(data); }
    bool is_string() const { return std::holds_alternative<std::string>(data); }
    bool is_int() const { return std::holds_alternative<int64_t>(data); }
    bool is_double() const { return std::holds_alternative<double>(data); }
    bool is_array() const { return std::holds_alternative<JsonArray>(data); }
    bool is_object() const { return std::holds_alternative<JsonObject>(data); }

    const std::string* as_string() const { return std::get_if<std::string>(&data); }
    const JsonArray* as_array() const { return std::get_if<JsonArray>(&data); }
    const JsonObject* as_object() const { return std::get_if<JsonObject>(&data); }

    bool as_bool_or(bool def) const {
        if (const auto* b = std::get_if<bool>(&data)) return *b;
        return def;
    }

    int64_t as_int_or(int64_t def) const {
        if (const auto* i = std::get_if<int64_t>(&data)) return *i;
        if (std::holds_alternative<uint64_t>(data)) return INT64_MAX;  // above INT64_MAX: not the default
        if (const auto* d = std::get_if<double>(&data)) return static_cast<int64_t>(*d);
        return def;
    }

    std::string as_string_or(const std::string& def) const {
        if (const auto* s = std::get_if<std::string>(&data)) return *s;
        return def;
    }

    bool operator==(const JsonValue& rhs) const { return data == rhs.data; }
    bool operator!=(const JsonValue& rhs) const { return data != rhs.data; }
};

inline std::string json_escape(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 2);
    out.push_back('"');
    for (unsigned char ch : in) {
        switch (ch) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (ch < 0x20u) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(ch));
                out += buf;
            } else {
                out.push_back(static_cast<char>(ch));
            }
            break;
        }
    }
    out.push_back('"');
    return out;
}

inline std::string json_dump(const JsonValue& v) {
    if (v.is_null()) return "null";
    if (const auto* b = std::get_if<bool>(&v.data)) return *b ? "true" : "false";
    if (const auto* i = std::get_if<int64_t>(&v.data)) return std::to_string(*i);
    if (const auto* u = std::get_if<uint64_t>(&v.data)) return std::to_string(*u);
    if (const auto* d = std::get_if<double>(&v.data)) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.17g", *d);
        return buf;
    }
    if (const auto* s = v.as_string()) return json_escape(*s);
    if (const auto* a = v.as_array()) {
        std::string out = "[";
        for (size_t idx = 0; idx < a->size(); ++idx) {
            if (idx > 0) out.push_back(',');
            out += json_dump((*a)[idx]);
        }
        out.push_back(']');
        return out;
    }
    if (const auto* o = v.as_object()) {
        std::string out = "{";
        bool first = true;
        for (const auto& kv : *o) {
            if (!first) out.push_back(',');
            first = false;
            out += json_escape(kv.first);
            out.push_back(':');
            out += json_dump(kv.second);
        }
        out.push_back('}');
        return out;
    }
    return "null";
}

class JsonParser {
public:
    explicit JsonParser(const std::string& input) : s_(input), pos_(0) {}

    bool parse(JsonValue& out, std::string& err) {
        skip_ws();
        if (!parse_value(out, 0, err)) return false;
        skip_ws();
        if (pos_ != s_.size()) {
            err = "trailing characters after JSON value";
            return false;
        }
        return true;
    }

private:
    const std::string& s_;
    size_t pos_;

    void skip_ws() {
        while (pos_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[pos_]))) {
            ++pos_;
        }
    }

    bool parse_value(JsonValue& out, int depth, std::string& err) {
        if (depth > 64) {
            err = "JSON nesting depth exceeded";
            return false;
        }
        skip_ws();
        if (pos_ >= s_.size()) {
            err = "unexpected end of JSON";
            return false;
        }
        char c = s_[pos_];
        if (c == 'n') return parse_lit("null", JsonValue(nullptr), out, err);
        if (c == 't') return parse_lit("true", JsonValue(true), out, err);
        if (c == 'f') return parse_lit("false", JsonValue(false), out, err);
        if (c == '"') {
            std::string str;
            if (!parse_string(str, err)) return false;
            out = JsonValue(std::move(str));
            return true;
        }
        if (c == '[') return parse_array(out, depth + 1, err);
        if (c == '{') return parse_object(out, depth + 1, err);
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) return parse_number(out, err);
        err = "unexpected token in JSON";
        return false;
    }

    bool parse_lit(const char* lit, JsonValue val, JsonValue& out, std::string& err) {
        size_t len = std::char_traits<char>::length(lit);
        if (s_.compare(pos_, len, lit) != 0) {
            err = std::string("expected ") + lit;
            return false;
        }
        pos_ += len;
        out = std::move(val);
        return true;
    }

    static bool hex_val(char c, uint32_t& out) {
        if (c >= '0' && c <= '9') { out = static_cast<uint32_t>(c - '0'); return true; }
        if (c >= 'a' && c <= 'f') { out = 10u + static_cast<uint32_t>(c - 'a'); return true; }
        if (c >= 'A' && c <= 'F') { out = 10u + static_cast<uint32_t>(c - 'A'); return true; }
        return false;
    }

    static void append_utf8(std::string& dst, uint32_t cp) {
        if (cp <= 0x7Fu) {
            dst.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FFu) {
            dst.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            dst.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0xFFFFu) {
            dst.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            dst.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            dst.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            dst.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            dst.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            dst.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            dst.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }

    bool parse_string(std::string& out, std::string& err) {
        if (pos_ >= s_.size() || s_[pos_] != '"') {
            err = "expected '\"'";
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            char c = s_[pos_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= s_.size()) {
                    err = "unterminated JSON escape";
                    return false;
                }
                char esc = s_[pos_++];
                switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    if (pos_ + 4 > s_.size()) {
                        err = "incomplete \\u escape";
                        return false;
                    }
                    uint32_t cp = 0;
                    for (int i = 0; i < 4; ++i) {
                        uint32_t d = 0;
                        if (!hex_val(s_[pos_++], d)) {
                            err = "invalid hex digit in \\u escape";
                            return false;
                        }
                        cp = (cp << 4) | d;
                    }
                    append_utf8(out, cp);
                    break;
                }
                default:
                    err = "unknown JSON escape";
                    return false;
                }
            } else {
                out.push_back(c);
            }
        }
        err = "unterminated JSON string";
        return false;
    }

    bool parse_number(JsonValue& out, std::string& err) {
        size_t start = pos_;
        bool is_float = false;
        if (s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
            err = "invalid JSON number";
            return false;
        }
        while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        if (pos_ < s_.size() && s_[pos_] == '.') {
            is_float = true;
            ++pos_;
            if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
                err = "invalid JSON fraction";
                return false;
            }
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
                err = "invalid JSON exponent";
                return false;
            }
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        }
        std::string token = s_.substr(start, pos_ - start);
        if (!is_float) {
            try {
                size_t idx = 0;
                int64_t v = std::stoll(token, &idx, 10);
                if (idx == token.size()) {
                    out = JsonValue(v);
                    return true;
                }
            } catch (...) {
                is_float = true;
            }
            // A whole number above INT64_MAX (up to UINT64_MAX) stays exact; it used to become a double.
            if (is_float && token[0] != '-') {
                try {
                    size_t idx = 0;
                    unsigned long long u = std::stoull(token, &idx, 10);
                    if (idx == token.size()) {
                        out = JsonValue(static_cast<uint64_t>(u));
                        return true;
                    }
                } catch (...) {
                }
            }
        }
        try {
            double dv = std::stod(token);
            out = JsonValue(dv);
            return true;
        } catch (...) {
            err = "number out of range";
            return false;
        }
    }

    bool parse_array(JsonValue& out, int depth, std::string& err) {
        ++pos_;
        JsonArray arr;
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == ']') {
            ++pos_;
            out = JsonValue(std::move(arr));
            return true;
        }
        while (true) {
            JsonValue elem;
            if (!parse_value(elem, depth, err)) return false;
            arr.push_back(std::move(elem));
            skip_ws();
            if (pos_ >= s_.size()) {
                err = "unterminated JSON array";
                return false;
            }
            if (s_[pos_] == ']') {
                ++pos_;
                out = JsonValue(std::move(arr));
                return true;
            }
            if (s_[pos_] != ',') {
                err = "expected ',' or ']' in array";
                return false;
            }
            ++pos_;
        }
    }

    bool parse_object(JsonValue& out, int depth, std::string& err) {
        ++pos_;
        JsonObject obj;
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == '}') {
            ++pos_;
            out = JsonValue(std::move(obj));
            return true;
        }
        while (true) {
            skip_ws();
            std::string key;
            if (!parse_string(key, err)) return false;
            skip_ws();
            if (pos_ >= s_.size() || s_[pos_] != ':') {
                err = "expected ':' after object key";
                return false;
            }
            ++pos_;
            JsonValue val;
            if (!parse_value(val, depth, err)) return false;
            obj.insert_or_assign(std::move(key), std::move(val));
            skip_ws();
            if (pos_ >= s_.size()) {
                err = "unterminated JSON object";
                return false;
            }
            if (s_[pos_] == '}') {
                ++pos_;
                out = JsonValue(std::move(obj));
                return true;
            }
            if (s_[pos_] != ',') {
                err = "expected ',' or '}' in object";
                return false;
            }
            ++pos_;
        }
    }
};

inline bool parse_json(const std::string& input, JsonValue& out, std::string& err) {
    JsonParser parser(input);
    return parser.parse(out, err);
}

} // namespace nexus::views::detail
