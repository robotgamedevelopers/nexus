#include "json_value.h"

#include <charconv>
#include <cmath>
#include <system_error>

namespace nexus::schemacheck {
namespace {

constexpr int kMaxJsonDepth = 10000;

bool isOverflowMagnitude(std::string_view lit) {
    std::size_t k = 0;
    if (k < lit.size() && lit[k] == '-') ++k;
    long long lead_exp = 0;
    bool found_nonzero = false;
    bool seen_dot = false;
    long long frac_zeros = 0;
    while (k < lit.size() && lit[k] != 'e' && lit[k] != 'E') {
        const char ch = lit[k++];
        if (ch == '.') {
            seen_dot = true;
            continue;
        }
        if (!found_nonzero) {
            if (ch == '0') {
                if (seen_dot) ++frac_zeros;
            } else {
                found_nonzero = true;
                if (seen_dot) lead_exp = -(frac_zeros + 1);
            }
        } else if (!seen_dot) {
            if (lead_exp < 1000000) ++lead_exp;
        }
    }
    if (!found_nonzero) return false;
    long long exp_val = 0;
    if (k < lit.size() && (lit[k] == 'e' || lit[k] == 'E')) {
        ++k;
        bool neg = false;
        if (k < lit.size() && (lit[k] == '+' || lit[k] == '-')) {
            neg = (lit[k] == '-');
            ++k;
        }
        while (k < lit.size() && lit[k] >= '0' && lit[k] <= '9') {
            if (exp_val < 100000000) exp_val = exp_val * 10 + (lit[k] - '0');
            ++k;
        }
        if (neg) exp_val = -exp_val;
    }
    return (lead_exp + exp_val) >= 0;
}

struct Container {
    Json node;
    std::size_t start = 0;
    bool is_object = false;
    std::string key;
};

struct Parser {
    std::string_view s;
    std::size_t i = 0;
    std::string error;

    bool fail(std::string message) {
        if (error.empty()) error = std::move(message);
        return false;
    }

    void skip() {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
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
        bool overflow = false;
        if (res.ptr != e) return fail("bad number");
        if (res.ec == std::errc::result_out_of_range) {
            if (isOverflowMagnitude(literal)) {
                overflow = true;
                n = 0;
            } else {
                n = (!literal.empty() && literal[0] == '-') ? -0.0 : 0.0;
            }
        } else if (res.ec != std::errc{} || !std::isfinite(n)) {
            return fail("bad number");
        }
        out = Json{};
        out.kind = JsonKind::Number;
        out.number_overflow = overflow;
        out.number = n;
        out.text = literal;
        return true;
    }

    bool readObjectKey(Container& obj) {
        skip();
        if (i >= s.size() || s[i] != '"') return fail("object key is not a string");
        Json key;
        if (!string(key)) return false;
        skip();
        if (i >= s.size() || s[i] != ':') return fail("expected colon");
        ++i;
        obj.key = std::move(key.text);
        return true;
    }

    static void attach(Container& parent, Json&& val) {
        if (!parent.is_object) {
            parent.node.array.push_back(std::move(val));
            return;
        }
        for (auto& entry : parent.node.object) {
            if (entry.first == parent.key) {
                entry.second = std::move(val);
                parent.key.clear();
                return;
            }
        }
        parent.node.object.push_back(JsonMember{std::move(parent.key), std::move(val)});
        parent.key.clear();
    }

    bool parse(Json& out) {
        std::vector<Container> stack;
        while (true) {
            // Parse the next value (either root or inside stack.back()).
            Json completed;
            while (true) {
                skip();
                if (i >= s.size()) return fail("unexpected end");
                const std::size_t start = i;
                const char c = s[i];
                if (c == '[' || c == '{') {
                    if (stack.size() + 1 > static_cast<std::size_t>(kMaxJsonDepth)) {
                        return fail("json nests too deeply");
                    }
                    Container frame;
                    frame.start = start;
                    frame.is_object = (c == '{');
                    frame.node.kind = frame.is_object ? JsonKind::Object : JsonKind::Array;
                    ++i;
                    skip();
                    if (!frame.is_object && i < s.size() && s[i] == ']') {
                        ++i;
                        frame.node.raw.assign(s.data() + start, i - start);
                        completed = std::move(frame.node);
                        break;
                    }
                    if (frame.is_object && i < s.size() && s[i] == '}') {
                        ++i;
                        frame.node.raw.assign(s.data() + start, i - start);
                        completed = std::move(frame.node);
                        break;
                    }
                    if (frame.is_object && !readObjectKey(frame)) return false;
                    stack.push_back(std::move(frame));
                    continue;
                }
                if (c == 'n') {
                    if (!literal("null", JsonKind::Null, completed)) return false;
                } else if (c == 't') {
                    if (!literal("true", JsonKind::Bool, completed)) return false;
                } else if (c == 'f') {
                    if (!literal("false", JsonKind::Bool, completed)) return false;
                } else if (c == '"') {
                    if (!string(completed)) return false;
                } else if (c == '-' || (c >= '0' && c <= '9')) {
                    if (!number(completed)) return false;
                } else {
                    return fail(std::string("invalid character at ") + std::to_string(i));
                }
                completed.raw.assign(s.data() + start, i - start);
                break;
            }

            // Attach completed value and close any finished containers.
            while (true) {
                if (stack.empty()) {
                    out = std::move(completed);
                    return true;
                }
                attach(stack.back(), std::move(completed));
                skip();
                Container& top = stack.back();
                if (i >= s.size()) return fail(top.is_object ? "unterminated object" : "unterminated array");
                if (!top.is_object) {
                    if (s[i] == ',') {
                        ++i;
                        break;
                    }
                    if (s[i] == ']') {
                        ++i;
                        top.node.raw.assign(s.data() + top.start, i - top.start);
                        completed = std::move(top.node);
                        stack.pop_back();
                        continue;
                    }
                    return fail("bad array");
                }
                if (s[i] == ',') {
                    ++i;
                    if (!readObjectKey(top)) return false;
                    break;
                }
                if (s[i] == '}') {
                    ++i;
                    top.node.raw.assign(s.data() + top.start, i - top.start);
                    completed = std::move(top.node);
                    stack.pop_back();
                    continue;
                }
                return fail("bad object");
            }
        }
    }
};

}  // namespace

Json::Json() = default;

Json::~Json() {
    if (array.empty() && object.empty()) return;
    std::vector<Json> stack;
    auto drain = [&](Json& node) {
        for (auto& el : node.array) {
            if (!el.array.empty() || !el.object.empty()) stack.push_back(std::move(el));
        }
        node.array.clear();
        for (auto& kv : node.object) {
            if (!kv.second.array.empty() || !kv.second.object.empty()) stack.push_back(std::move(kv.second));
        }
        node.object.clear();
    };
    drain(*this);
    while (!stack.empty()) {
        Json cur = std::move(stack.back());
        stack.pop_back();
        drain(cur);
    }
}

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
