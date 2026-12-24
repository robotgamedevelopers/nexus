#include "json.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <utility>

namespace nexus::app::drivers {

JsonValue::JsonValue(std::uint64_t u) {
    if (u <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
        data = static_cast<std::int64_t>(u);
    } else {
        data = static_cast<double>(u);
    }
}

std::optional<bool> JsonValue::as_bool() const {
    if (const auto* p = std::get_if<bool>(&data)) return *p;
    return std::nullopt;
}

std::optional<std::int64_t> JsonValue::as_i64() const {
    if (const auto* p = std::get_if<std::int64_t>(&data)) return *p;
    if (const auto* d = std::get_if<double>(&data)) {
        if (std::isfinite(*d) && std::trunc(*d) == *d &&
            *d >= -9007199254740991.0 && *d <= 9007199254740991.0) {
            return static_cast<std::int64_t>(*d);
        }
    }
    return std::nullopt;
}

std::optional<std::uint64_t> JsonValue::as_u64() const {
    const auto i = as_i64();
    if (i.has_value() && *i >= 0) return static_cast<std::uint64_t>(*i);
    if (const auto* d = std::get_if<double>(&data)) {
        if (std::isfinite(*d) && *d >= 0.0 && std::trunc(*d) == *d && *d <= 18446744073709549568.0) {
            return static_cast<std::uint64_t>(*d);
        }
    }
    return std::nullopt;
}

std::optional<double> JsonValue::as_double() const {
    if (const auto* i = std::get_if<std::int64_t>(&data)) return static_cast<double>(*i);
    if (const auto* d = std::get_if<double>(&data)) return *d;
    return std::nullopt;
}

const std::string* JsonValue::as_string() const { return std::get_if<std::string>(&data); }
const JsonValue::Array* JsonValue::as_array() const { return std::get_if<Array>(&data); }
const JsonValue::Object* JsonValue::as_object() const { return std::get_if<Object>(&data); }
JsonValue::Object* JsonValue::as_object_mut() { return std::get_if<Object>(&data); }

const JsonValue* JsonValue::get(std::string_view key) const {
    const auto* o = as_object();
    if (!o) return nullptr;
    auto it = o->find(std::string(key));
    return it == o->end() ? nullptr : &it->second;
}

std::optional<std::string> JsonValue::get_str(std::string_view key) const {
    const JsonValue* v = get(key);
    if (!v) return std::nullopt;
    const auto* s = v->as_string();
    return s ? std::optional<std::string>(*s) : std::nullopt;
}

std::optional<std::int64_t> JsonValue::get_i64(std::string_view key) const {
    const JsonValue* v = get(key);
    return v ? v->as_i64() : std::nullopt;
}

std::optional<std::uint64_t> JsonValue::get_u64(std::string_view key) const {
    const JsonValue* v = get(key);
    return v ? v->as_u64() : std::nullopt;
}

std::optional<double> JsonValue::get_double(std::string_view key) const {
    const JsonValue* v = get(key);
    return v ? v->as_double() : std::nullopt;
}

std::optional<bool> JsonValue::get_bool(std::string_view key) const {
    const JsonValue* v = get(key);
    return v ? v->as_bool() : std::nullopt;
}

namespace {

void append_escaped_string(std::string& out, std::string_view s) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
}

void dump_into(const JsonValue& v, std::string& out) {
    if (v.is_null()) {
        out += "null";
    } else if (const auto b = v.as_bool()) {
        out += (*b ? "true" : "false");
    } else if (const auto* i = std::get_if<std::int64_t>(&v.data)) {
        out += std::to_string(*i);
    } else if (const auto* d = std::get_if<double>(&v.data)) {
        if (!std::isfinite(*d)) {
            out += "null";
        } else {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.17g", *d);
            out += buf;
        }
    } else if (const auto* s = v.as_string()) {
        append_escaped_string(out, *s);
    } else if (const auto* a = v.as_array()) {
        out.push_back('[');
        for (std::size_t k = 0; k < a->size(); ++k) {
            if (k > 0) out.push_back(',');
            dump_into((*a)[k], out);
        }
        out.push_back(']');
    } else if (const auto* o = v.as_object()) {
        out.push_back('{');
        bool first = true;
        for (const auto& [k, val] : *o) {
            if (!first) out.push_back(',');
            first = false;
            append_escaped_string(out, k);
            out.push_back(':');
            dump_into(val, out);
        }
        out.push_back('}');
    }
}

class Parser {
public:
    // lenient: what v1's readers accept and strict JSON does not (parse_vendor_json).
    Parser(std::string_view input, std::size_t max_depth, std::size_t max_values, bool lenient = false)
        : s_(input), max_depth_(max_depth), max_values_(max_values), lenient_(lenient) {}

    Status parse(JsonValue& out) {
        skip_ws();
        Status st = parse_value(out, 0);
        if (!st.is_ok()) return st;
        skip_ws();
        if (pos_ != s_.size()) {
            return Status::failed("trailing characters after JSON value");
        }
        return Status::ok();
    }

private:
    void skip_ws() {
        while (pos_ < s_.size()) {
            const char c = s_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    static bool is_hex(char c, unsigned& out) {
        if (c >= '0' && c <= '9') { out = static_cast<unsigned>(c - '0'); return true; }
        if (c >= 'a' && c <= 'f') { out = static_cast<unsigned>(10 + c - 'a'); return true; }
        if (c >= 'A' && c <= 'F') { out = static_cast<unsigned>(10 + c - 'A'); return true; }
        return false;
    }

    Status parse_hex4(std::uint32_t& code) {
        if (pos_ + 4 > s_.size()) return Status::failed("truncated \\uXXXX escape");
        code = 0;
        for (int i = 0; i < 4; ++i) {
            unsigned nib = 0;
            if (!is_hex(s_[pos_ + i], nib)) return Status::failed("invalid hex digit in \\uXXXX escape");
            code = (code << 4) | nib;
        }
        pos_ += 4;
        return Status::ok();
    }

    static void append_utf8(std::string& out, std::uint32_t cp) {
        if (cp <= 0x7Fu) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FFu) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0xFFFFu) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }

    Status parse_string(std::string& out) {
        if (pos_ >= s_.size() || s_[pos_] != '"') return Status::failed("expected '\"'");
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            const unsigned char c = static_cast<unsigned char>(s_[pos_++]);
            if (c == '"') return Status::ok();
            if (c < 0x20u) return Status::failed("unescaped control character in JSON string");
            if (c != '\\') {
                out.push_back(static_cast<char>(c));
                continue;
            }
            if (pos_ >= s_.size()) return Status::failed("unterminated escape sequence in JSON string");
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
                    std::uint32_t cp = 0;
                    Status h = parse_hex4(cp);
                    if (!h.is_ok()) return h;
                    if (lenient_ && cp >= 0xD800u && cp <= 0xDFFFu) {
                        // A pair is one character; a half alone is U+FFFD, and what follows it is read for itself.
                        const std::size_t after = pos_;
                        std::uint32_t low = 0;
                        if (cp <= 0xDBFFu && s_.substr(pos_, 2) == "\\u" && (pos_ += 2, parse_hex4(low).is_ok()) &&
                            low >= 0xDC00u && low <= 0xDFFFu) {
                            cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                        } else {
                            pos_ = after;
                            cp = 0xFFFDu;
                        }
                    } else if (cp >= 0xD800u && cp <= 0xDBFFu) {
                        if (pos_ + 2 > s_.size() || s_[pos_] != '\\' || s_[pos_ + 1] != 'u') {
                            return Status::failed("lone high surrogate in JSON string");
                        }
                        pos_ += 2;
                        std::uint32_t low = 0;
                        Status h2 = parse_hex4(low);
                        if (!h2.is_ok()) return h2;
                        if (low < 0xDC00u || low > 0xDFFFu) {
                            return Status::failed("invalid low surrogate in JSON string");
                        }
                        cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                    } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                        return Status::failed("unexpected low surrogate in JSON string");
                    }
                    append_utf8(out, cp);
                    break;
                }
                default:
                    return Status::failed("invalid escape in JSON string");
            }
        }
        return Status::failed("unterminated JSON string");
    }

    Status parse_number(JsonValue& out) {
        const std::size_t start = pos_;
        if (s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
            return Status::failed("invalid JSON number");
        }
        if (s_[pos_] == '0') {
            ++pos_;
        } else {
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        }
        bool is_float = false;
        if (pos_ < s_.size() && s_[pos_] == '.') {
            is_float = true;
            ++pos_;
            if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
                return Status::failed("invalid fraction in JSON number");
            }
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
                return Status::failed("invalid exponent in JSON number");
            }
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        }

        const std::string token(s_.substr(start, pos_ - start));
        if (!is_float) {
            char* endp = nullptr;
            errno = 0;
            const long long val = std::strtoll(token.c_str(), &endp, 10);
            if (errno == 0 && endp == token.c_str() + token.size()) {
                out = JsonValue(static_cast<std::int64_t>(val));
                return Status::ok();
            }
        }
        char* endp = nullptr;
        errno = 0;
        const double d = std::strtod(token.c_str(), &endp);
        if (lenient_ && endp == token.c_str() + token.size()) {
            out = JsonValue(d);  // past a double's range: infinity, or the nearest to zero
            return Status::ok();
        }
        if (errno == ERANGE || endp != token.c_str() + token.size() || !std::isfinite(d)) {
            return Status::failed("JSON number out of range");
        }
        out = JsonValue(d);
        return Status::ok();
    }

    Status parse_value(JsonValue& out, std::size_t depth) {
        if (depth > max_depth_) return Status::failed("JSON nesting exceeds maximum depth");
        if (++values_ > max_values_) return Status::refused(std::string(kJsonValueLimitRefusal));
        skip_ws();
        if (pos_ >= s_.size()) return Status::failed("unexpected end of JSON input");
        const char c = s_[pos_];
        if (lenient_ && (c == 'N' || c == 'I' || (c == '-' && s_.substr(pos_, 2) == "-I"))) {
            const double inf = std::numeric_limits<double>::infinity();
            const std::pair<std::string_view, double> words[] = {
                {"NaN", std::numeric_limits<double>::quiet_NaN()}, {"Infinity", inf}, {"-Infinity", -inf}};
            for (const auto& [word, value] : words) {
                if (s_.substr(pos_, word.size()) != word) continue;
                pos_ += word.size();
                out = JsonValue(value);
                return Status::ok();
            }
            return Status::failed("invalid literal");
        }
        if (c == 'n') {
            if (s_.substr(pos_, 4) != "null") return Status::failed("invalid literal");
            pos_ += 4;
            out = JsonValue(nullptr);
            return Status::ok();
        }
        if (c == 't') {
            if (s_.substr(pos_, 4) != "true") return Status::failed("invalid literal");
            pos_ += 4;
            out = JsonValue(true);
            return Status::ok();
        }
        if (c == 'f') {
            if (s_.substr(pos_, 5) != "false") return Status::failed("invalid literal");
            pos_ += 5;
            out = JsonValue(false);
            return Status::ok();
        }
        if (c == '"') {
            std::string str;
            Status st = parse_string(str);
            if (!st.is_ok()) return st;
            out = JsonValue(std::move(str));
            return Status::ok();
        }
        if (c == '[') {
            ++pos_;
            JsonValue::Array arr;
            skip_ws();
            if (pos_ < s_.size() && s_[pos_] == ']') {
                ++pos_;
                out = JsonValue(std::move(arr));
                return Status::ok();
            }
            for (;;) {
                JsonValue elem;
                Status st = parse_value(elem, depth + 1);
                if (!st.is_ok()) return st;
                arr.push_back(std::move(elem));
                skip_ws();
                if (pos_ >= s_.size()) return Status::failed("unterminated JSON array");
                if (s_[pos_] == ']') { ++pos_; break; }
                if (s_[pos_] != ',') return Status::failed("expected ',' or ']' in JSON array");
                ++pos_;
            }
            out = JsonValue(std::move(arr));
            return Status::ok();
        }
        if (c == '{') {
            ++pos_;
            JsonValue::Object obj;
            skip_ws();
            if (pos_ < s_.size() && s_[pos_] == '}') {
                ++pos_;
                out = JsonValue(std::move(obj));
                return Status::ok();
            }
            for (;;) {
                skip_ws();
                std::string key;
                Status ks = parse_string(key);
                if (!ks.is_ok()) return ks;
                skip_ws();
                if (pos_ >= s_.size() || s_[pos_] != ':') return Status::failed("expected ':' in JSON object");
                ++pos_;
                JsonValue val;
                Status vs = parse_value(val, depth + 1);
                if (!vs.is_ok()) return vs;
                if (lenient_) {
                    obj.insert_or_assign(std::move(key), std::move(val));
                } else if (!obj.emplace(std::move(key), std::move(val)).second) {
                    return Status::refused("duplicate field in JSON object");
                }
                skip_ws();
                if (pos_ >= s_.size()) return Status::failed("unterminated JSON object");
                if (s_[pos_] == '}') { ++pos_; break; }
                if (s_[pos_] != ',') return Status::failed("expected ',' or '}' in JSON object");
                ++pos_;
            }
            out = JsonValue(std::move(obj));
            return Status::ok();
        }
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
            return parse_number(out);
        }
        return Status::failed("unexpected token in JSON input");
    }

    std::string_view s_;
    std::size_t max_depth_;
    std::size_t max_values_;
    bool lenient_;
    std::size_t values_ = 0;
    std::size_t pos_ = 0;
};

} // namespace

std::string JsonValue::dump() const {
    std::string out;
    dump_into(*this, out);
    return out;
}

Status parse_json(std::string_view text, JsonValue& out, std::size_t max_bytes, std::size_t max_depth,
                  std::size_t max_values) {
    if (text.size() > max_bytes) {
        return Status::refused("JSON payload exceeds size limit");
    }
    Parser p(text, max_depth, max_values);
    return p.parse(out);
}

Status parse_vendor_json(std::string_view text, JsonValue& out, std::size_t max_bytes, std::size_t max_values) {
    if (text.size() > max_bytes) return Status::refused("JSON payload exceeds size limit");
    Parser p(text, kMaxVendorJsonDepth, max_values, /*lenient=*/true);
    return p.parse(out);
}

} // namespace nexus::app::drivers
