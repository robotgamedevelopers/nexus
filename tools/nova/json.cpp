#include "json.h"

#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstdlib>

namespace nexus::nova {
namespace {

constexpr int kMaxJsonDepth = 128;

void appendUtf8(std::string& out, uint32_t cp) {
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

bool hexValue(char c, uint32_t& out) {
    if (c >= '0' && c <= '9') {
        out = static_cast<uint32_t>(c - '0');
        return true;
    }
    if (c >= 'a' && c <= 'f') {
        out = static_cast<uint32_t>(10 + (c - 'a'));
        return true;
    }
    if (c >= 'A' && c <= 'F') {
        out = static_cast<uint32_t>(10 + (c - 'A'));
        return true;
    }
    return false;
}

class Parser {
public:
    explicit Parser(std::string_view in) : in_(in) {}

    bool parseRoot(JsonValue& out, std::string& error) {
        skipWs();
        if (pos_ >= in_.size()) {
            error = "EOF";
            return false;
        }
        if (!parseValue(out, 0)) {
            error = error_.empty() ? "invalid JSON" : error_;
            return false;
        }
        skipWs();
        if (pos_ != in_.size()) {
            error = "unexpected trailing characters";
            return false;
        }
        return true;
    }

private:
    std::string_view in_;
    std::size_t pos_ = 0;
    std::string error_;

    void skipWs() {
        while (pos_ < in_.size()) {
            const char c = in_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool fail(std::string msg) {
        if (error_.empty()) {
            error_ = std::move(msg);
        }
        return false;
    }

    bool parseHex4(uint32_t& out) {
        if (pos_ + 4 > in_.size()) {
            return fail("truncated unicode escape");
        }
        uint32_t v = 0;
        for (int k = 0; k < 4; ++k) {
            uint32_t d = 0;
            if (!hexValue(in_[pos_ + k], d)) {
                return fail("invalid hex digit in unicode escape");
            }
            v = (v << 4) | d;
        }
        pos_ += 4;
        out = v;
        return true;
    }

    bool parseString(std::string& out) {
        if (pos_ >= in_.size() || in_[pos_] != '"') {
            return fail("expected '\"'");
        }
        ++pos_;
        out.clear();
        while (pos_ < in_.size()) {
            const unsigned char uc = static_cast<unsigned char>(in_[pos_]);
            if (uc == '"') {
                ++pos_;
                return true;
            }
            if (uc < 0x20u) {
                return fail("unescaped control character in string");
            }
            if (uc != '\\') {
                out.push_back(static_cast<char>(uc));
                ++pos_;
                continue;
            }
            ++pos_;
            if (pos_ >= in_.size()) {
                return fail("truncated escape in string");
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
                    uint32_t cp = 0;
                    if (!parseHex4(cp)) {
                        return false;
                    }
                    if (cp >= 0xD800u && cp <= 0xDBFFu) {
                        if (pos_ + 2 <= in_.size() && in_[pos_] == '\\' && in_[pos_ + 1] == 'u') {
                            const std::size_t saved = pos_;
                            pos_ += 2;
                            uint32_t low = 0;
                            if (!parseHex4(low)) {
                                return false;
                            }
                            if (low >= 0xDC00u && low <= 0xDFFFu) {
                                cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                            } else {
                                pos_ = saved;
                                cp = 0xFFFDu;
                            }
                        } else {
                            cp = 0xFFFDu;
                        }
                    } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                        cp = 0xFFFDu;
                    }
                    appendUtf8(out, cp);
                    break;
                }
                default:
                    return fail("invalid escape character");
            }
        }
        return fail("unterminated string");
    }

    bool parseNumber(std::string& out) {
        const std::size_t start = pos_;
        if (pos_ < in_.size() && in_[pos_] == '-') {
            ++pos_;
        }
        if (pos_ >= in_.size()) {
            return fail("invalid number");
        }
        if (in_[pos_] == '0') {
            ++pos_;
        } else if (in_[pos_] >= '1' && in_[pos_] <= '9') {
            while (pos_ < in_.size() && in_[pos_] >= '0' && in_[pos_] <= '9') {
                ++pos_;
            }
        } else {
            return fail("invalid number");
        }
        if (pos_ < in_.size() && in_[pos_] == '.') {
            ++pos_;
            if (pos_ >= in_.size() || in_[pos_] < '0' || in_[pos_] > '9') {
                return fail("invalid fraction in number");
            }
            while (pos_ < in_.size() && in_[pos_] >= '0' && in_[pos_] <= '9') {
                ++pos_;
            }
        }
        if (pos_ < in_.size() && (in_[pos_] == 'e' || in_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < in_.size() && (in_[pos_] == '+' || in_[pos_] == '-')) {
                ++pos_;
            }
            if (pos_ >= in_.size() || in_[pos_] < '0' || in_[pos_] > '9') {
                return fail("invalid exponent in number");
            }
            while (pos_ < in_.size() && in_[pos_] >= '0' && in_[pos_] <= '9') {
                ++pos_;
            }
        }
        out.assign(in_.substr(start, pos_ - start));
        return true;
    }

    bool parseValue(JsonValue& out, int depth) {
        if (depth > kMaxJsonDepth) {
            return fail("JSON nesting depth exceeded");
        }
        skipWs();
        if (pos_ >= in_.size()) {
            return fail("unexpected EOF");
        }
        const char c = in_[pos_];
        if (c == '"') {
            out = JsonValue{};
            out.kind = JsonValue::Kind::String;
            return parseString(out.text);
        }
        if (c == '{') {
            return parseObject(out, depth + 1);
        }
        if (c == '[') {
            return parseArray(out, depth + 1);
        }
        if (c == 't') {
            if (in_.substr(pos_, 4) == "true") {
                pos_ += 4;
                out = JsonValue{};
                out.kind = JsonValue::Kind::Bool;
                out.boolean = true;
                return true;
            }
            return fail("invalid literal");
        }
        if (c == 'f') {
            if (in_.substr(pos_, 5) == "false") {
                pos_ += 5;
                out = JsonValue{};
                out.kind = JsonValue::Kind::Bool;
                out.boolean = false;
                return true;
            }
            return fail("invalid literal");
        }
        if (c == 'n') {
            if (in_.substr(pos_, 4) == "null") {
                pos_ += 4;
                out = JsonValue{};
                out.kind = JsonValue::Kind::Null;
                return true;
            }
            return fail("invalid literal");
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            out = JsonValue{};
            out.kind = JsonValue::Kind::Number;
            return parseNumber(out.text);
        }
        return fail("unexpected character");
    }

    bool parseArray(JsonValue& out, int depth) {
        ++pos_;  // '['
        out = JsonValue{};
        out.kind = JsonValue::Kind::Array;
        skipWs();
        if (pos_ < in_.size() && in_[pos_] == ']') {
            ++pos_;
            return true;
        }
        while (true) {
            JsonValue elem;
            if (!parseValue(elem, depth)) {
                return false;
            }
            out.array.push_back(std::move(elem));
            skipWs();
            if (pos_ >= in_.size()) {
                return fail("unterminated array");
            }
            if (in_[pos_] == ']') {
                ++pos_;
                return true;
            }
            if (in_[pos_] != ',') {
                return fail("expected ',' or ']' in array");
            }
            ++pos_;
        }
    }

    bool parseObject(JsonValue& out, int depth) {
        ++pos_;  // '{'
        out = JsonValue{};
        out.kind = JsonValue::Kind::Object;
        skipWs();
        if (pos_ < in_.size() && in_[pos_] == '}') {
            ++pos_;
            return true;
        }
        while (true) {
            skipWs();
            std::string key;
            if (!parseString(key)) {
                return false;
            }
            skipWs();
            if (pos_ >= in_.size() || in_[pos_] != ':') {
                return fail("expected ':' after object key");
            }
            ++pos_;
            JsonValue val;
            if (!parseValue(val, depth)) {
                return false;
            }
            out.object.emplace_back(std::move(key), std::move(val));
            skipWs();
            if (pos_ >= in_.size()) {
                return fail("unterminated object");
            }
            if (in_[pos_] == '}') {
                ++pos_;
                return true;
            }
            if (in_[pos_] != ',') {
                return fail("expected ',' or '}' in object");
            }
            ++pos_;
        }
    }
};

}  // namespace

const JsonValue* JsonValue::find(std::string_view key) const {
    if (kind != Kind::Object) {
        return nullptr;
    }
    for (auto it = object.rbegin(); it != object.rend(); ++it) {
        if (it->first == key) {
            return &it->second;
        }
    }
    return nullptr;
}

bool JsonValue::asInt(int& out) const {
    if (kind != Kind::Number || text.empty()) {
        return false;
    }
    if (text.find('.') != std::string::npos || text.find('e') != std::string::npos ||
        text.find('E') != std::string::npos) {
        return false;
    }
    errno = 0;
    char* end = nullptr;
    const long long val = std::strtoll(text.c_str(), &end, 10);
    if (errno == ERANGE || end != text.c_str() + text.size()) {
        return false;
    }
    if (val < INT_MIN || val > INT_MAX) {
        return false;
    }
    out = static_cast<int>(val);
    return true;
}

bool parseJson(std::string_view in, JsonValue& out, std::string& error) {
    Parser p(in);
    return p.parseRoot(out, error);
}

std::string encodeJsonString(std::string_view s) {
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    for (unsigned char uc : s) {
        switch (uc) {
            case '"': out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            case '\b': out.append("\\b"); break;
            case '\f': out.append("\\f"); break;
            case '\n': out.append("\\n"); break;
            case '\r': out.append("\\r"); break;
            case '\t': out.append("\\t"); break;
            default:
                if (uc < 0x20u) {
                    out.append("\\u00");
                    out.push_back(kHex[(uc >> 4) & 0x0Fu]);
                    out.push_back(kHex[uc & 0x0Fu]);
                } else {
                    out.push_back(static_cast<char>(uc));
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

std::string encodeJsonStringArray(const std::vector<std::string>& items) {
    std::string out = "[";
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i > 0) {
            out.push_back(',');
        }
        out.append(encodeJsonString(items[i]));
    }
    out.push_back(']');
    return out;
}

}  // namespace nexus::nova
