#include "json.hpp"

#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>

namespace nexus::sprint_tool {
namespace {

bool iequals(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

void append_utf8(std::string& out, std::uint32_t cp) {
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

class Parser {
public:
    explicit Parser(const std::string& in) : in_(in) {}

    bool parse(JsonValue& out, std::string& err) {
        skip_ws();
        if (!parse_value(out, 0, err)) return false;
        skip_ws();
        if (pos_ != in_.size()) {
            err = "unexpected trailing data";
            return false;
        }
        return true;
    }

private:
    const std::string& in_;
    std::size_t pos_ = 0;

    void skip_ws() {
        while (pos_ < in_.size()) {
            const char c = in_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool parse_value(JsonValue& out, int depth, std::string& err) {
        if (depth > 128) {
            err = "json nesting too deep";
            return false;
        }
        skip_ws();
        if (pos_ >= in_.size()) {
            err = "unexpected end of json";
            return false;
        }
        const char c = in_[pos_];
        if (c == '{') return parse_object(out, depth + 1, err);
        if (c == '[') return parse_array(out, depth + 1, err);
        if (c == '"') {
            out = JsonValue{};
            out.kind = JsonValue::Kind::String;
            return parse_string(out.s, err);
        }
        if (c == 't') return parse_literal("true", JsonValue::Kind::Bool, true, out, err);
        if (c == 'f') return parse_literal("false", JsonValue::Kind::Bool, false, out, err);
        if (c == 'n') return parse_literal("null", JsonValue::Kind::Null, false, out, err);
        if (c == '-' || (c >= '0' && c <= '9')) return parse_number(out, err);
        err = "unexpected character in json";
        return false;
    }

    bool parse_literal(const char* lit, JsonValue::Kind kind, bool bval, JsonValue& out, std::string& err) {
        const std::size_t n = std::char_traits<char>::length(lit);
        if (in_.compare(pos_, n, lit) != 0) {
            err = "invalid json literal";
            return false;
        }
        pos_ += n;
        out = JsonValue{};
        out.kind = kind;
        out.b = bval;
        return true;
    }

    bool parse_hex4(std::uint32_t& out, std::string& err) {
        if (pos_ + 4 > in_.size()) {
            err = "truncated unicode escape";
            return false;
        }
        std::uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = in_[pos_++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<std::uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<std::uint32_t>(10 + c - 'a');
            else if (c >= 'A' && c <= 'F') v |= static_cast<std::uint32_t>(10 + c - 'A');
            else {
                err = "invalid hex digit in unicode escape";
                return false;
            }
        }
        out = v;
        return true;
    }

    bool parse_string(std::string& out, std::string& err) {
        if (pos_ >= in_.size() || in_[pos_] != '"') {
            err = "expected '\"'";
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < in_.size()) {
            const unsigned char c = static_cast<unsigned char>(in_[pos_++]);
            if (c == '"') return true;
            if (c < 0x20u) {
                err = "unescaped control character in json string";
                return false;
            }
            if (c != '\\') {
                out.push_back(static_cast<char>(c));
                continue;
            }
            if (pos_ >= in_.size()) {
                err = "truncated escape in json string";
                return false;
            }
            const char esc = in_[pos_++];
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
                    if (!parse_hex4(cp, err)) return false;
                    if (cp >= 0xD800u && cp <= 0xDBFFu) {
                        if (pos_ + 2 <= in_.size() && in_[pos_] == '\\' && in_[pos_ + 1] == 'u') {
                            pos_ += 2;
                            std::uint32_t low = 0;
                            if (!parse_hex4(low, err)) return false;
                            if (low >= 0xDC00u && low <= 0xDFFFu) {
                                cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                            } else {
                                cp = 0xFFFDu;
                            }
                        } else {
                            cp = 0xFFFDu;
                        }
                    } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                        cp = 0xFFFDu;
                    }
                    append_utf8(out, cp);
                    break;
                }
                default:
                    err = "invalid escape in json string";
                    return false;
            }
        }
        err = "unterminated json string";
        return false;
    }

    bool parse_number(JsonValue& out, std::string& err) {
        const std::size_t start = pos_;
        if (in_[pos_] == '-') ++pos_;
        if (pos_ >= in_.size() || !std::isdigit(static_cast<unsigned char>(in_[pos_]))) {
            err = "invalid json number";
            return false;
        }
        if (in_[pos_] == '0') {
            ++pos_;
        } else {
            while (pos_ < in_.size() && std::isdigit(static_cast<unsigned char>(in_[pos_]))) ++pos_;
        }
        bool is_float = false;
        if (pos_ < in_.size() && in_[pos_] == '.') {
            is_float = true;
            ++pos_;
            if (pos_ >= in_.size() || !std::isdigit(static_cast<unsigned char>(in_[pos_]))) {
                err = "invalid json fraction";
                return false;
            }
            while (pos_ < in_.size() && std::isdigit(static_cast<unsigned char>(in_[pos_]))) ++pos_;
        }
        if (pos_ < in_.size() && (in_[pos_] == 'e' || in_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < in_.size() && (in_[pos_] == '+' || in_[pos_] == '-')) ++pos_;
            if (pos_ >= in_.size() || !std::isdigit(static_cast<unsigned char>(in_[pos_]))) {
                err = "invalid json exponent";
                return false;
            }
            while (pos_ < in_.size() && std::isdigit(static_cast<unsigned char>(in_[pos_]))) ++pos_;
        }
        const std::string token = in_.substr(start, pos_ - start);
        out = JsonValue{};
        if (!is_float) {
            std::int64_t val = 0;
            const auto res = std::from_chars(token.data(), token.data() + token.size(), val);
            if (res.ec == std::errc{} && res.ptr == token.data() + token.size()) {
                out.kind = JsonValue::Kind::Int;
                out.i = val;
                out.d = static_cast<double>(val);
                return true;
            }
        }
        char* endp = nullptr;
        const double dv = std::strtod(token.c_str(), &endp);
        if (endp != token.c_str() + token.size() || !std::isfinite(dv)) {
            err = "json number out of range";
            return false;
        }
        out.kind = JsonValue::Kind::Double;
        out.d = dv;
        return true;
    }

    bool parse_array(JsonValue& out, int depth, std::string& err) {
        ++pos_;  // '['
        out = JsonValue{};
        out.kind = JsonValue::Kind::Array;
        skip_ws();
        if (pos_ < in_.size() && in_[pos_] == ']') {
            ++pos_;
            return true;
        }
        for (;;) {
            JsonValue elem;
            if (!parse_value(elem, depth, err)) return false;
            out.arr.push_back(std::move(elem));
            skip_ws();
            if (pos_ >= in_.size()) {
                err = "unterminated json array";
                return false;
            }
            if (in_[pos_] == ']') {
                ++pos_;
                return true;
            }
            if (in_[pos_] != ',') {
                err = "expected ',' or ']' in json array";
                return false;
            }
            ++pos_;
        }
    }

    bool parse_object(JsonValue& out, int depth, std::string& err) {
        ++pos_;  // '{'
        out = JsonValue{};
        out.kind = JsonValue::Kind::Object;
        skip_ws();
        if (pos_ < in_.size() && in_[pos_] == '}') {
            ++pos_;
            return true;
        }
        for (;;) {
            skip_ws();
            std::string key;
            if (!parse_string(key, err)) return false;
            skip_ws();
            if (pos_ >= in_.size() || in_[pos_] != ':') {
                err = "expected ':' in json object";
                return false;
            }
            ++pos_;
            JsonValue val;
            if (!parse_value(val, depth, err)) return false;
            out.obj[std::move(key)] = std::move(val);
            skip_ws();
            if (pos_ >= in_.size()) {
                err = "unterminated json object";
                return false;
            }
            if (in_[pos_] == '}') {
                ++pos_;
                return true;
            }
            if (in_[pos_] != ',') {
                err = "expected ',' or '}' in json object";
                return false;
            }
            ++pos_;
        }
    }
};

}  // namespace

bool parse_json(const std::string& input, JsonValue& out, std::string& err) {
    Parser p(input);
    return p.parse(out, err);
}

const JsonValue* json_find_ci(const JsonValue& obj, const std::string& key) {
    if (!obj.is_object()) return nullptr;
    auto exact = obj.obj.find(key);
    if (exact != obj.obj.end()) return &exact->second;
    for (const auto& kv : obj.obj) {
        if (iequals(kv.first, key)) return &kv.second;
    }
    return nullptr;
}

std::string json_quote(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    static const char kHex[] = "0123456789abcdef";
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
                if (c < 0x20u) {
                    out += "\\u00";
                    out.push_back(kHex[(c >> 4) & 0xFu]);
                    out.push_back(kHex[c & 0xFu]);
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

std::string json_quote_array(const std::vector<std::string>& items) {
    std::string out = "[";
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i > 0) out.push_back(',');
        out += json_quote(items[i]);
    }
    out.push_back(']');
    return out;
}

}  // namespace nexus::sprint_tool
