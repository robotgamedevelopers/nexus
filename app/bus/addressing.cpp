#include "addressing.h"

#include "common/ai_name.h"

#include <algorithm>
#include <charconv>
#include <iterator>
#include <map>

namespace nexus::app::bus {

namespace {

bool is_ident_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
}

bool parse_u64_id(std::string_view s, std::uint64_t& out) {
    if (s.empty()) return false;
    const auto r = std::from_chars(s.data(), s.data() + s.size(), out);
    return r.ec == std::errc{} && r.ptr == s.data() + s.size() && out > 0;
}

std::string continuing_hint(const BusState& state, const std::string& ai_name) {
    if (const auto* ai = find_ai(state, ai_name); ai && !ai->removed) {
        if (const auto cid = continuing_session_id(state, ai->ai_uid)) {
            if (const auto* cs = find_session(state, *cid)) {
                return primary_address(state, *cs) + " (continuing: " + session_identity(state, *cid) + ")";
            }
        }
        return ai->name + " (no live session; mail to bare name is held)";
    }
    return ai_name;
}

std::vector<std::string> nearest_candidates(const BusState& state, std::string_view query_lower) {
    std::vector<std::string> out;
    for (const auto& ai : state.ais) {
        if (ai.removed) continue;
        const std::string low = ascii_lower(ai.name);
        if (low.find(query_lower) != std::string::npos || query_lower.find(low) != std::string::npos ||
            (!low.empty() && !query_lower.empty() && low[0] == query_lower[0])) {
            out.push_back(ai.name);
        }
        for (const auto& ep : ai.outside_endpoints) {
            const std::string elow = ascii_lower(ep);
            if (elow.find(query_lower) != std::string::npos || query_lower.find(elow) != std::string::npos) {
                out.push_back(ep);
            }
        }
    }
    if (out.size() > 5) out.resize(5);
    return out;
}

} // namespace

bool valid_ai_name(std::string_view name, std::string* why) {
    auto fail = [&](std::string msg) {
        if (why) *why = std::move(msg);
        return false;
    };
    if (name.empty() || name.size() > 64) return fail("AI name must be 1..64 ASCII characters");
    if (name.front() == '-' || name.front() == '.') return fail("AI name cannot start with '-' or '.'");
    for (char c : name) {
        if (!is_ident_char(c)) return fail("AI name may only contain letters, digits, '.', '_' and '-'");
    }
    if (ends_with_dot_digits(name)) return fail("AI name cannot end in .<digits> (reserved for <ai>.<session_id>)");
    if (is_guid_shape(name)) return fail("AI name cannot have GUID shape");
    if (const char* alias = nexus::app::ai_name::windows_alias_reason(name)) return fail(alias);
    return true;
}

std::vector<std::string> refused_stored_ai_names(const BusState& state) {
    std::vector<std::string> lines;
    for (const auto& ai : state.ais) {
        if (ai.removed) continue;
        std::string why;
        if (valid_ai_name(ai.name, &why)) continue;
        lines.push_back("nexus bus: stored AI name '" + ai.name + "' is refused by the AI name rule: " + why +
                        "; it keeps its bus endpoint, but add_ai and the broker refuse it");
    }
    return lines;
}

const AiEndpoint* find_ai(const BusState& state, std::string_view name) {
    const std::string target = ascii_lower(name);
    for (const auto& ai : state.ais) {
        if (ascii_lower(ai.name) == target) return &ai;
    }
    return nullptr;
}

AiEndpoint* find_ai_mut(BusState& state, std::string_view name) {
    const std::string target = ascii_lower(name);
    for (auto& ai : state.ais) {
        if (ascii_lower(ai.name) == target) return &ai;
    }
    return nullptr;
}

const SessionEndpoint* find_session(const BusState& state, std::uint64_t id) {
    for (const auto& s : state.sessions) {
        if (s.id == id) return &s;
    }
    return nullptr;
}

SessionEndpoint* find_session_mut(BusState& state, std::uint64_t id) {
    for (auto& s : state.sessions) {
        if (s.id == id) return &s;
    }
    return nullptr;
}

SessionPage session_page(const BusState& state, std::string_view ai, std::uint64_t after) {
    constexpr std::size_t limit = 32;
    std::map<std::uint64_t, const SessionEndpoint*> page;
    bool more = false;
    for (const auto& s : state.sessions) {
        if (s.archived || s.id <= after || (ai != "*" && s.ai_name != ai)) continue;
        const auto* owner = find_ai(state, s.ai_name);
        if (!owner || owner->removed || owner->ai_uid != s.ai_uid) continue;
        page.emplace(s.id, &s);
        if (page.size() > limit) {
            page.erase(std::prev(page.end()));
            more = true;
        }
    }
    SessionPage out;
    for (const auto& item : page) out.rows.push_back(*item.second);
    if (more) out.next_after = out.rows.back().id;
    return out;
}

std::string session_identity(const BusState& state, std::uint64_t session_id) {
    return state.server_guid + "." + std::to_string(session_id);
}

std::string session_id_address(const SessionEndpoint& sess) {
    return ascii_lower(sess.ai_name) + "." + std::to_string(sess.id);
}

std::string session_short_slug_address(const SessionEndpoint& sess) {
    const std::string norm = normalize_slug(sess.slug);
    if (norm.empty() || ends_with_dot_digits(norm)) return {};
    return ascii_lower(sess.ai_name) + "-" + norm;
}

bool short_address_taken(const BusState& state, std::string_view candidate, std::uint64_t ignore_session) {
    const std::string low = ascii_lower(candidate);
    if (low.empty()) return true;
    for (const auto& ai : state.ais) {
        if (ascii_lower(ai.name) == low) return true;
        for (const auto& ep : ai.outside_endpoints) {
            if (ascii_lower(ep) == low) return true;
        }
    }
    for (const auto& s : state.sessions) {
        if (s.archived || s.id == ignore_session) continue;
        if (session_id_address(s) == low) return true;
        const std::string sa = session_short_slug_address(s);
        if (!sa.empty() && sa == low) return true;
    }
    return false;
}

std::vector<std::string> session_addresses(const BusState& state, const SessionEndpoint& sess) {
    std::vector<std::string> addrs;
    if (!sess.archived) {
        const std::string slug_addr = session_short_slug_address(sess);
        if (!slug_addr.empty() && !short_address_taken(state, slug_addr, sess.id)) {
            addrs.push_back(slug_addr);
        }
        const std::string id_addr = session_id_address(sess);
        // Only expose <ai>.<id> if not colliding with an AI name or outside roster endpoint.
        bool roster_clash = false;
        for (const auto& ai : state.ais) {
            if (ascii_lower(ai.name) == id_addr) roster_clash = true;
            for (const auto& ep : ai.outside_endpoints) {
                if (ascii_lower(ep) == id_addr) roster_clash = true;
            }
        }
        if (!roster_clash) addrs.push_back(id_addr);
    }
    addrs.push_back(session_identity(state, sess.id));
    return addrs;
}

std::string primary_address(const BusState& state, const SessionEndpoint& sess) {
    return session_addresses(state, sess).front();
}

std::uint64_t ensure_continuing_session(BusState& state, std::uint64_t ai_uid) {
    if (const auto it = state.continuing_sessions.find(ai_uid); it != state.continuing_sessions.end()) {
        if (const auto* s = find_session(state, it->second); s && !s->archived && s->ai_uid == ai_uid) {
            return it->second;
        }
        state.continuing_sessions.erase(it);
    }
    std::string def_inst;
    for (const auto& ai : state.ais) {
        if (ai.ai_uid == ai_uid && !ai.removed) {
            def_inst = ai.default_instance;
            break;
        }
    }
    std::uint64_t best_def = 0;
    std::uint64_t best_any = 0;
    for (const auto& s : state.sessions) {
        if (s.ai_uid != ai_uid || s.archived) continue;
        if (s.instance == def_inst && (best_def == 0 || s.id < best_def)) best_def = s.id;
        if (best_any == 0 || s.id < best_any) best_any = s.id;
    }
    const std::uint64_t chosen = best_def != 0 ? best_def : best_any;
    if (chosen != 0) state.continuing_sessions[ai_uid] = chosen;
    return chosen;
}

std::optional<std::uint64_t> continuing_session_id(const BusState& state, std::uint64_t ai_uid) {
    const auto it = state.continuing_sessions.find(ai_uid);
    if (it == state.continuing_sessions.end()) return std::nullopt;
    if (const auto* s = find_session(state, it->second); s && !s->archived) return it->second;
    return std::nullopt;
}

void withdraw_colliding_addresses(BusState& state, std::string_view reserved_lower) {
    for (auto& s : state.sessions) {
        if (s.archived) continue;
        const std::string sa = session_short_slug_address(s);
        if (!sa.empty() && sa == reserved_lower) {
            const std::string old_slug = s.slug;
            s.slug.clear();
            state.session_notices.push_back(
                "Short address '" + sa + "' (from /name '" + old_slug +
                "') was claimed by a registered name and withdrawn from session " +
                session_identity(state, s.id) + ".");
        }
    }
}

void retire_bridge_stream(BusState& state, std::string_view stream_lower, std::uint64_t session_id,
                          std::string_view ai_name, std::uint64_t now_ms) {
    if (stream_lower.empty()) return;
    for (auto& rb : state.retired_bridges) {
        if (rb.stream_name == stream_lower) {
            rb.session_id = session_id;
            rb.ai_name = std::string(ai_name);
            rb.retired_at_ms = now_ms;
            return;
        }
    }
    state.retired_bridges.push_back(RetiredBridgeStream{
        std::string(stream_lower), session_id, std::string(ai_name), now_ms});
}

void prune_retired_bridges(BusState& state, std::uint64_t now_ms) {
    state.retired_bridges.erase(
        std::remove_if(state.retired_bridges.begin(), state.retired_bridges.end(),
                       [&](const RetiredBridgeStream& rb) {
                           return now_ms > rb.retired_at_ms + kBridgeDrainMs;
                       }),
        state.retired_bridges.end());
}

namespace {

bool all_ascii_digits(std::string_view s) {
    if (s.empty()) return false;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
    }
    return true;
}

} // namespace

std::string refused_outside_sender_reason(const BusState& state, std::string_view sender) {
    const std::string low = ascii_lower(sender);
    if (low == "nexus" || low.rfind("nexus-", 0) == 0 || low.rfind("nexus.", 0) == 0) {
        return "outside sender '" + std::string(sender) + "' uses a reserved nexus sender prefix";
    }
    for (const auto& ai : state.ais) {
        const std::string ai_low = ascii_lower(ai.name);
        if (low == ai_low) {
            return "outside sender '" + std::string(sender) + "' matches local nexus AI '" + ai.name + "'";
        }
        if (low.size() > ai_low.size() + 1 && low.compare(0, ai_low.size(), ai_low) == 0) {
            const char sep = low[ai_low.size()];
            const std::string_view tail = std::string_view(low).substr(ai_low.size() + 1);
            if ((sep == '-' || sep == '.') && all_ascii_digits(tail)) {
                return "outside sender '" + std::string(sender) + "' mimics a session address of local AI '" + ai.name + "'";
            }
        }
    }
    if (const auto dot = low.find('.'); dot != std::string::npos) {
        const std::string_view left = std::string_view(low).substr(0, dot);
        const std::string_view right = std::string_view(low).substr(dot + 1);
        if (is_guid_shape(left) && all_ascii_digits(right)) {
            bool local_guid = (!state.server_guid.empty() && left == ascii_lower(state.server_guid));
            for (const auto& pred : state.predecessors) {
                if (left == ascii_lower(pred.guid)) {
                    local_guid = true;
                    break;
                }
            }
            if (local_guid) {
                return "outside sender '" + std::string(sender) +
                       "' mimics a permanent session identity of this server";
            }
        }
    }
    for (const auto& sess : state.sessions) {
        const std::string slug_addr = session_short_slug_address(sess);
        if (!slug_addr.empty() && slug_addr == low) {
            bool registered_outside = false;
            for (const auto& ai : state.ais) {
                for (const auto& ep : ai.outside_endpoints) {
                    if (ascii_lower(ep) == low) {
                        registered_outside = true;
                        break;
                    }
                }
            }
            if (!registered_outside) {
                return "outside sender '" + std::string(sender) + "' matches local session address '" + slug_addr + "'";
            }
        }
    }
    return {};
}

ResolvedTarget resolve_target(const BusState& state, std::string_view raw_to) {
    ResolvedTarget res;
    if (raw_to.empty()) {
        res.error = Status::Refused("bad_address", "recipient address is empty", "pass <ai>, <ai>.<id>, <ai>-<slug>, or <server_guid>.<id>");
        return res;
    }
    bool prefixed = false;
    std::string_view trimmed = raw_to;
    if (trimmed.size() >= 6 && ascii_lower(trimmed.substr(0, 6)) == "nexus/") {
        prefixed = true;
        trimmed.remove_prefix(6);
    }
    if (trimmed.empty() || trimmed.find('/') != std::string_view::npos) {
        res.error = Status::Refused("bad_address", "invalid address '" + std::string(raw_to) + "'",
                                    "names never contain '/', except the optional local nexus/<ai> prefix");
        return res;
    }
    const std::string low = ascii_lower(trimmed);

    // 1. Check permanent global identity "<guid>.<session_id>"
    if (const auto dot = low.find('.'); dot != std::string::npos) {
        const std::string_view left = std::string_view(low).substr(0, dot);
        const std::string_view right = std::string_view(low).substr(dot + 1);
        std::uint64_t sid = 0;
        if (is_guid_shape(left)) {
            if (!parse_u64_id(right, sid)) {
                res.error = Status::Refused("bad_address", "invalid session id in identity '" + std::string(raw_to) + "'",
                                            "use positive integer session id after '.'");
                return res;
            }
            const bool matches_current = (left == ascii_lower(state.server_guid) && sid < state.next_session_id);
            bool matches_pred = false;
            for (const auto& pred : state.predecessors) {
                if (left == ascii_lower(pred.guid) && sid < pred.next_session) {
                    matches_pred = true;
                    break;
                }
            }
            if (left != ascii_lower(state.server_guid) && !matches_pred) {
                res.error = Status::Refused("cross_nexus_unsupported",
                                            "cannot reach foreign nexus identity '" + std::string(raw_to) + "'",
                                            "cross-nexus routing belongs to v2-coordination");
                return res;
            }
            if (!matches_current && !matches_pred) {
                res.error = Status::Refused("unknown_session",
                                            "session id " + std::to_string(sid) + " has not been minted on this server",
                                            "check live session identities with who");
                return res;
            }
            const auto* sess = find_session(state, sid);
            if (!sess) {
                res.error = Status::Refused("unknown_session", "no record for session " + std::string(raw_to),
                                            "check live session identities with who");
                return res;
            }
            const auto* ai = find_ai(state, sess->ai_name);
            if (!ai || ai->removed) {
                res.error = Status::Refused("removed_ai", "recipient AI '" + sess->ai_name + "' was removed",
                                            "choose an active AI recipient");
                return res;
            }
            if (!sess->archived) {
                res.kind = ResolvedTarget::Kind::Session;
                res.session_id = sess->id;
                res.ai_name = ai->name;
                res.canonical_address = session_identity(state, sess->id);
                return res;
            }
            // Archived session addressed by permanent identity forwards to continuing session (#1016 §4.3).
            if (const auto cont = continuing_session_id(state, ai->ai_uid)) {
                res.kind = ResolvedTarget::Kind::Session;
                res.session_id = *cont;
                res.ai_name = ai->name;
                res.canonical_address = session_identity(state, *cont);
                res.via_moved_identity = true;
                return res;
            }
            res.kind = ResolvedTarget::Kind::ContinuingNoLiveSession;
            res.ai_name = ai->name;
            res.canonical_address = ai->name;
            res.via_moved_identity = true;
            return res;
        }
    }

    // v1 tab addresses are local, immutable and exact. A configured AI whose
    // entire name resembles a tab still owns its bare name. Split on the last
    // dash so a name such as build-bot is preserved.
    if (!prefixed && low.compare(0, 6, "nexus-") == 0 && !find_ai(state, low)) {
        const auto dash = low.rfind('-');
        const auto suffix = std::string_view(low).substr(dash + 1);
        if (dash > 6 && !suffix.empty() && suffix.find_first_not_of("0123456789") == std::string_view::npos) {
            const auto* ai = find_ai(state, std::string_view(low).substr(6, dash - 6));
            std::uint64_t sid = 0;
            const auto* tab = parse_u64_id(suffix, sid) ? find_session(state, sid) : nullptr;
            if (!ai || ai->removed || !tab || tab->archived || tab->ai_uid != ai->ai_uid) {
                res.error = Status::Refused("unknown_session", "no open tab matches '" + low + "'",
                                            "choose an open tab of the named AI");
                return res;
            }
            res.kind = ResolvedTarget::Kind::Session;
            res.session_id = sid;
            res.ai_name = ai->name;
            res.canonical_address = session_identity(state, sid);
            return res;
        }
    }

    // 2. Outside-session roster endpoints (<ai>-code etc.) must be explicitly registered and never nexus/-prefixed.
    for (const auto& ai : state.ais) {
        if (ai.removed) continue;
        for (const auto& ep : ai.outside_endpoints) {
            if (ascii_lower(ep) == low) {
                if (prefixed) {
                    res.error = Status::Refused("outside_not_local",
                                                "'" + std::string(raw_to) + "' is an outside-session endpoint, not a local nexus AI",
                                                "address outside bridge endpoints without nexus/ (e.g. '" + ep + "')");
                    return res;
                }
                res.kind = ResolvedTarget::Kind::OutsideBridge;
                res.ai_name = ai.name;
                res.bridge_endpoint = ep;
                res.canonical_address = ep;
                return res;
            }
        }
    }

    // 3. Configured local AI bare name (<ai> / nexus/<ai>).
    if (const auto* ai = find_ai(state, trimmed)) {
        if (ai->removed) {
            res.error = Status::Refused("removed_ai", "AI '" + ai->name + "' was removed", "choose an active AI");
            return res;
        }
        res.ai_name = ai->name;
        if (const auto cont = continuing_session_id(state, ai->ai_uid)) {
            res.kind = ResolvedTarget::Kind::Session;
            res.session_id = *cont;
            res.canonical_address = session_identity(state, *cont);
            return res;
        }
        res.kind = ResolvedTarget::Kind::ContinuingNoLiveSession;
        res.canonical_address = ai->name;
        return res;
    }

    // 4. Live session short addresses: <ai>-<slug> or <ai>.<id> (live holder always wins).
    for (const auto& s : state.sessions) {
        if (s.archived) continue;
        const auto* ai = find_ai(state, s.ai_name);
        if (!ai || ai->removed) continue;
        const std::string slug_addr = session_short_slug_address(s);
        const std::string id_addr = session_id_address(s);
        if ((!slug_addr.empty() && slug_addr == low) || id_addr == low) {
            res.kind = ResolvedTarget::Kind::Session;
            res.session_id = s.id;
            res.ai_name = ai->name;
            res.canonical_address = session_identity(state, s.id);
            return res;
        }
    }

    // 5. Archived short address refusal naming lastHolder and continuing session (#1016 §2.8).
    if (const auto it = state.last_holders.find(low); it != state.last_holders.end()) {
        std::string ai_owner;
        if (const auto dot = it->second.rfind('.'); dot != std::string::npos) {
            std::uint64_t lsid = 0;
            if (parse_u64_id(std::string_view(it->second).substr(dot + 1), lsid)) {
                if (const auto* ls = find_session(state, lsid)) ai_owner = ls->ai_name;
            }
        }
        const std::string cont_text = ai_owner.empty() ? std::string{} : continuing_hint(state, ai_owner);
        res.error = Status::Refused(
            "archived_short_address",
            "address '" + std::string(trimmed) + "' belonged to archived session " + it->second,
            cont_text.empty() ? "address by permanent session identity"
                              : "send to " + cont_text + " or permanent identity " + it->second);
        return res;
    }

    // 6. Unknown name: refuse with nearest candidates (#1016 §2.8).
    const auto cand = nearest_candidates(state, low);
    std::string fix = "check live AIs and sessions with who";
    if (!cand.empty()) {
        fix = "did you mean: ";
        for (std::size_t i = 0; i < cand.size(); ++i) {
            if (i > 0) fix += ", ";
            fix += cand[i];
        }
    }
    res.error = Status::Refused("unknown_recipient", "no AI or session named '" + std::string(raw_to) + "'", fix);
    return res;
}

} // namespace nexus::app::bus
