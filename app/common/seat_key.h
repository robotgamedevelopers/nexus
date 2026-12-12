#pragma once

// A seat's ssh key names, from its slug only (audit r2, identity B). One rule for every place that names a seat's key:
// app/edges (GitEngine::authorize_domain) and app/broker (resolve_ssh_keys). Header-only, like the AI name rule.
//
// The seat slug is app/users' rule: ^[a-z][a-z0-9_-]{0,30}$. Its key tag is its upper case, which is one-to-one on
// that alphabet ('-' and '_' keep their identity, nothing is folded), so distinct seats get distinct tags. The mas
// domain key is ID_<TAG>_MAS, so a slug ending in "_mas" would name another seat's mas key: refused. A slug ending
// in "-mas" is refused too, so no key name is a one-character look-alike of another seat's. A tag holds no '/' or
// '.', so a key path built from it stays in its keys directory. Anything outside the rule gets no key name at all.

#include <string>
#include <string_view>

namespace nexus::app::seat_key {

inline bool is_seat_slug(std::string_view s) noexcept {
    if (s.empty() || s.size() > 31 || s.front() < 'a' || s.front() > 'z') return false;
    for (const char ch : s) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
        if (!ok) return false;
    }
    return true;
}

// Why `seat` may not hold an ssh key, or nullptr when it may.
inline const char* refusal(std::string_view seat) noexcept {
    if (!is_seat_slug(seat)) return "seat name is not a seat slug (^[a-z][a-z0-9_-]{0,30}$)";
    if (seat.size() >= 4) {
        const std::string_view tail = seat.substr(seat.size() - 4);
        if (tail == "_mas" || tail == "-mas") return "a seat slug may not end in the mas domain suffix";
    }
    return nullptr;
}

// The seat's key tag (its upper-case slug) in out_tag, or a refusal with out_tag empty.
inline const char* tag(std::string_view seat, std::string& out_tag) {
    out_tag.clear();
    if (const char* why = refusal(seat)) return why;
    out_tag.assign(seat);
    for (char& c : out_tag) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    return nullptr;
}

// The key name for a tag tag() gave: ID_<TAG> in the robot domain, ID_<TAG>_MAS in the mas domain.
inline std::string key_name(std::string_view seat_tag, bool mas) {
    std::string out = "ID_";
    out.append(seat_tag);
    if (mas) out += "_MAS";
    return out;
}

}  // namespace nexus::app::seat_key
