#include "json_mini.h"
#include "utf8_unicode.h"

#include <cstdint>
#include <utility>
#include <vector>

namespace nexus::capabilities::detail {

JsonValue::JsonValue() = default;
JsonValue::JsonValue(const JsonValue&) = default;
JsonValue::JsonValue(JsonValue&&) noexcept = default;
JsonValue& JsonValue::operator=(const JsonValue&) = default;
JsonValue& JsonValue::operator=(JsonValue&& other) noexcept {
    if (this != &other) {
        JsonValue old(std::move(*this));
        kind = other.kind;
        bool_val = other.bool_val;
        string_val = std::move(other.string_val);
        array_val = std::move(other.array_val);
        object_val = std::move(other.object_val);
        other.kind = Kind::null_v;
        other.bool_val = false;
    }
    return *this;
}
JsonValue::~JsonValue() {
    if (array_val.empty() && object_val.empty()) {
        return;
    }
    std::vector<JsonValue> work;
    auto drain = [&](JsonValue& v) {
        for (auto& elem : v.array_val) {
            work.push_back(std::move(elem));
        }
        v.array_val.clear();
        for (auto& mem : v.object_val) {
            work.push_back(std::move(mem.value));
        }
        v.object_val.clear();
    };
    drain(*this);
    while (!work.empty()) {
        JsonValue cur = std::move(work.back());
        work.pop_back();
        drain(cur);
    }
}

const JsonValue* JsonValue::find(std::string_view key) const {
    if (kind != Kind::object_v) {
        return nullptr;
    }
    for (auto it = object_val.rbegin(); it != object_val.rend(); ++it) {
        if (it->key == key) {
            return &it->value;
        }
    }
    for (auto it = object_val.rbegin(); it != object_val.rend(); ++it) {
        if (equal_fold(it->key, key)) {
            return &it->value;
        }
    }
    return nullptr;
}

namespace {

bool is_json_ws(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool hex_digit(char c, unsigned& val) {
    if (c >= '0' && c <= '9') {
        val = static_cast<unsigned>(c - '0');
        return true;
    }
    if (c >= 'a' && c <= 'f') {
        val = static_cast<unsigned>(c - 'a' + 10);
        return true;
    }
    if (c >= 'A' && c <= 'F') {
        val = static_cast<unsigned>(c - 'A' + 10);
        return true;
    }
    return false;
}

class Parser {
public:
    Parser(std::string_view text, std::size_t max_depth) : text_(text), max_depth_(max_depth) {}

    bool parse(JsonValue& out, std::string& err) {
        skip_ws();
        if (!parse_iterative(out, err)) {
            return false;
        }
        skip_ws();
        if (pos_ != text_.size()) {
            err = "unexpected trailing data in JSON";
            return false;
        }
        return true;
    }

private:
    struct Frame {
        bool is_object = false;
        JsonValue value;
        std::string key;
    };

    std::string_view text_;
    std::size_t pos_ = 0;
    std::size_t max_depth_;

    void skip_ws() {
        while (pos_ < text_.size() && is_json_ws(text_[pos_])) {
            ++pos_;
        }
    }

    bool parse_u16(std::uint16_t& code, std::string& err) {
        if (pos_ + 4 > text_.size()) {
            err = "truncated unicode escape";
            return false;
        }
        std::uint32_t acc = 0;
        for (int i = 0; i < 4; ++i) {
            unsigned d = 0;
            if (!hex_digit(text_[pos_ + static_cast<std::size_t>(i)], d)) {
                err = "invalid hex digit in unicode escape";
                return false;
            }
            acc = (acc << 4) | d;
        }
        pos_ += 4;
        code = static_cast<std::uint16_t>(acc);
        return true;
    }

    bool parse_string(std::string& out, std::string& err) {
        if (pos_ >= text_.size() || text_[pos_] != '"') {
            err = "expected '\"'";
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < text_.size()) {
            char c = text_[pos_++];
            if (c == '"') {
                return true;
            }
            const auto uc = static_cast<unsigned char>(c);
            if (uc < 0x20u) {
                err = "unescaped control character in JSON string";
                return false;
            }
            if (uc >= 0x80u) {
                --pos_;
                std::uint32_t cp = 0;
                bool valid = false;
                decode_utf8_rune(text_, pos_, cp, valid);
                append_utf8(cp, out);
                continue;
            }
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (pos_ >= text_.size()) {
                err = "unterminated escape in JSON string";
                return false;
            }
            char esc = text_[pos_++];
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
                    std::uint16_t u1 = 0;
                    if (!parse_u16(u1, err)) {
                        return false;
                    }
                    if (u1 >= 0xD800u && u1 <= 0xDBFFu) {
                        const std::size_t saved_pos = pos_;
                        if (pos_ + 2 <= text_.size() && text_[pos_] == '\\' && text_[pos_ + 1] == 'u') {
                            pos_ += 2;
                            std::uint16_t u2 = 0;
                            if (!parse_u16(u2, err)) {
                                return false;
                            }
                            if (u2 >= 0xDC00u && u2 <= 0xDFFFu) {
                                std::uint32_t cp =
                                    0x10000u + ((static_cast<std::uint32_t>(u1 - 0xD800u) << 10) |
                                                static_cast<std::uint32_t>(u2 - 0xDC00u));
                                append_utf8(cp, out);
                            } else {
                                // Lone high surrogate: rewind so the following \uXXXX is decoded as its own unit.
                                pos_ = saved_pos;
                                append_utf8(0xFFFDu, out);
                            }
                        } else {
                            append_utf8(0xFFFDu, out);
                        }
                    } else if (u1 >= 0xDC00u && u1 <= 0xDFFFu) {
                        append_utf8(0xFFFDu, out);
                    } else {
                        append_utf8(u1, out);
                    }
                    break;
                }
                default:
                    err = "invalid escape in JSON string";
                    return false;
            }
        }
        err = "unterminated JSON string";
        return false;
    }

    bool parse_number(JsonValue& out, std::string& err) {
        std::size_t start = pos_;
        if (pos_ < text_.size() && text_[pos_] == '-') {
            ++pos_;
        }
        if (pos_ >= text_.size()) {
            err = "invalid JSON number";
            return false;
        }
        if (text_[pos_] == '0') {
            ++pos_;
        } else if (text_[pos_] >= '1' && text_[pos_] <= '9') {
            while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
                ++pos_;
            }
        } else {
            err = "invalid JSON number";
            return false;
        }
        if (pos_ < text_.size() && text_[pos_] == '.') {
            ++pos_;
            if (pos_ >= text_.size() || text_[pos_] < '0' || text_[pos_] > '9') {
                err = "invalid JSON fraction";
                return false;
            }
            while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
                ++pos_;
            }
        }
        if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) {
                ++pos_;
            }
            if (pos_ >= text_.size() || text_[pos_] < '0' || text_[pos_] > '9') {
                err = "invalid JSON exponent";
                return false;
            }
            while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
                ++pos_;
            }
        }
        out.kind = JsonValue::Kind::number_v;
        out.string_val = std::string(text_.substr(start, pos_ - start));
        return true;
    }

    bool parse_scalar_or_open(JsonValue& out, std::vector<Frame>& stack, std::string& err, bool& opened) {
        opened = false;
        skip_ws();
        if (pos_ >= text_.size()) {
            err = "unexpected end of JSON";
            return false;
        }
        char c = text_[pos_];
        if (c == '"') {
            out.kind = JsonValue::Kind::string_v;
            return parse_string(out.string_val, err);
        }
        if (c == '{' || c == '[') {
            if (stack.size() >= max_depth_) {
                err = "JSON nesting depth limit exceeded";
                return false;
            }
            const bool is_obj = (c == '{');
            const char close_ch = is_obj ? '}' : ']';
            ++pos_;
            skip_ws();
            if (pos_ < text_.size() && text_[pos_] == close_ch) {
                ++pos_;
                out.kind = is_obj ? JsonValue::Kind::object_v : JsonValue::Kind::array_v;
                return true;
            }
            Frame f;
            f.is_object = is_obj;
            f.value.kind = is_obj ? JsonValue::Kind::object_v : JsonValue::Kind::array_v;
            stack.push_back(std::move(f));
            opened = true;
            return true;
        }
        if (text_.substr(pos_, 4) == "true") {
            pos_ += 4;
            out.kind = JsonValue::Kind::bool_v;
            out.bool_val = true;
            return true;
        }
        if (text_.substr(pos_, 5) == "false") {
            pos_ += 5;
            out.kind = JsonValue::Kind::bool_v;
            out.bool_val = false;
            return true;
        }
        if (text_.substr(pos_, 4) == "null") {
            pos_ += 4;
            out.kind = JsonValue::Kind::null_v;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parse_number(out, err);
        }
        err = "unexpected token in JSON";
        return false;
    }

    bool parse_iterative(JsonValue& out, std::string& err) {
        std::vector<Frame> stack;
        bool opened = false;
        if (!parse_scalar_or_open(out, stack, err, opened)) {
            return false;
        }
        while (!stack.empty()) {
            Frame& top = stack.back();
            if (top.is_object) {
                skip_ws();
                if (pos_ >= text_.size() || text_[pos_] != '"') {
                    err = "expected object key string";
                    return false;
                }
                if (!parse_string(top.key, err)) {
                    return false;
                }
                skip_ws();
                if (pos_ >= text_.size() || text_[pos_] != ':') {
                    err = "expected ':' after object key";
                    return false;
                }
                ++pos_;
            }
            JsonValue val;
            if (!parse_scalar_or_open(val, stack, err, opened)) {
                return false;
            }
            if (opened) {
                continue;
            }
            while (true) {
                Frame& cur = stack.back();
                if (cur.is_object) {
                    cur.value.object_val.push_back(JsonMember{std::move(cur.key), std::move(val)});
                } else {
                    cur.value.array_val.push_back(std::move(val));
                }
                skip_ws();
                if (pos_ >= text_.size()) {
                    err = cur.is_object ? "unterminated JSON object" : "unterminated JSON array";
                    return false;
                }
                const char close_ch = cur.is_object ? '}' : ']';
                if (text_[pos_] == ',') {
                    ++pos_;
                    break;
                }
                if (text_[pos_] != close_ch) {
                    err = cur.is_object ? "expected ',' or '}' in JSON object"
                                        : "expected ',' or ']' in JSON array";
                    return false;
                }
                ++pos_;
                val = std::move(cur.value);
                stack.pop_back();
                if (stack.empty()) {
                    out = std::move(val);
                    return true;
                }
            }
        }
        return true;
    }
};

}  // namespace

bool parse_json(std::string_view text, JsonValue& out, std::string& err, std::size_t max_depth) {
    Parser p(text, max_depth);
    return p.parse(out, err);
}

std::string json_quote(std::string_view s) {
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    std::size_t pos = 0;
    while (pos < s.size()) {
        std::uint32_t cp = 0;
        bool valid = false;
        decode_utf8_rune(s, pos, cp, valid);
        if (!valid) {
            out += "\\ufffd";
            continue;
        }
        if (cp == 0x2028u) {
            out += "\\u2028";
            continue;
        }
        if (cp == 0x2029u) {
            out += "\\u2029";
            continue;
        }
        if (cp < 0x80u) {
            const unsigned char c = static_cast<unsigned char>(cp);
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
                        out.push_back(kHex[(c >> 4) & 0x0Fu]);
                        out.push_back(kHex[c & 0x0Fu]);
                    } else {
                        out.push_back(static_cast<char>(c));
                    }
                    break;
            }
        } else {
            append_utf8(cp, out);
        }
    }
    out.push_back('"');
    return out;
}

}  // namespace nexus::capabilities::detail
