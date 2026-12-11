// nexus application, layer A7: bounded RFC 8259 JSON parser and serializer.
#include "app/broker/json.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <set>

namespace nexus::app::broker {
namespace {

constexpr int kMaxJsonDepth = 64;

template <class Str>
void append_utf8(Str& dst, std::uint32_t cp) {
    if (cp <= 0x7Fu) {
        dst.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        dst.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        dst.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        dst.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        dst.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        dst.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        dst.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        dst.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        dst.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        dst.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

class Parser {
public:
    Parser(std::string_view s, bool reject_dups, std::initializer_list<JsonSecretField> secret_fields = {})
        : s_(s), reject_dups_(reject_dups), secret_fields_(secret_fields) {}

    bool parse(JsonValue& out, std::string& why) {
        skip_ws();
        if (!parse_value(out, 0)) {
            why = err_.empty() ? ("invalid JSON at byte " + std::to_string(pos_)) : err_;
            return false;
        }
        skip_ws();
        if (pos_ != s_.size()) { why = "trailing characters after JSON at byte " + std::to_string(pos_); return false; }
        return true;
    }

private:
    void skip_ws() {
        while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n')) ++pos_;
    }

    bool fail(std::string msg) {
        if (err_.empty()) err_ = std::move(msg) + " at byte " + std::to_string(pos_);
        return false;
    }

    bool parse_hex4(std::uint32_t& out) {
        if (pos_ + 4 > s_.size()) return fail("truncated unicode escape");
        std::uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = s_[pos_ + static_cast<std::size_t>(i)];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<std::uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<std::uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<std::uint32_t>(c - 'A' + 10);
            else return fail("invalid hex digit in unicode escape");
        }
        pos_ += 4;
        out = v;
        return true;
    }

    template <class Str>
    bool parse_string_raw(Str& out) {
        if (pos_ >= s_.size() || s_[pos_] != '"') return fail("expected string");
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            const unsigned char uc = static_cast<unsigned char>(s_[pos_++]);
            if (uc == '"') return true;
            if (uc < 0x20u) return fail("unescaped control character in string");
            if (uc != '\\') { out.push_back(static_cast<char>(uc)); continue; }
            if (pos_ >= s_.size()) return fail("unterminated string escape");
            switch (s_[pos_++]) {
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
                    if (!parse_hex4(cp)) return false;
                    if (cp >= 0xD800u && cp <= 0xDBFFu) {
                        if (pos_ + 2 > s_.size() || s_[pos_] != '\\' || s_[pos_ + 1] != 'u') return fail("unpaired high surrogate");
                        pos_ += 2;
                        std::uint32_t lo = 0;
                        if (!parse_hex4(lo) || lo < 0xDC00u || lo > 0xDFFFu) return fail("invalid low surrogate");
                        cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                    } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                        return fail("unexpected low surrogate");
                    }
                    append_utf8(out, cp);
                    break;
                }
                default: return fail("invalid string escape");
            }
        }
        return fail("unterminated JSON string");
    }

    bool parse_number(JsonValue& out) {
        const std::size_t start = pos_;
        if (s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size()) return fail("truncated number");
        if (s_[pos_] == '0') ++pos_;
        else if (s_[pos_] >= '1' && s_[pos_] <= '9') { while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_; }
        else return fail("invalid number");
        bool is_float = false;
        if (pos_ < s_.size() && s_[pos_] == '.') {
            is_float = true;
            ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') return fail("invalid fraction in number");
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') return fail("invalid exponent in number");
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        const std::string token(s_.substr(start, pos_ - start));
        if (!is_float) {
            char* end = nullptr;
            errno = 0;
            const long long iv = std::strtoll(token.c_str(), &end, 10);
            if (errno == 0 && end == token.c_str() + token.size()) { out = JsonValue::make_int(static_cast<std::int64_t>(iv)); return true; }
        }
        char* end = nullptr;
        errno = 0;
        const double dv = std::strtod(token.c_str(), &end);
        if (errno != 0 || end != token.c_str() + token.size() || !std::isfinite(dv)) return fail("number out of range");
        out = JsonValue::make_double(dv);
        return true;
    }

    bool parse_value(JsonValue& out, int depth) {
        if (depth > kMaxJsonDepth) return fail("JSON exceeds max nesting depth");
        skip_ws();
        if (pos_ >= s_.size()) return fail("unexpected end of JSON");
        const char c = s_[pos_];
        if (c == '"') {
            std::string str;
            if (!parse_string_raw(str)) return false;
            out = JsonValue::make_string(std::move(str));
            return true;
        }
        if (c == '{') {
            ++pos_;
            skip_ws();
            out = JsonValue::make_object();
            if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; return true; }
            std::set<std::string> seen;
            while (true) {
                skip_ws();
                std::string k;
                if (!parse_string_raw(k)) return false;
                if (reject_dups_ && !seen.insert(k).second) return fail("duplicate object key \"" + k + "\"");
                skip_ws();
                if (pos_ >= s_.size() || s_[pos_] != ':') return fail("expected ':'");
                ++pos_;
                if (SecretString* secret_out = secret_target(k)) {
                    skip_ws();
                    if (pos_ < s_.size() && s_[pos_] == '"') {
                        if (!parse_string_raw(*secret_out)) return false;
                        skip_ws();
                        if (pos_ >= s_.size()) return fail("unterminated object");
                        if (s_[pos_] == '}') { ++pos_; return true; }
                        if (s_[pos_] != ',') return fail("expected ',' or '}' in object");
                        ++pos_;
                        continue;
                    }
                }
                JsonValue v;
                if (!parse_value(v, depth + 1)) return false;
                out.object_val.emplace_back(std::move(k), std::move(v));
                skip_ws();
                if (pos_ >= s_.size()) return fail("unterminated object");
                if (s_[pos_] == '}') { ++pos_; return true; }
                if (s_[pos_] != ',') return fail("expected ',' or '}' in object");
                ++pos_;
            }
        }
        if (c == '[') {
            ++pos_;
            skip_ws();
            out = JsonValue::make_array();
            if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; return true; }
            while (true) {
                JsonValue elem;
                if (!parse_value(elem, depth + 1)) return false;
                out.array_val.push_back(std::move(elem));
                skip_ws();
                if (pos_ >= s_.size()) return fail("unterminated array");
                if (s_[pos_] == ']') { ++pos_; return true; }
                if (s_[pos_] != ',') return fail("expected ',' or ']' in array");
                ++pos_;
            }
        }
        if (c == 't' && s_.substr(pos_, 4) == "true") { pos_ += 4; out = JsonValue::make_bool(true); return true; }
        if (c == 'f' && s_.substr(pos_, 5) == "false") { pos_ += 5; out = JsonValue::make_bool(false); return true; }
        if (c == 'n' && s_.substr(pos_, 4) == "null") { pos_ += 4; out = JsonValue::make_null(); return true; }
        if (c == '-' || (c >= '0' && c <= '9')) return parse_number(out);
        return fail("unexpected character in JSON");
    }

    SecretString* secret_target(std::string_view key) const {
        SecretString* hit = nullptr;
        for (const JsonSecretField& f : secret_fields_) if (f.out != nullptr && f.key == key) hit = f.out;
        return hit;
    }

    std::string_view s_;
    bool reject_dups_ = false;
    std::initializer_list<JsonSecretField> secret_fields_;
    std::size_t pos_ = 0;
    std::string err_;
};

template <class Str>
void append_escaped(Str& dst, std::string_view s) {
    dst.push_back('"');
    for (const unsigned char uc : s) {
        switch (uc) {
            case '"': dst += "\\\""; break;
            case '\\': dst += "\\\\"; break;
            case '\b': dst += "\\b"; break;
            case '\f': dst += "\\f"; break;
            case '\n': dst += "\\n"; break;
            case '\r': dst += "\\r"; break;
            case '\t': dst += "\\t"; break;
            default:
                if (uc < 0x20u) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(uc));
                    dst += buf;
                } else {
                    dst.push_back(static_cast<char>(uc));
                }
                break;
        }
    }
    dst.push_back('"');
}

void serialize_value(std::string& dst, const JsonValue& v) {
    switch (v.kind) {
        case JsonKind::null_v: dst += "null"; break;
        case JsonKind::bool_v: dst += (v.bool_val ? "true" : "false"); break;
        case JsonKind::int_v: dst += std::to_string(v.int_val); break;
        case JsonKind::double_v: { char buf[64]; std::snprintf(buf, sizeof buf, "%.17g", v.double_val); dst += buf; break; }
        case JsonKind::string_v: append_escaped(dst, v.string_val); break;
        case JsonKind::array_v:
            dst.push_back('[');
            for (std::size_t i = 0; i < v.array_val.size(); ++i) { if (i > 0) dst.push_back(','); serialize_value(dst, v.array_val[i]); }
            dst.push_back(']');
            break;
        case JsonKind::object_v:
            dst.push_back('{');
            for (std::size_t i = 0; i < v.object_val.size(); ++i) {
                if (i > 0) dst.push_back(',');
                append_escaped(dst, v.object_val[i].first);
                dst.push_back(':');
                serialize_value(dst, v.object_val[i].second);
            }
            dst.push_back('}');
            break;
    }
}

}  // namespace

JsonValue JsonValue::make_null() { return JsonValue{}; }
JsonValue JsonValue::make_bool(bool v) { JsonValue x; x.kind = JsonKind::bool_v; x.bool_val = v; return x; }
JsonValue JsonValue::make_int(std::int64_t v) { JsonValue x; x.kind = JsonKind::int_v; x.int_val = v; return x; }
JsonValue JsonValue::make_double(double v) { JsonValue x; x.kind = JsonKind::double_v; x.double_val = v; return x; }
JsonValue JsonValue::make_string(std::string v) { JsonValue x; x.kind = JsonKind::string_v; x.string_val = std::move(v); return x; }
JsonValue JsonValue::make_array() { JsonValue x; x.kind = JsonKind::array_v; return x; }
JsonValue JsonValue::make_object() { JsonValue x; x.kind = JsonKind::object_v; return x; }

const JsonValue* JsonValue::find(std::string_view key) const {
    if (kind != JsonKind::object_v) return nullptr;
    for (auto it = object_val.rbegin(); it != object_val.rend(); ++it) if (it->first == key) return &it->second;
    return nullptr;
}

JsonValue* JsonValue::mutable_find(std::string_view key) {
    if (kind != JsonKind::object_v) return nullptr;
    for (auto it = object_val.rbegin(); it != object_val.rend(); ++it) if (it->first == key) return &it->second;
    return nullptr;
}

void JsonValue::set(std::string key, JsonValue value) {
    if (kind != JsonKind::object_v) *this = make_object();
    if (JsonValue* existing = mutable_find(key)) { *existing = std::move(value); return; }
    object_val.emplace_back(std::move(key), std::move(value));
}

bool JsonValue::get_string(std::string_view key, std::string& out) const {
    const JsonValue* v = find(key);
    if (v == nullptr || v->kind != JsonKind::string_v) return false;
    out = v->string_val;
    return true;
}

bool JsonValue::get_int(std::string_view key, std::int64_t& out) const {
    const JsonValue* v = find(key);
    if (v == nullptr || v->kind != JsonKind::int_v) return false;
    out = v->int_val;
    return true;
}

bool JsonValue::get_bool(std::string_view key, bool& out) const {
    const JsonValue* v = find(key);
    if (v == nullptr || v->kind != JsonKind::bool_v) return false;
    out = v->bool_val;
    return true;
}

double JsonValue::as_double() const {
    return kind == JsonKind::int_v ? static_cast<double>(int_val) : (kind == JsonKind::double_v ? double_val : 0.0);
}

bool parse_json(std::string_view text, JsonValue& out, std::string& why, bool reject_duplicate_keys, std::size_t max_bytes) {
    out = JsonValue::make_null();
    why.clear();
    if (text.size() > max_bytes) { why = "JSON exceeds limit of " + std::to_string(max_bytes) + " bytes"; return false; }
    return Parser(text, reject_duplicate_keys).parse(out, why);
}

bool parse_json_secret_fields(std::string_view text, JsonValue& out, std::string& why,
                              std::initializer_list<JsonSecretField> secret_fields, std::size_t max_bytes) {
    out = JsonValue::make_null();
    why.clear();
    if (text.size() > max_bytes) { why = "JSON exceeds limit of " + std::to_string(max_bytes) + " bytes"; return false; }
    return Parser(text, false, secret_fields).parse(out, why);
}

void json_append_escaped(SecretString& dst, std::string_view s) { append_escaped(dst, s); }

std::string dump_json(const JsonValue& value) {
    std::string out;
    serialize_value(out, value);
    return out;
}

}  // namespace nexus::app::broker
