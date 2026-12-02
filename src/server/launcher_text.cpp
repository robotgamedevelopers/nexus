// See launcher_text.h. Each rule here is Python's (CPython's json module, str methods and float repr), as
// policy/nexus_policy.py meets it; docs/launcher.md "Where the two launchers could differ" names what is approximated.
#include "server/launcher_text.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace nexus::launcher {

Json Json::string(std::string s) {
    Json j;
    j.kind = Kind::String;
    j.text = std::move(s);
    return j;
}

Json Json::integer(long long v) {
    Json j;
    j.kind = Kind::Int;
    j.text = std::to_string(v);
    return j;
}

Json Json::flag(bool v) {
    Json j;
    j.kind = Kind::Bool;
    j.boolean = v;
    return j;
}

Json Json::array(std::vector<Json> v) {
    Json j;
    j.kind = Kind::Array;
    j.items = std::move(v);
    return j;
}

Json Json::object() {
    Json j;
    j.kind = Kind::Object;
    return j;
}

bool Json::truthy() const {
    switch (kind) {
    case Kind::Null: return false;
    case Kind::Bool: return boolean;
    case Kind::Int: return text != "0";
    case Kind::Float: return number != 0.0;  // NaN is true
    case Kind::String: return !text.empty();
    case Kind::Array:
    case Kind::Object: return !items.empty();
    }
    return false;
}

const Json* Json::get(std::string_view key) const {
    if (kind != Kind::Object) return nullptr;
    for (size_t i = 0; i < keys.size(); ++i)
        if (keys[i] == key) return &items[i];
    return nullptr;
}

void Json::set(const std::string& key, Json value) {
    for (size_t i = 0; i < keys.size(); ++i) {
        if (keys[i] == key) {
            items[i] = std::move(value);
            return;
        }
    }
    keys.push_back(key);
    items.push_back(std::move(value));
}

namespace {

// A JSON number's value for comparing: an int and a float compare by value in Python (1 == 1.0, True == 1).
bool numeric(const Json& j, long double& out) {
    switch (j.kind) {
    case Json::Kind::Bool: out = j.boolean ? 1 : 0; return true;
    case Json::Kind::Int: out = std::strtold(j.text.c_str(), nullptr); return true;
    case Json::Kind::Float: out = j.number; return true;
    default: return false;
    }
}

}  // namespace

bool Json::operator==(const Json& other) const {
    long double a = 0, b = 0;
    if (numeric(*this, a) && numeric(other, b)) {
        if (kind == Kind::Int && other.kind == Kind::Int) return text == other.text;
        return a == b;
    }
    if (kind != other.kind) return false;
    switch (kind) {
    case Kind::Null: return true;
    case Kind::String: return text == other.text;
    case Kind::Array: return items == other.items;
    case Kind::Object: {
        if (keys.size() != other.keys.size()) return false;
        for (size_t i = 0; i < keys.size(); ++i) {
            const Json* o = other.get(keys[i]);
            if (o == nullptr || !(items[i] == *o)) return false;
        }
        return true;
    }
    default: return false;
    }
}

void appendUtf8(std::string& out, char32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

namespace {

// UTF-8 decoding: strict, or with surrogates (ED A0..BF xx) let through (Python's "surrogatepass").
bool decodeUtf8(std::string_view s, bool surrogates, std::vector<char32_t>* out) {
    size_t i = 0;
    while (i < s.size()) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        char32_t cp = 0;
        size_t n = 0;
        if (c < 0x80) {
            cp = c;
            n = 1;
        } else if (c >= 0xC2 && c <= 0xDF) {
            cp = c & 0x1F;
            n = 2;
        } else if (c >= 0xE0 && c <= 0xEF) {
            cp = c & 0x0F;
            n = 3;
        } else if (c >= 0xF0 && c <= 0xF4) {
            cp = c & 0x07;
            n = 4;
        } else {
            return false;
        }
        if (i + n > s.size()) return false;
        for (size_t k = 1; k < n; ++k) {
            const unsigned char d = static_cast<unsigned char>(s[i + k]);
            if ((d & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (d & 0x3F);
        }
        if ((n == 3 && cp < 0x800) || (n == 4 && (cp < 0x10000 || cp > 0x10FFFF))) return false;
        if (cp >= 0xD800 && cp <= 0xDFFF && !surrogates) return false;
        if (out != nullptr) out->push_back(cp);
        i += n;
    }
    return true;
}

}  // namespace

bool validUtf8(std::string_view bytes) { return decodeUtf8(bytes, false, nullptr); }

std::vector<char32_t> codePoints(std::string_view s) {
    std::vector<char32_t> out;
    if (!decodeUtf8(s, true, &out)) {
        // Not reached for the launcher's own strings; byte by byte rather than nothing.
        out.clear();
        for (unsigned char c : s) out.push_back(c);
    }
    return out;
}

std::string fromCodePoints(const std::vector<char32_t>& points) {
    std::string out;
    for (char32_t c : points) appendUtf8(out, c);
    return out;
}

bool isSpace(char32_t c) {
    return (c >= 0x09 && c <= 0x0D) || (c >= 0x1C && c <= 0x20) || c == 0x85 || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

std::string strip(std::string_view s) {
    const std::vector<char32_t> p = codePoints(s);
    size_t a = 0, b = p.size();
    while (a < b && isSpace(p[a])) ++a;
    while (b > a && isSpace(p[b - 1])) --b;
    return fromCodePoints(std::vector<char32_t>(p.begin() + static_cast<long>(a), p.begin() + static_cast<long>(b)));
}

std::vector<std::string> splitLines(std::string_view s) {
    const std::vector<char32_t> p = codePoints(s);
    std::vector<std::string> out;
    std::string line;
    size_t i = 0;
    bool open = false;
    while (i < p.size()) {
        const char32_t c = p[i];
        const bool end = c == '\n' || c == '\r' || c == 0x0B || c == 0x0C || c == 0x1C || c == 0x1D || c == 0x1E ||
                         c == 0x85 || c == 0x2028 || c == 0x2029;
        if (end) {
            out.push_back(line);
            line.clear();
            open = false;
            if (c == '\r' && i + 1 < p.size() && p[i + 1] == '\n') ++i;
        } else {
            appendUtf8(line, c);
            open = true;
        }
        ++i;
    }
    if (open) out.push_back(line);
    return out;
}

std::string prefix(std::string_view s, size_t n) {
    std::vector<char32_t> p = codePoints(s);
    if (p.size() > n) p.resize(n);
    return fromCodePoints(p);
}

size_t characters(std::string_view s) { return codePoints(s).size(); }

std::string oneLine(std::string_view s) {
    std::string out;
    bool first = true;
    for (const std::string& line : splitLines(s)) {
        if (!first) out += ' ';
        out += line;
        first = false;
    }
    return out;
}

namespace {

// Python's isprintable() for a character past ASCII, by its general category: control, format, surrogate, private
// use, unassigned and every separator but the space are not. Unassigned code points are not all known here (no
// Unicode tables): docs/launcher.md says so.
bool printable(char32_t c) {
    if (c < 0xA1) return false;  // C1 controls and NO-BREAK SPACE
    if (c == 0xAD || (c >= 0x600 && c <= 0x605) || c == 0x61C || c == 0x6DD || c == 0x70F || c == 0x890 ||
        c == 0x891 || c == 0x8E2 || c == 0x180E || c == 0x1680 || (c >= 0x2000 && c <= 0x200F) ||
        (c >= 0x2028 && c <= 0x202F) || (c >= 0x205F && c <= 0x2064) || (c >= 0x2066 && c <= 0x206F) ||
        c == 0x3000 || (c >= 0xD800 && c <= 0xF8FF) || c == 0xFEFF || (c >= 0xFFF9 && c <= 0xFFFB) ||
        c == 0xFFFE || c == 0xFFFF || c == 0x110BD || c == 0x110CD || (c >= 0x13430 && c <= 0x1343F) ||
        (c >= 0x1BCA0 && c <= 0x1BCA3) || (c >= 0x1D173 && c <= 0x1D17A) || c == 0xE0001 ||
        (c >= 0xE0020 && c <= 0xE007F) || c >= 0xF0000)
        return false;
    return true;
}

void hex(std::string& out, const char* prefix, unsigned long value, int digits) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%s%0*lx", prefix, digits, value);
    out += buf;
}

}  // namespace

std::string repr(std::string_view s) {
    const bool single = s.find('\'') != std::string_view::npos && s.find('"') == std::string_view::npos;
    const char quote = single ? '"' : '\'';
    std::string out(1, quote);
    for (char32_t c : codePoints(s)) {
        if (c == static_cast<char32_t>(quote) || c == '\\') {
            out += '\\';
            out += static_cast<char>(c);
        } else if (c == '\t') {
            out += "\\t";
        } else if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c < 0x20 || c == 0x7F) {
            hex(out, "\\x", c, 2);
        } else if (c < 0x7F) {
            out += static_cast<char>(c);
        } else if (printable(c)) {
            appendUtf8(out, c);
        } else if (c <= 0xFF) {
            hex(out, "\\x", c, 2);
        } else if (c <= 0xFFFF) {
            hex(out, "\\u", c, 4);
        } else {
            hex(out, "\\U", c, 8);
        }
    }
    out += quote;
    return out;
}

std::string repr(const std::vector<std::string>& list) {
    std::string out = "[";
    for (size_t i = 0; i < list.size(); ++i) {
        if (i) out += ", ";
        out += repr(list[i]);
    }
    return out + "]";
}

std::string normpath(std::string_view path) {
    if (path.empty()) return ".";
    int initial = path[0] == '/' ? 1 : 0;
    if (initial && path.size() >= 2 && path[1] == '/' && (path.size() < 3 || path[2] != '/')) initial = 2;
    std::vector<std::string> parts;
    size_t i = 0;
    while (i <= path.size()) {
        size_t j = path.find('/', i);
        if (j == std::string_view::npos) j = path.size();
        const std::string_view comp = path.substr(i, j - i);
        if (!comp.empty() && comp != ".") {
            if (comp != ".." || (!initial && parts.empty()) || (!parts.empty() && parts.back() == "..")) {
                parts.emplace_back(comp);
            } else if (!parts.empty()) {
                parts.pop_back();
            }
        }
        i = j + 1;
    }
    std::string out(static_cast<size_t>(initial), '/');
    for (size_t k = 0; k < parts.size(); ++k) {
        if (k) out += '/';
        out += parts[k];
    }
    return out.empty() ? "." : out;
}

std::string purePath(std::string_view path) {
    std::string root;
    if (!path.empty() && path[0] == '/') {
        root = path.size() >= 2 && path[1] == '/' && (path.size() < 3 || path[2] != '/') ? "//" : "/";
    }
    std::string out = root;
    bool first = true;
    size_t i = 0;
    while (i <= path.size()) {
        size_t j = path.find('/', i);
        if (j == std::string_view::npos) j = path.size();
        const std::string_view comp = path.substr(i, j - i);
        if (!comp.empty() && comp != ".") {
            if (!first) out += '/';
            out += comp;
            first = false;
        }
        i = j + 1;
    }
    return out.empty() ? "." : out;
}

std::string floatRepr(double x) {
    if (std::isnan(x)) return "nan";
    if (std::isinf(x)) return x < 0 ? "-inf" : "inf";
    if (x == 0) return std::signbit(x) ? "-0.0" : "0.0";
    char buf[64];
    const auto r = std::to_chars(buf, buf + sizeof buf, x, std::chars_format::scientific);
    std::string sci(buf, r.ptr);
    std::string sign;
    if (sci[0] == '-') {
        sign = "-";
        sci.erase(0, 1);
    }
    const size_t e = sci.find('e');
    std::string digits = sci.substr(0, e);
    digits.erase(std::remove(digits.begin(), digits.end(), '.'), digits.end());
    const int exponent = std::atoi(sci.c_str() + e + 1);
    const int decpt = exponent + 1;
    const int n = static_cast<int>(digits.size());
    std::string out = sign;
    if (decpt <= -4 || decpt > 16) {
        out += digits[0];
        if (n > 1) {
            out += '.';
            out += digits.substr(1);
        }
        char exp[16];
        std::snprintf(exp, sizeof exp, "e%c%02d", exponent < 0 ? '-' : '+', exponent < 0 ? -exponent : exponent);
        out += exp;
    } else if (decpt <= 0) {
        out += "0.";
        out += std::string(static_cast<size_t>(-decpt), '0');
        out += digits;
    } else if (decpt >= n) {
        out += digits;
        out += std::string(static_cast<size_t>(decpt - n), '0');
        out += ".0";
    } else {
        out += digits.substr(0, static_cast<size_t>(decpt));
        out += '.';
        out += digits.substr(static_cast<size_t>(decpt));
    }
    return out;
}

namespace {

// CPython's json scanner (Modules/_json.c) over a str's characters.
class Reader {
public:
    explicit Reader(const std::vector<char32_t>& s) : s_(s) {}

    bool document(Json& out) {
        space();
        if (!value(out, 0)) return false;
        space();
        return i_ == s_.size();
    }

private:
    const std::vector<char32_t>& s_;
    size_t i_ = 0;

    void space() {
        while (i_ < s_.size() && (s_[i_] == ' ' || s_[i_] == '\t' || s_[i_] == '\n' || s_[i_] == '\r')) ++i_;
    }

    bool word(const char* w) {
        const size_t n = std::strlen(w);
        if (i_ + n > s_.size()) return false;
        for (size_t k = 0; k < n; ++k)
            if (s_[i_ + k] != static_cast<char32_t>(w[k])) return false;
        i_ += n;
        return true;
    }

    static bool digit(char32_t c) { return c >= '0' && c <= '9'; }

    // Arrays and objects nested deeper than this are no JSON to either launcher (the reference's read_json, whatever
    // its interpreter's own recursion limit): docs/launcher.md.
    static constexpr int kMaxNesting = 900;

    bool value(Json& out, int depth) {
        if (i_ >= s_.size()) return false;
        const char32_t c = s_[i_];
        if (c == '"') {
            ++i_;
            out = Json::string(std::string());
            return string(out.text);
        }
        if (c == '{') return object(out, depth);
        if (c == '[') return array(out, depth);
        if (c == 'n' && word("null")) {
            out = Json();
            return true;
        }
        if (c == 't' && word("true")) {
            out = Json::flag(true);
            return true;
        }
        if (c == 'f' && word("false")) {
            out = Json::flag(false);
            return true;
        }
        if (c == 'N' && word("NaN")) {
            out.kind = Json::Kind::Float;
            out.number = std::nan("");
            return true;
        }
        if (c == 'I' && word("Infinity")) {
            out.kind = Json::Kind::Float;
            out.number = HUGE_VAL;
            return true;
        }
        if (c == '-' && i_ + 1 < s_.size() && s_[i_ + 1] == 'I') {
            if (!word("-Infinity")) return false;
            out.kind = Json::Kind::Float;
            out.number = -HUGE_VAL;
            return true;
        }
        return number(out);
    }

    bool number(Json& out) {
        const size_t start = i_;
        size_t j = i_;
        if (j < s_.size() && s_[j] == '-') ++j;
        if (j >= s_.size() || !digit(s_[j])) return false;
        if (s_[j] == '0') {
            ++j;
        } else {
            while (j < s_.size() && digit(s_[j])) ++j;
        }
        bool isFloat = false;
        if (j + 1 < s_.size() && s_[j] == '.' && digit(s_[j + 1])) {
            isFloat = true;
            j += 2;
            while (j < s_.size() && digit(s_[j])) ++j;
        }
        if (j < s_.size() && (s_[j] == 'e' || s_[j] == 'E')) {
            size_t k = j + 1;
            if (k < s_.size() && (s_[k] == '+' || s_[k] == '-')) ++k;
            if (k < s_.size() && digit(s_[k])) {
                isFloat = true;
                j = k;
                while (j < s_.size() && digit(s_[j])) ++j;
            }
        }
        std::string text;
        for (size_t k = start; k < j; ++k) text += static_cast<char>(s_[k]);
        i_ = j;
        if (isFloat) {
            out.kind = Json::Kind::Float;
            out.number = std::strtod(text.c_str(), nullptr);
            return true;
        }
        // int(): Python refuses more than 4300 digits (sys.int_info.default_max_str_digits).
        const bool negative = text[0] == '-';
        if (text.size() - (negative ? 1 : 0) > 4300) return false;
        if (text == "-0") text = "0";
        out.kind = Json::Kind::Int;
        out.text = text;
        return true;
    }

    int hex4(size_t at) const {
        if (at + 4 > s_.size()) return -1;
        int v = 0;
        for (size_t k = at; k < at + 4; ++k) {
            const char32_t c = s_[k];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<int>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<int>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<int>(c - 'A' + 10);
            else return -1;
        }
        return v;
    }

    bool string(std::string& out) {
        while (true) {
            if (i_ >= s_.size()) return false;
            const char32_t c = s_[i_++];
            if (c == '"') return true;
            if (c < 0x20) return false;
            if (c != '\\') {
                appendUtf8(out, c);
                continue;
            }
            if (i_ >= s_.size()) return false;
            const char32_t e = s_[i_++];
            switch (e) {
            case '"': out += '"'; break;
            case '\\': out += '\\'; break;
            case '/': out += '/'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'u': {
                int v = hex4(i_);
                if (v < 0) return false;
                i_ += 4;
                char32_t cp = static_cast<char32_t>(v);
                if (cp >= 0xD800 && cp <= 0xDBFF && i_ + 1 < s_.size() && s_[i_] == '\\' && s_[i_ + 1] == 'u') {
                    const int low = hex4(i_ + 2);
                    if (low >= 0xDC00 && low <= 0xDFFF) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (static_cast<char32_t>(low) - 0xDC00);
                        i_ += 6;
                    }
                }
                appendUtf8(out, cp);
                break;
            }
            default: return false;
            }
        }
    }

    bool object(Json& out, int depth) {
        if (depth >= kMaxNesting) return false;
        ++i_;
        out = Json::object();
        space();
        if (i_ < s_.size() && s_[i_] == '}') {
            ++i_;
            return true;
        }
        while (true) {
            if (i_ >= s_.size() || s_[i_] != '"') return false;
            ++i_;
            std::string key;
            if (!string(key)) return false;
            space();
            if (i_ >= s_.size() || s_[i_] != ':') return false;
            ++i_;
            space();
            Json v;
            if (!value(v, depth + 1)) return false;
            out.set(key, std::move(v));
            space();
            if (i_ >= s_.size()) return false;
            if (s_[i_] == '}') {
                ++i_;
                return true;
            }
            if (s_[i_] != ',') return false;
            ++i_;
            space();
        }
    }

    bool array(Json& out, int depth) {
        if (depth >= kMaxNesting) return false;
        ++i_;
        out = Json::array({});
        space();
        if (i_ < s_.size() && s_[i_] == ']') {
            ++i_;
            return true;
        }
        while (true) {
            Json v;
            if (!value(v, depth + 1)) return false;
            out.items.push_back(std::move(v));
            space();
            if (i_ >= s_.size()) return false;
            if (s_[i_] == ']') {
                ++i_;
                return true;
            }
            if (s_[i_] != ',') return false;
            ++i_;
            space();
        }
    }
};

bool decodeUtf16(std::string_view b, bool little, std::vector<char32_t>& out) {
    if (b.size() % 2) return false;
    for (size_t i = 0; i < b.size(); i += 2) {
        const auto lo = static_cast<unsigned char>(b[i]), hi = static_cast<unsigned char>(b[i + 1]);
        char32_t u = little ? static_cast<char32_t>(lo | (hi << 8)) : static_cast<char32_t>(hi | (lo << 8));
        if (u >= 0xD800 && u <= 0xDBFF && i + 3 < b.size()) {
            const auto lo2 = static_cast<unsigned char>(b[i + 2]), hi2 = static_cast<unsigned char>(b[i + 3]);
            const char32_t v =
                little ? static_cast<char32_t>(lo2 | (hi2 << 8)) : static_cast<char32_t>(hi2 | (lo2 << 8));
            if (v >= 0xDC00 && v <= 0xDFFF) {
                u = 0x10000 + ((u - 0xD800) << 10) + (v - 0xDC00);
                i += 2;
            }
        }
        out.push_back(u);
    }
    return true;
}

bool decodeUtf32(std::string_view b, bool little, std::vector<char32_t>& out) {
    if (b.size() % 4) return false;
    for (size_t i = 0; i < b.size(); i += 4) {
        char32_t u = 0;
        for (int k = 0; k < 4; ++k) {
            const auto byte = static_cast<unsigned char>(b[i + static_cast<size_t>(little ? 3 - k : k)]);
            u = (u << 8) | byte;
        }
        if (u > 0x10FFFF) return false;
        out.push_back(u);
    }
    return true;
}

bool startsWith(std::string_view b, std::string_view p) { return b.substr(0, p.size()) == p; }

}  // namespace

bool parseJson(std::string_view text, Json& out) {
    std::vector<char32_t> points;
    if (!decodeUtf8(text, true, &points)) return false;
    return Reader(points).document(out);
}

bool parseJsonBytes(std::string_view b, Json& out) {
    using namespace std::string_view_literals;
    std::vector<char32_t> points;
    bool ok = false;
    if (startsWith(b, "\x00\x00\xFE\xFF"sv)) {
        ok = decodeUtf32(b.substr(4), false, points);
    } else if (startsWith(b, "\xFF\xFE\x00\x00"sv)) {
        ok = decodeUtf32(b.substr(4), true, points);
    } else if (startsWith(b, "\xFE\xFF"sv)) {
        ok = decodeUtf16(b.substr(2), false, points);
    } else if (startsWith(b, "\xFF\xFE"sv)) {
        ok = decodeUtf16(b.substr(2), true, points);
    } else if (startsWith(b, "\xEF\xBB\xBF"sv)) {
        ok = decodeUtf8(b.substr(3), true, &points);
    } else if (b.size() >= 4 && b[0] == 0) {
        ok = b[1] ? decodeUtf16(b, false, points) : decodeUtf32(b, false, points);
    } else if (b.size() >= 4 && b[1] == 0) {
        ok = (b[2] || b[3]) ? decodeUtf16(b, true, points) : decodeUtf32(b, true, points);
    } else if (b.size() == 2 && b[0] == 0) {
        ok = decodeUtf16(b, false, points);
    } else if (b.size() == 2 && b[1] == 0) {
        ok = decodeUtf16(b, true, points);
    } else {
        ok = decodeUtf8(b, true, &points);
    }
    return ok && Reader(points).document(out);
}

namespace {

void dumpString(std::string& out, std::string_view s, bool asciiOnly) {
    out += '"';
    for (char32_t c : codePoints(s)) {
        switch (c) {
        case '"': out += "\\\""; continue;
        case '\\': out += "\\\\"; continue;
        case '\b': out += "\\b"; continue;
        case '\f': out += "\\f"; continue;
        case '\n': out += "\\n"; continue;
        case '\r': out += "\\r"; continue;
        case '\t': out += "\\t"; continue;
        default: break;
        }
        if (c < 0x20 || (asciiOnly && c >= 0x7F)) {
            if (c > 0xFFFF) {
                const char32_t v = c - 0x10000;
                hex(out, "\\u", 0xD800 | (v >> 10), 4);
                hex(out, "\\u", 0xDC00 | (v & 0x3FF), 4);
            } else {
                hex(out, "\\u", c, 4);
            }
        } else {
            appendUtf8(out, c);
        }
    }
    out += '"';
}

void dump(std::string& out, const Json& j, bool asciiOnly) {
    switch (j.kind) {
    case Json::Kind::Null: out += "null"; return;
    case Json::Kind::Bool: out += j.boolean ? "true" : "false"; return;
    case Json::Kind::Int: out += j.text; return;
    case Json::Kind::Float:
        if (std::isnan(j.number)) out += "NaN";
        else if (std::isinf(j.number)) out += j.number > 0 ? "Infinity" : "-Infinity";
        else out += floatRepr(j.number);
        return;
    case Json::Kind::String: dumpString(out, j.text, asciiOnly); return;
    case Json::Kind::Array:
        out += '[';
        for (size_t i = 0; i < j.items.size(); ++i) {
            if (i) out += ", ";
            dump(out, j.items[i], asciiOnly);
        }
        out += ']';
        return;
    case Json::Kind::Object:
        out += '{';
        for (size_t i = 0; i < j.keys.size(); ++i) {
            if (i) out += ", ";
            dumpString(out, j.keys[i], asciiOnly);
            out += ": ";
            dump(out, j.items[i], asciiOnly);
        }
        out += '}';
        return;
    }
}

}  // namespace

std::string dumpJson(const Json& value, bool asciiOnly) {
    std::string out;
    dump(out, value, asciiOnly);
    return out;
}

std::string dumpJsonSorted(const Json& value) {
    Json sorted = Json::object();
    std::vector<size_t> order(value.keys.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return value.keys[a] < value.keys[b]; });
    for (size_t i : order) sorted.set(value.keys[i], value.items[i]);
    return dumpJson(sorted);
}

}  // namespace nexus::launcher
