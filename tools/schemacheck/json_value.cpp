#include "json_value.h"

#include <charconv>
#include <cmath>
#include <system_error>

namespace nexus::schemacheck {
namespace {

struct Parser {
    std::string_view s;
    std::size_t i = 0;
    int depth = 0;
    std::string error;

    bool fail(std::string message) {
        if (error.empty()) error = std::move(message);
        return false;
    }

    void skip() {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
    }

    bool parse(Json& out) {
        skip();
        const std::size_t start = i;
        if (!value(out)) return false;
        out.raw.assign(s.data() + start, i - start);
        return true;
    }

    bool value(Json& out) {
        skip();
        if (i >= s.size()) return fail("unexpected end");
        const char c = s[i];
        if (c == 'n') return literal("null", JsonKind::Null, out);
        if (c == 't') return literal("true", JsonKind::Bool, out);
        if (c == 'f') return literal("false", JsonKind::Bool, out);
        if (c == '"') return string(out);
        if (c == '[') return array(out);
        if (c == '{') return object(out);
        if (c == '-' || (c >= '0' && c <= '9')) return number(out);
        return fail(std::string("invalid character at ") + std::to_string(i));
    }

    bool literal(std::string_view word, JsonKind kind, Json& out) {
        if (s.substr(i, word.size()) != word) return fail("invalid literal");
        i += word.size();
        out = Json{};
        out.kind = kind;
        if (word == "true") out.boolean = true;
        if (word == "false") out.boolean = false;
        return true;
    }

    bool hex4(unsigned& cp) {
        cp = 0;
        for (int n = 0; n < 4; ++n) {
            if (i >= s.size()) return fail("bad unicode escape");
            const char c = s[i++];
            cp <<= 4;
            if (c >= '0' && c <= '9') cp += static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f') cp += static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') cp += static_cast<unsigned>(c - 'A' + 10);
            else return fail("bad unicode escape");
        }
        return true;
    }

    void appendUtf8(std::string& text, unsigned cp) {
        if (cp <= 0x7f) {
            text.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7ff) {
            text.push_back(static_cast<char>(0xc0 | (cp >> 6)));
            text.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
        } else if (cp <= 0xffff) {
            text.push_back(static_cast<char>(0xe0 | (cp >> 12)));
            text.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
            text.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
        } else {
            text.push_back(static_cast<char>(0xf0 | (cp >> 18)));
            text.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3f)));
            text.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
            text.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
        }
    }

    bool string(Json& out) {
        ++i;  // quote
        std::string text;
        while (i < s.size()) {
            const unsigned char c = static_cast<unsigned char>(s[i++]);
            if (c == '"') {
                out = Json{};
                out.kind = JsonKind::String;
                out.text = std::move(text);
                return true;
            }
            if (c == '\\') {
                if (i >= s.size()) return fail("bad string escape");
                const char e = s[i++];
                switch (e) {
                    case '"':
                    case '\\':
                    case '/': text.push_back(e); break;
                    case 'b': text.push_back('\b'); break;
                    case 'f': text.push_back('\f'); break;
                    case 'n': text.push_back('\n'); break;
                    case 'r': text.push_back('\r'); break;
                    case 't': text.push_back('\t'); break;
                    case 'u': {
                        unsigned cp = 0;
                        if (!hex4(cp)) return false;
                        if (cp >= 0xD800 && cp <= 0xDBFF) {
                            if (i + 1 >= s.size() || s[i] != '\\' || s[i + 1] != 'u') return fail("lone surrogate");
                            i += 2;
                            unsigned low = 0;
                            if (!hex4(low)) return false;
                            if (low < 0xDC00 || low > 0xDFFF) return fail("bad surrogate pair");
                            cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                        } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                            return fail("lone surrogate");
                        }
                        appendUtf8(text, cp);
                        break;
                    }
                    default: return fail("bad string escape");
                }
                continue;
            }
            if (c < 0x20) return fail("raw control in string");
            text.push_back(static_cast<char>(c));
        }
        return fail("unterminated string");
    }

    bool number(Json& out) {
        const std::size_t start = i;
        if (s[i] == '-') ++i;
        if (i >= s.size() || s[i] < '0' || s[i] > '9') return fail("bad number");
        if (s[i] == '0') {
            ++i;
        } else {
            while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
        }
        if (i < s.size() && s[i] == '.') {
            ++i;
            if (i >= s.size() || s[i] < '0' || s[i] > '9') return fail("bad number");
            while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
        }
        if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
            ++i;
            if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
            if (i >= s.size() || s[i] < '0' || s[i] > '9') return fail("bad number");
            while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
        }
        const std::string literal(s.substr(start, i - start));
        double n = 0;
        const auto* b = literal.data();
        const auto* e = b + literal.size();
        const auto res = std::from_chars(b, e, n);
        if (res.ec != std::errc{} || res.ptr != e || !std::isfinite(n)) return fail("bad number");
        out = Json{};
        out.kind = JsonKind::Number;
        out.number = n;
        out.text = literal;
        return true;
    }

    bool array(Json& out) {
        if (++depth > 512) return fail("json nests too deeply");
        ++i;
        out = Json{};
        out.kind = JsonKind::Array;
        skip();
        if (i < s.size() && s[i] == ']') {
            ++i;
            --depth;
            return true;
        }
        while (i < s.size()) {
            Json elem;
            if (!parse(elem)) {
                --depth;
                return false;
            }
            out.array.push_back(std::move(elem));
            skip();
            if (i < s.size() && s[i] == ',') {
                ++i;
                continue;
            }
            if (i < s.size() && s[i] == ']') {
                ++i;
                --depth;
                return true;
            }
            --depth;
            return fail("bad array");
        }
        --depth;
        return fail("unterminated array");
    }

    bool object(Json& out) {
        if (++depth > 512) return fail("json nests too deeply");
        ++i;
        out = Json{};
        out.kind = JsonKind::Object;
        skip();
        if (i < s.size() && s[i] == '}') {
            ++i;
            --depth;
            return true;
        }
        while (i < s.size()) {
            skip();
            Json key;
            if (!value(key) || key.kind != JsonKind::String) {
                --depth;
                return fail("object key is not a string");
            }
            skip();
            if (i >= s.size() || s[i] != ':') {
                --depth;
                return fail("expected colon");
            }
            ++i;
            Json val;
            if (!parse(val)) {
                --depth;
                return false;
            }
            bool replaced = false;
            for (auto& entry : out.object) {
                if (entry.first == key.text) {
                    entry.second = std::move(val);
                    replaced = true;
                    break;
                }
            }
            if (!replaced) out.object.push_back(JsonMember{key.text, std::move(val)});
            skip();
            if (i < s.size() && s[i] == ',') {
                ++i;
                continue;
            }
            if (i < s.size() && s[i] == '}') {
                ++i;
                --depth;
                return true;
            }
            --depth;
            return fail("bad object");
        }
        --depth;
        return fail("unterminated object");
    }
};

}  // namespace

Json::Json() = default;
Json::~Json() = default;
Json::Json(const Json&) = default;
Json::Json(Json&&) noexcept = default;
Json& Json::operator=(const Json&) = default;
Json& Json::operator=(Json&&) noexcept = default;

const Json* Json::field(std::string_view key) const {
    const Json* found = nullptr;
    for (const auto& entry : object) {
        if (entry.first == key) found = &entry.second;
    }
    return found;
}

bool parseJson(std::string_view in, Json& out, std::string& error) {
    Parser p;
    p.s = in;
    if (!p.parse(out)) {
        error = p.error.empty() ? "invalid JSON" : p.error;
        return false;
    }
    p.skip();
    if (p.i != p.s.size()) {
        error = "trailing data";
        return false;
    }
    return true;
}

}  // namespace nexus::schemacheck
