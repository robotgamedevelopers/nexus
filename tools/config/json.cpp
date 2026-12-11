#include "json.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace nexus::config {
namespace {

bool ascii_iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        const unsigned char ca = static_cast<unsigned char>(a[i]);
        const unsigned char cb = static_cast<unsigned char>(b[i]);
        if (std::tolower(ca) != std::tolower(cb)) return false;
    }
    return true;
}

void append_utf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7FU) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFU) {
        out.push_back(static_cast<char>(0xC0U | (cp >> 6)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else if (cp <= 0xFFFFU) {
        out.push_back(static_cast<char>(0xE0U | (cp >> 12)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 6) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else if (cp <= 0x10FFFFU) {
        out.push_back(static_cast<char>(0xF0U | (cp >> 18)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 12) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 6) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    }
}

class Parser {
public:
    explicit Parser(std::string_view in) : in_(in) {}

    bool parse(Json& out, std::string& error) {
        skip_ws();
        if (!parse_value(out, 0, error)) return false;
        skip_ws();
        if (pos_ != in_.size()) {
            error = "unexpected trailing characters";
            return false;
        }
        return true;
    }

private:
    std::string_view in_;
    size_t pos_ = 0;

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

    bool parse_hex4(uint32_t& out) {
        if (pos_ + 4 > in_.size()) return false;
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = in_[pos_++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(c - 'A' + 10);
            else return false;
        }
        out = v;
        return true;
    }

    bool parse_string(std::string& out, std::string& error) {
        if (pos_ >= in_.size() || in_[pos_] != '"') {
            error = "expected '\"'";
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < in_.size()) {
            const unsigned char c = static_cast<unsigned char>(in_[pos_++]);
            if (c == '"') return true;
            if (c < 0x20U) {
                error = "unescaped control character in string";
                return false;
            }
            if (c != '\\') {
                out.push_back(static_cast<char>(c));
                continue;
            }
            if (pos_ >= in_.size()) {
                error = "unterminated escape sequence";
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
                    uint32_t cp = 0;
                    if (!parse_hex4(cp)) {
                        error = "invalid unicode escape";
                        return false;
                    }
                    if (cp >= 0xD800U && cp <= 0xDBFFU) {
                        if (pos_ + 2 <= in_.size() && in_[pos_] == '\\' && in_[pos_ + 1] == 'u') {
                            const size_t saved = pos_;
                            pos_ += 2;
                            uint32_t low = 0;
                            if (parse_hex4(low) && low >= 0xDC00U && low <= 0xDFFFU) {
                                cp = 0x10000U + (((cp - 0xD800U) << 10) | (low - 0xDC00U));
                            } else {
                                pos_ = saved;
                                cp = 0xFFFDU;
                            }
                        } else {
                            cp = 0xFFFDU;
                        }
                    } else if (cp >= 0xDC00U && cp <= 0xDFFFU) {
                        cp = 0xFFFDU;
                    }
                    append_utf8(out, cp);
                    break;
                }
                default:
                    error = "invalid escape sequence";
                    return false;
            }
        }
        error = "unterminated string";
        return false;
    }

    bool parse_number(Json& out, std::string& error) {
        const size_t start = pos_;
        if (in_[pos_] == '-') ++pos_;
        if (pos_ >= in_.size()) {
            error = "invalid number";
            return false;
        }
        if (in_[pos_] == '0') {
            ++pos_;
            if (pos_ < in_.size() && in_[pos_] >= '0' && in_[pos_] <= '9') {
                error = "leading zero in number";
                return false;
            }
        } else if (in_[pos_] >= '1' && in_[pos_] <= '9') {
            while (pos_ < in_.size() && in_[pos_] >= '0' && in_[pos_] <= '9') ++pos_;
        } else {
            error = "invalid number";
            return false;
        }
        bool is_float = false;
        if (pos_ < in_.size() && in_[pos_] == '.') {
            is_float = true;
            ++pos_;
            if (pos_ >= in_.size() || in_[pos_] < '0' || in_[pos_] > '9') {
                error = "invalid fraction in number";
                return false;
            }
            while (pos_ < in_.size() && in_[pos_] >= '0' && in_[pos_] <= '9') ++pos_;
        }
        if (pos_ < in_.size() && (in_[pos_] == 'e' || in_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < in_.size() && (in_[pos_] == '+' || in_[pos_] == '-')) ++pos_;
            if (pos_ >= in_.size() || in_[pos_] < '0' || in_[pos_] > '9') {
                error = "invalid exponent in number";
                return false;
            }
            while (pos_ < in_.size() && in_[pos_] >= '0' && in_[pos_] <= '9') ++pos_;
        }
        const std::string_view tok = in_.substr(start, pos_ - start);
        if (!is_float) {
            int64_t v = 0;
            const auto res = std::from_chars(tok.data(), tok.data() + tok.size(), v);
            if (res.ec == std::errc() && res.ptr == tok.data() + tok.size()) {
                out = Json::make_int(v);
                return true;
            }
        }
        std::string tmp(tok);
        char* endp = nullptr;
        const double dv = std::strtod(tmp.c_str(), &endp);
        if (endp != tmp.c_str() + tmp.size() || !std::isfinite(dv)) {
            error = "number out of range";
            return false;
        }
        out = Json::make_double(dv);
        return true;
    }

    bool parse_value(Json& out, int depth, std::string& error) {
        if (depth > 512) {
            error = "JSON nesting too deep";
            return false;
        }
        if (pos_ >= in_.size()) {
            error = "unexpected end of JSON";
            return false;
        }
        const char c = in_[pos_];
        if (c == '"') {
            std::string s;
            if (!parse_string(s, error)) return false;
            out = Json::make_string(std::move(s));
            return true;
        }
        if (c == '{') {
            ++pos_;
            skip_ws();
            std::vector<std::pair<std::string, Json>> fields;
            if (pos_ < in_.size() && in_[pos_] == '}') {
                ++pos_;
                out = Json::make_object(std::move(fields));
                return true;
            }
            while (true) {
                skip_ws();
                std::string key;
                if (!parse_string(key, error)) return false;
                skip_ws();
                if (pos_ >= in_.size() || in_[pos_] != ':') {
                    error = "expected ':'";
                    return false;
                }
                ++pos_;
                skip_ws();
                Json val;
                if (!parse_value(val, depth + 1, error)) return false;
                bool replaced = false;
                for (auto& kv : fields) {
                    if (kv.first == key) {
                        kv.second = std::move(val);
                        replaced = true;
                        break;
                    }
                }
                if (!replaced) fields.emplace_back(std::move(key), std::move(val));
                skip_ws();
                if (pos_ >= in_.size()) {
                    error = "unterminated object";
                    return false;
                }
                if (in_[pos_] == '}') {
                    ++pos_;
                    out = Json::make_object(std::move(fields));
                    return true;
                }
                if (in_[pos_] != ',') {
                    error = "expected ',' or '}'";
                    return false;
                }
                ++pos_;
            }
        }
        if (c == '[') {
            ++pos_;
            skip_ws();
            std::vector<Json> elems;
            if (pos_ < in_.size() && in_[pos_] == ']') {
                ++pos_;
                out = Json::make_array(std::move(elems));
                return true;
            }
            while (true) {
                skip_ws();
                Json elem;
                if (!parse_value(elem, depth + 1, error)) return false;
                elems.push_back(std::move(elem));
                skip_ws();
                if (pos_ >= in_.size()) {
                    error = "unterminated array";
                    return false;
                }
                if (in_[pos_] == ']') {
                    ++pos_;
                    out = Json::make_array(std::move(elems));
                    return true;
                }
                if (in_[pos_] != ',') {
                    error = "expected ',' or ']'";
                    return false;
                }
                ++pos_;
            }
        }
        if (in_.substr(pos_, 4) == "true") {
            pos_ += 4;
            out = Json::make_bool(true);
            return true;
        }
        if (in_.substr(pos_, 5) == "false") {
            pos_ += 5;
            out = Json::make_bool(false);
            return true;
        }
        if (in_.substr(pos_, 4) == "null") {
            pos_ += 4;
            out = Json::make_null();
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parse_number(out, error);
        }
        error = "unexpected token in JSON";
        return false;
    }
};

void dump_impl(const Json& v, bool sort_keys, bool escape_odd, int indent, std::string& out) {
    switch (v.kind) {
        case JsonKind::Null:
            out += "null";
            return;
        case JsonKind::Bool:
            out += (v.boolean ? "true" : "false");
            return;
        case JsonKind::Int: {
            char buf[32];
            const auto res = std::to_chars(buf, buf + sizeof(buf), v.int_val);
            out.append(buf, res.ptr);
            return;
        }
        case JsonKind::Double: {
            char buf[64];
            if (!std::isfinite(v.double_val)) {
                out += "null";
                return;
            }
            const int n = std::snprintf(buf, sizeof(buf), "%.15g", v.double_val);
            if (n > 0) out.append(buf, static_cast<size_t>(n));
            return;
        }
        case JsonKind::String:
            out += json_quote(v.str, escape_odd);
            return;
        case JsonKind::Array: {
            if (v.arr.empty()) {
                out += "[]";
                return;
            }
            out.push_back('[');
            for (size_t i = 0; i < v.arr.size(); ++i) {
                if (i > 0) out.push_back(',');
                if (indent >= 0) {
                    out.push_back('\n');
                    out.append(static_cast<size_t>((indent + 1) * 2), ' ');
                }
                dump_impl(v.arr[i], sort_keys, escape_odd, indent >= 0 ? indent + 1 : -1, out);
            }
            if (indent >= 0) {
                out.push_back('\n');
                out.append(static_cast<size_t>(indent * 2), ' ');
            }
            out.push_back(']');
            return;
        }
        case JsonKind::Object: {
            if (v.obj.empty()) {
                out += "{}";
                return;
            }
            std::vector<size_t> order(v.obj.size());
            for (size_t i = 0; i < order.size(); ++i) order[i] = i;
            if (sort_keys) {
                std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
                    return v.obj[a].first < v.obj[b].first;
                });
            }
            out.push_back('{');
            for (size_t idx = 0; idx < order.size(); ++idx) {
                if (idx > 0) out.push_back(',');
                if (indent >= 0) {
                    out.push_back('\n');
                    out.append(static_cast<size_t>((indent + 1) * 2), ' ');
                }
                const auto& kv = v.obj[order[idx]];
                out += json_quote(kv.first, escape_odd);
                out.push_back(':');
                if (indent >= 0) out.push_back(' ');
                dump_impl(kv.second, sort_keys, escape_odd, indent >= 0 ? indent + 1 : -1, out);
            }
            if (indent >= 0) {
                out.push_back('\n');
                out.append(static_cast<size_t>(indent * 2), ' ');
            }
            out.push_back('}');
            return;
        }
    }
}

}  // namespace

const Json* Json::find(std::string_view key) const {
    if (kind != JsonKind::Object) return nullptr;
    for (const auto& kv : obj) {
        if (kv.first == key) return &kv.second;
    }
    return nullptr;
}

const Json* Json::find_ci(std::string_view key) const {
    if (kind != JsonKind::Object) return nullptr;
    if (const Json* exact = find(key)) return exact;
    for (const auto& kv : obj) {
        if (ascii_iequals(kv.first, key)) return &kv.second;
    }
    return nullptr;
}

bool json_parse(std::string_view in, Json& out, std::string& error) {
    Parser p(in);
    return p.parse(out, error);
}

bool json_valid(std::string_view in) {
    Json out;
    std::string err;
    return json_parse(in, out, err);
}

std::string escape_odd_runes(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const unsigned char b0 = static_cast<unsigned char>(s[i]);
        if (b0 == 0xE2U && i + 2 < s.size()) {
            const unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
            const unsigned char b2 = static_cast<unsigned char>(s[i + 2]);
            if (b1 == 0x80U && b2 >= 0xA8U && b2 <= 0xAEU) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u20%02x", static_cast<unsigned>(b2));
                out += buf;
                i += 3;
                continue;
            }
            if (b1 == 0x81U && b2 >= 0xA6U && b2 <= 0xA9U) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u20%02x", static_cast<unsigned>(b2 - 0x40U));
                out += buf;
                i += 3;
                continue;
            }
        }
        out.push_back(s[i]);
        ++i;
    }
    return out;
}

std::string json_quote(std::string_view s, bool odd_runes) {
    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    for (size_t i = 0; i < s.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (odd_runes && c == 0xE2U && i + 2 < s.size()) {
            const unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
            const unsigned char b2 = static_cast<unsigned char>(s[i + 2]);
            if (b1 == 0x80U && b2 >= 0xA8U && b2 <= 0xAEU) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u20%02x", static_cast<unsigned>(b2));
                out += buf;
                i += 2;
                continue;
            }
            if (b1 == 0x81U && b2 >= 0xA6U && b2 <= 0xA9U) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u20%02x", static_cast<unsigned>(b2 - 0x40U));
                out += buf;
                i += 2;
                continue;
            }
        }
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20U) {
                    out += "\\u00";
                    out.push_back(hex[(c >> 4) & 0xfU]);
                    out.push_back(hex[c & 0xfU]);
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

std::string json_dump(const Json& v, bool sort_keys, bool escape_odd) {
    std::string out;
    dump_impl(v, sort_keys, escape_odd, -1, out);
    return out;
}

std::string json_dump_indent(const Json& v, bool sort_keys) {
    std::string out;
    dump_impl(v, sort_keys, false, 0, out);
    return out;
}

std::string json_marshal_string_array(const std::vector<std::string>& a) {
    Json j = Json::make_array();
    j.arr.reserve(a.size());
    for (const auto& s : a) j.arr.push_back(Json::make_string(s));
    return json_dump(j, true, false);
}

std::string json_marshal_string_map(const std::map<std::string, std::string>& m) {
    Json j = Json::make_object();
    j.obj.reserve(m.size());
    for (const auto& kv : m) j.obj.emplace_back(kv.first, Json::make_string(kv.second));
    return json_dump(j, false, false);  // std::map is already sorted
}

std::string json_marshal_opt_string_map(bool present, const std::map<std::string, std::string>& m) {
    if (!present) return "null";
    return json_marshal_string_map(m);
}

}  // namespace nexus::config
