#pragma once

// A seat's ssh key names, from its slug only (audit r2, identity B). One rule for every place that names a seat's key
// or creates a seat: app/edges (GitEngine::authorize_domain), app/broker (resolve_ssh_keys), app/vault (seat creation
// and mint_identity_keys) and app/users (the roster). Header-only, like the AI name rule.
//
// The seat slug is app/users' rule: ^[a-z][a-z0-9_-]{0,30}$. Its key tag is its upper case with '-' as '_', so every
// key name (ID_<TAG>, ID_<TAG>_MAS) is a valid environment and secret name, ^[A-Za-z_][A-Za-z0-9_]*$: key names
// travel as NEXUS_SSH_VAULT_KEYS entries and nova-secrets names. That map folds '-' and '_', so two seats whose tags
// are equal (patrick-ai and patrick_ai) are refused where seats are made: refusal_among() refuses a seat whose tag is
// another existing seat's. A slug ending in "_mas" or "-mas" would name another seat's mas key (ID_<TAG>_MAS):
// refused. Tags are then unique by construction. A tag holds no '/' or '.', so a key path built from it stays in its
// keys directory. Anything outside the rule gets no key name at all.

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
        if (tail == "_mas" || tail == "-mas") return "a seat slug may not end in the mas domain suffix (_mas or -mas)";
    }
    return nullptr;
}

// The seat's key tag (its slug upper-cased, '-' as '_') in out_tag, or a refusal with out_tag empty.
inline const char* tag(std::string_view seat, std::string& out_tag) {
    out_tag.clear();
    if (const char* why = refusal(seat)) return why;
    out_tag.assign(seat);
    for (char& c : out_tag) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        else if (c == '-') c = '_';
    }
    return nullptr;
}

// Why `seat` may not be made (or hold keys) beside the seats named in `others`, or nullptr when it may: the rule
// above, or its tag equals the tag of another seat in `others` (a name equal to `seat` is the same seat, skipped).
// The clashing seat's name goes to *clash_out.
template <class Names>
const char* refusal_among(std::string_view seat, const Names& others, std::string* clash_out = nullptr) {
    if (clash_out) clash_out->clear();
    std::string mine;
    if (const char* why = tag(seat, mine)) return why;
    std::string theirs;
    for (const auto& other : others) {
        const std::string_view o(other);
        if (o == seat) continue;
        if (tag(o, theirs) == nullptr && theirs == mine) {
            if (clash_out) clash_out->assign(o);
            return "its key tag is another seat's ('-' and '_' name the same key)";
        }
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
