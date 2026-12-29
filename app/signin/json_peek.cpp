#include "json_peek.h"

namespace nexus::app::signin::peek {

namespace {

constexpr int kDeepest = 64;

bool digit(char c) { return c >= '0' && c <= '9'; }
bool hex(char c) { return digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

struct Reader {
    std::string_view s;
    std::size_t at = 0;

    bool more() const { return at < s.size(); }
    void blanks() {
        while (more() && (s[at] == ' ' || s[at] == '\t' || s[at] == '\n' || s[at] == '\r')) ++at;
    }
    bool take(char c) {
        if (!more() || s[at] != c) return false;
        ++at;
        return true;
    }
    bool word(std::string_view w) {
        if (s.substr(at, w.size()) != w) return false;
        at += w.size();
        return true;
    }
    bool string() {
        if (!take('"')) return false;
        while (more()) {
            const char c = s[at++];
            if (c == '"') return true;
            if (static_cast<unsigned char>(c) < 0x20) return false;
            if (c != '\\') continue;
            if (!more()) return false;
            const char e = s[at++];
            if (e == 'u') {
                for (int i = 0; i < 4; ++i) {
                    if (!more() || !hex(s[at++])) return false;
                }
            } else if (std::string_view("\"\\/bfnrt").find(e) == std::string_view::npos) {
                return false;
            }
        }
        return false;
    }
    bool digits() {
        const std::size_t from = at;
        while (more() && digit(s[at])) ++at;
        return at != from;
    }
    bool number() {
        (void)take('-');
        if (!take('0') && !digits()) return false;
        if (take('.') && !digits()) return false;
        if (more() && (s[at] == 'e' || s[at] == 'E')) {
            ++at;
            if (!take('+')) (void)take('-');
            if (!digits()) return false;
        }
        return true;
    }
    // One value, from its first byte to its last. `each` is told the members of this one when it is an object.
    bool value(int deep, const std::function<void(std::string_view, std::string_view)>* each) {
        if (deep > kDeepest || !more()) return false;
        const char c = s[at];
        if (c == '"') return string();
        if (c == 't') return word("true");
        if (c == 'f') return word("false");
        if (c == 'n') return word("null");
        if (c != '{' && c != '[') return number();
        const char close = c == '{' ? '}' : ']';
        ++at;
        blanks();
        if (take(close)) return true;
        for (;;) {
            blanks();
            std::string_view key;
            if (c == '{') {
                const std::size_t from = at;
                if (!string()) return false;
                key = s.substr(from + 1, at - from - 2);
                blanks();
                if (!take(':')) return false;
                blanks();
            }
            const std::size_t from = at;
            if (!value(deep + 1, nullptr)) return false;
            if (c == '{' && each != nullptr) (*each)(key, s.substr(from, at - from));
            blanks();
            if (take(close)) return true;
            if (!take(',')) return false;
        }
    }
};

}  // namespace

std::optional<std::string_view> document(std::string_view text) {
    Reader r{text};
    r.blanks();
    const std::size_t from = r.at;
    if (!r.value(0, nullptr)) return std::nullopt;
    const std::string_view found = text.substr(from, r.at - from);
    r.blanks();
    if (r.more()) return std::nullopt;
    return found;
}

bool members(std::string_view value, const std::function<void(std::string_view, std::string_view)>& each) {
    if (value.empty() || value.front() != '{') return false;
    Reader r{value};
    return r.value(0, &each) && !r.more();
}

std::optional<std::string_view> member(std::string_view value, std::string_view key) {
    std::optional<std::string_view> found;
    if (!members(value, [&](std::string_view k, std::string_view v) {
            if (k == key) found = v;
        })) {
        return std::nullopt;
    }
    return found;
}

std::optional<std::string_view> plain_string(std::optional<std::string_view> value) {
    if (!value || value->size() < 2 || value->front() != '"') return std::nullopt;
    const std::string_view inner = value->substr(1, value->size() - 2);
    if (inner.find('\\') != std::string_view::npos) return std::nullopt;
    return inner;
}

bool some_string(std::optional<std::string_view> value) {
    return value && value->size() > 2 && value->front() == '"';
}

bool is_text(std::optional<std::string_view> value, std::string_view text) {
    const auto inner = plain_string(value);
    return inner && *inner == text;
}

}  // namespace nexus::app::signin::peek
