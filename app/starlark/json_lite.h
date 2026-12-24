#pragma once

#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace nexus::starlark::detail {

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
    explicit JsonValue(JsonArray a) : data(std::move(a)) {}
    explicit JsonValue(JsonObject o) : data(std::move(o)) {}

    [[nodiscard]] bool is_null() const { return std::holds_alternative<std::nullptr_t>(data); }
    [[nodiscard]] bool is_bool() const { return std::holds_alternative<bool>(data); }
    [[nodiscard]] bool is_string() const { return std::holds_alternative<std::string>(data); }
    [[nodiscard]] bool is_int() const { return std::holds_alternative<int64_t>(data); }
    [[nodiscard]] bool is_double() const { return std::holds_alternative<double>(data); }
    [[nodiscard]] bool is_array() const { return std::holds_alternative<JsonArray>(data); }
    [[nodiscard]] bool is_object() const { return std::holds_alternative<JsonObject>(data); }

    [[nodiscard]] const std::string* as_string() const { return std::get_if<std::string>(&data); }
    [[nodiscard]] const JsonArray* as_array() const { return std::get_if<JsonArray>(&data); }
    [[nodiscard]] const JsonObject* as_object() const { return std::get_if<JsonObject>(&data); }

    [[nodiscard]] bool operator==(const JsonValue& rhs) const { return data == rhs.data; }
    [[nodiscard]] bool operator!=(const JsonValue& rhs) const { return data != rhs.data; }
};

[[nodiscard]] inline std::string json_escape(std::string_view in) {
    std::string out;
    out.reserve(in.size() + 2u);
    out.push_back('"');
    for (char raw_ch : in) {
        const auto ch = static_cast<unsigned char>(raw_ch);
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

[[nodiscard]] inline std::string json_dump(const JsonValue& v) {
    if (v.is_null()) return "null";
    if (const auto* b = std::get_if<bool>(&v.data)) return *b ? "true" : "false";
    if (const auto* i = std::get_if<int64_t>(&v.data)) return std::to_string(*i);
    if (const auto* u = std::get_if<uint64_t>(&v.data)) return std::to_string(*u);
    if (const auto* d = std::get_if<double>(&v.data)) {
        if (!std::isfinite(*d)) return "null";
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.17g", *d);
        return buf;
    }
    if (const auto* s = v.as_string()) return json_escape(*s);
    if (const auto* a = v.as_array()) {
        std::string out = "[";
        for (size_t idx = 0; idx < a->size(); ++idx) {
            if (idx > 0u) out.push_back(',');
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
    explicit JsonParser(std::string_view input) : s_(input), pos_(0) {}

    [[nodiscard]] bool parse(JsonValue& out, std::string& err) {
        if (s_.size() > 4u * 1024u * 1024u) {
            err = "JSON input exceeds 4 MiB limit";
            return false;
        }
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
    std::string_view s_;
    size_t pos_;

    void skip_ws() {
        while (pos_ < s_.size()) {
            const unsigned char ch = static_cast<unsigned char>(s_[pos_]);
            if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    [[nodiscard]] bool parse_value(JsonValue& out, int depth, std::string& err) {
        if (depth > 64) {
            err = "JSON nesting depth exceeded";
            return false;
        }
        skip_ws();
        if (pos_ >= s_.size()) {
            err = "unexpected end of JSON";
            return false;
        }
        const char c = s_[pos_];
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

    [[nodiscard]] bool parse_lit(const char* lit, JsonValue val, JsonValue& out, std::string& err) {
        const size_t len = std::char_traits<char>::length(lit);
        if (s_.compare(pos_, len, lit) != 0) {
            err = std::string("expected ") + lit;
            return false;
        }
        pos_ += len;
        out = std::move(val);
        return true;
    }

    [[nodiscard]] static bool hex_val(char c, uint32_t& out) {
        if (c >= '0' && c <= '9') { out = static_cast<uint32_t>(c - '0'); return true; }
        if (c >= 'a' && c <= 'f') { out = 10u + static_cast<uint32_t>(c - 'a'); return true; }
        if (c >= 'A' && c <= 'F') { out = 10u + static_cast<uint32_t>(c - 'A'); return true; }
        return false;
    }

    [[nodiscard]] bool read_hex4(uint32_t& cp, std::string& err) {
        if (pos_ + 4u > s_.size()) {
            err = "incomplete \\u escape";
            return false;
        }
        cp = 0;
        for (int i = 0; i < 4; ++i) {
            uint32_t d = 0;
            if (!hex_val(s_[pos_++], d)) {
                err = "invalid hex digit in \\u escape";
                return false;
            }
            cp = (cp << 4u) | d;
        }
        return true;
    }

    static void append_utf8(std::string& dst, uint32_t cp) {
        if (cp <= 0x7Fu) {
            dst.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FFu) {
            dst.push_back(static_cast<char>(0xC0u | (cp >> 6u)));
            dst.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0xFFFFu) {
            dst.push_back(static_cast<char>(0xE0u | (cp >> 12u)));
            dst.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
            dst.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            dst.push_back(static_cast<char>(0xF0u | (cp >> 18u)));
            dst.push_back(static_cast<char>(0x80u | ((cp >> 12u) & 0x3Fu)));
            dst.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
            dst.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }

    [[nodiscard]] bool parse_string(std::string& out, std::string& err) {
        if (pos_ >= s_.size() || s_[pos_] != '"') {
            err = "expected '\"'";
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            const unsigned char uch = static_cast<unsigned char>(s_[pos_++]);
            if (uch == '"') return true;
            if (uch < 0x20u) {
                err = "unescaped control character in JSON string";
                return false;
            }
            if (uch == '\\') {
                if (pos_ >= s_.size()) {
                    err = "unterminated JSON escape";
                    return false;
                }
                const char esc = s_[pos_++];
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
                    uint32_t cp = 0;
                    if (!read_hex4(cp, err)) return false;
                    if (cp >= 0xD800u && cp <= 0xDBFFu) {
                        if (pos_ + 2u > s_.size() || s_[pos_] != '\\' || s_[pos_ + 1u] != 'u') {
                            err = "unpaired high UTF-16 surrogate in JSON string";
                            return false;
                        }
                        pos_ += 2u;
                        uint32_t lo = 0;
                        if (!read_hex4(lo, err)) return false;
                        if (lo < 0xDC00u || lo > 0xDFFFu) {
                            err = "invalid low UTF-16 surrogate in JSON string";
                            return false;
                        }
                        cp = 0x10000u + (((cp - 0xD800u) << 10u) | (lo - 0xDC00u));
                    } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                        err = "unpaired low UTF-16 surrogate in JSON string";
                        return false;
                    }
                    append_utf8(out, cp);
                    break;
                }
                default:
                    err = "unknown JSON escape";
                    return false;
                }
            } else {
                out.push_back(static_cast<char>(uch));
            }
        }
        err = "unterminated JSON string";
        return false;
    }

    [[nodiscard]] bool parse_number(JsonValue& out, std::string& err) {
        const size_t start = pos_;
        bool is_float = false;
        if (s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
            err = "invalid JSON number";
            return false;
        }
        if (s_[pos_] == '0') {
            ++pos_;
            if (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
                err = "leading zero in JSON number";
                return false;
            }
        } else {
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        }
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
        const std::string token(s_.substr(start, pos_ - start));
        if (!is_float) {
            try {
                size_t idx = 0;
                const int64_t v = std::stoll(token, &idx, 10);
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
                    const unsigned long long u = std::stoull(token, &idx, 10);
                    if (idx == token.size()) {
                        out = JsonValue(static_cast<uint64_t>(u));
                        return true;
                    }
                } catch (...) {
                }
            }
        }
        try {
            const double dv = std::stod(token);
            if (!std::isfinite(dv)) {
                err = "non-finite JSON number";
                return false;
            }
            out = JsonValue(dv);
            return true;
        } catch (...) {
            err = "number out of range";
            return false;
        }
    }

    [[nodiscard]] bool parse_array(JsonValue& out, int depth, std::string& err) {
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

    [[nodiscard]] bool parse_object(JsonValue& out, int depth, std::string& err) {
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
            obj[std::move(key)] = std::move(val);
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

[[nodiscard]] inline bool parse_json(std::string_view s, JsonValue& out, std::string& err) {
    JsonParser parser(s);
    return parser.parse(out, err);
}

} // namespace nexus::starlark::detail
