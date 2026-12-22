// The one production path by which a script capability is given and taken back (row 5.9, t-sp-grant-path).
//
// capability.grant, capability.revoke and capability.list arrive on a connection, and the caller is the one that
// connection bound (the person's own link binds the owner; a driver credential binds its seat). Nothing in the request
// names who is asking.
//
//   - The owner may change anyone's grant on the roster, its own too: that is how the owner comes to hold
//     sprint.coordinate or a registry.<kind>.<op> grant.
//   - An AI marked admin in ais.json may change the grant of an AI not marked admin: never its own, never another
//     admin's (two admins would otherwise grant each other what neither may grant itself), never the owner's, and
//     never the "admin" grant, which covers every other.
//   - Any other caller may change none.
//   - A name no longer on the roster keeps its rows (security records are never deleted silently); only the owner
//     may revoke them, nobody may grant to such a name, and capability.list marks them "on_roster": false.
//
// These limits bind requests through the engine. The admin AI runs unwalled as the server's own login, so at the
// level of the operating system it can do whatever the owner can; the limits keep an admin AI's ordinary requests
// honest, they are not a wall against it.
//
// Grants are rows of the store kind "engine_grant", key "<actor>:<grant>", value "1 <by>" (held) or "0 <by>"
// (revoked), where <by> is the caller that wrote it. The store gives each write of a row the next sequence number
// as its version. A revoke writes a revoked row and never erases, so a row's version only grows. Every request names
// the version it was made against (expect: 0 for a row never written); the check and the write are one store
// transaction, and a row that changed since is a conflict that writes nothing. So a request is applied at most once:
// a replay of it, from before or after a revoke, never matches again, and of a grant and a revoke made against the
// same version only the first to commit is applied. A restart cannot fall between the check and the write, nor
// between the row and its version: they are one journal batch.
//
// Nothing caches a grant: has_grant reads the row each time a script is entered and again at each privileged write
// (host_store_commit, sprint_store_cas_tx), all on the engine's one loop. A revoke is refused to every call that
// checks after it commits; a call that checked before it has already finished, because no grant check spans a turn
// of the loop. The grants the server's configuration names (EngineConfig::initial_grants) are written at open only
// where their row is missing, so a restart never undoes a revoke. Every applied grant and revoke is audited
// (capability_changed), as every refusal is (capability_refused). The model is app/engine/models/EngineGrantPath.tla, bound to this code by
// app/tests/engine_grant_path_walk.cpp.
#include "app/engine/engine.h"
#include "app/starlark/json_lite.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace nexus::app::engine {

namespace {

namespace jl = nexus::starlark::detail;

constexpr std::string_view kGrantKind = "engine_grant";
constexpr std::string_view kAdminGrant = "admin";

// v1's grant identifier (tools/capabilities/grants.go grantIdentifier): [a-zA-Z0-9][a-zA-Z0-9._-]{0,127}. It holds
// for both the principal and the capability, so neither can carry the key's ':' separator or a second field.
bool grant_identifier(std::string_view s) {
    if (s.empty() || s.size() > 128) return false;
    for (std::size_t i = 0; i < s.size(); ++i) {
        const auto c = static_cast<unsigned char>(s[i]);
        const bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        if (!alnum && (i == 0 || (c != '.' && c != '_' && c != '-'))) return false;
    }
    return true;
}

std::string field_string(const jl::JsonObject& obj, const char* name) {
    const auto it = obj.find(name);
    const std::string* s = it != obj.end() ? it->second.as_string() : nullptr;
    return s != nullptr ? *s : std::string();
}

std::optional<std::uint64_t> field_version(const jl::JsonObject& obj, const char* name) {
    const auto it = obj.find(name);
    if (it == obj.end()) return std::nullopt;
    const auto* i = std::get_if<std::int64_t>(&it->second.data);
    if (i == nullptr || *i < 0) return std::nullopt;
    return static_cast<std::uint64_t>(*i);
}

store::Bytes row_value(bool held, const std::string& by) {
    const std::string v = std::string(held ? "1" : "0") + " " + by;
    return store::Bytes(v.begin(), v.end());
}

std::string refused(std::string_view why) {
    return "{\"ok\":false,\"error\":" + jl::json_escape("REFUSED: " + std::string(why)) + "}";
}

} // namespace

bool grant_row_held(const store::Bytes& value) {
    return !value.empty() && value[0] == static_cast<std::uint8_t>('1') &&
           (value.size() == 1 || value[1] == static_cast<std::uint8_t>(' '));
}

bool UnifiedServerEngine::may_change_grant(const std::string& caller_ai, const std::string& actor,
                                           const std::string& grant, bool revoke) const {
    if (caller_ai.empty() || roster_owner_.empty()) return false;
    const bool actor_is_owner = actor == roster_owner_;
    bool actor_is_ai = false;
    bool actor_is_admin_ai = false;
    bool caller_is_admin_ai = false;
    for (std::size_t i = 0; i < roster_ais_.size(); ++i) {
        const bool admin = i < roster_is_admin_.size() && roster_is_admin_[i];
        if (roster_ais_[i] == actor) {
            actor_is_ai = true;
            actor_is_admin_ai = admin;
        }
        if (roster_ais_[i] == caller_ai) caller_is_admin_ai = admin;
    }
    if (caller_ai == roster_owner_) return actor_is_owner || actor_is_ai || revoke;
    return caller_is_admin_ai && actor_is_ai && !actor_is_admin_ai && actor != caller_ai && grant != kAdminGrant;
}

bool UnifiedServerEngine::grant_actor_on_roster(const std::string& actor) const {
    if (!roster_owner_.empty() && actor == roster_owner_) return true;
    for (const std::string& name : roster_ais_) {
        if (name == actor) return true;
    }
    return false;
}

core::platform::Status UnifiedServerEngine::seed_initial_grant(const std::string& actor, const std::string& grant) {
    using core::platform::Code;
    if (!store_) return core::platform::Status{Code::closed, 0, "grant_capability: store not open"};
    if (actor.empty() || grant.empty() || actor.find(':') != std::string::npos) {
        return core::platform::Status{Code::invalid, 0, "grant_capability: invalid actor or grant"};
    }
    const std::string key = actor + ":" + grant;
    const store::Status st = store_->transact([&](store::Transaction& tx) -> store::Status {
        if (auto es = tx.expect_version(std::string(kGrantKind), key, 0); !es.is_ok()) return es;
        return tx.put(std::string(kGrantKind), key, row_value(true, "initial_grants"));
    });
    // A row already there, held or revoked, is the owner's word since: it is left as it is.
    if (!st.is_ok() && st.code() != store::Status::Code::Conflict) {
        return core::platform::Status{Code::os, 0, "grant_capability: " + st.message()};
    }
    return core::platform::Status{};
}

std::string UnifiedServerEngine::handle_capability_rpc(const std::string& caller_ai, std::string_view request_json) {
    jl::JsonValue req;
    std::string perr;
    if (!jl::parse_json(request_json, req, perr) || !req.is_object()) return refused("invalid JSON request");
    const auto& obj = *req.as_object();
    const std::string op = field_string(obj, "op");
    if (!store_) return refused(op + ": the store is not open");

    const bool owner = !roster_owner_.empty() && caller_ai == roster_owner_;
    bool admin_ai = false;
    for (std::size_t i = 0; i < roster_ais_.size(); ++i) {
        if (roster_ais_[i] == caller_ai) admin_ai = i < roster_is_admin_.size() && roster_is_admin_[i];
    }

    if (op == "capability.list") {
        if (!owner && !admin_ai) return refused("capability.list is the owner's and the admin AI's");
        std::string rows = "[";
        bool first = true;
        for (const auto& rec : store_->list(std::string(kGrantKind))) {
            const std::size_t colon = rec.key.find(':');
            if (colon == std::string::npos) continue;
            const std::string value(rec.value.begin(), rec.value.end());
            const std::size_t space = value.find(' ');
            const std::string by = space == std::string::npos ? std::string() : value.substr(space + 1);
            if (!first) rows += ",";
            first = false;
            const std::string actor = rec.key.substr(0, colon);
            rows += "{\"actor\":" + jl::json_escape(actor) +
                    ",\"grant\":" + jl::json_escape(rec.key.substr(colon + 1)) +
                    ",\"held\":" + (grant_row_held(rec.value) ? "true" : "false") +
                    ",\"version\":" + std::to_string(rec.version) + ",\"by\":" + jl::json_escape(by) +
                    ",\"on_roster\":" + (grant_actor_on_roster(actor) ? "true" : "false") + "}";
        }
        return "{\"ok\":true,\"grants\":" + rows + "]}";
    }

    const bool grant_op = op == "capability.grant";
    if (!grant_op && op != "capability.revoke") return refused("unknown capability op");
    const std::string actor = field_string(obj, "actor");
    const std::string grant = field_string(obj, "grant");
    if (!grant_identifier(actor) || !grant_identifier(grant)) {
        return refused(op + " needs actor and grant, each 1 to 128 of a-z, A-Z, 0-9, '.', '_' and '-'");
    }
    if (!may_change_grant(caller_ai, actor, grant, !grant_op)) {
        if (jobs_audit_ != nullptr) {
            (void)jobs_audit_->record(jobs::AuditKind::capability_refused, caller_ai.empty() ? "-" : caller_ai, op,
                                      "refused", actor + ":" + grant);
        }
        return refused(op + ": the owner changes any grant on the roster and revokes one off it; an AI marked admin "
                            "changes the grant of an AI not marked admin, never its own, the owner's or admin; " +
                       caller_ai + " may not change " + actor + "'s " + grant);
    }

    const auto expect = field_version(obj, "expect");
    if (!expect) {
        return refused(op + " needs expect: the grant's version from capability.list, 0 if it was never written");
    }

    const std::string key = actor + ":" + grant;
    std::uint64_t committed = 0;
    const store::Status st = store_->transact([&](store::Transaction& tx) -> store::Status {
        if (auto es = tx.expect_version(std::string(kGrantKind), key, *expect); !es.is_ok()) return es;
        return tx.put(std::string(kGrantKind), key, row_value(grant_op, caller_ai));
    }, &committed);
    if (st.code() == store::Status::Code::Conflict) {
        store::Record now;
        const std::uint64_t at = store_->get_into(kGrantKind, key, now) ? now.version : 0;
        return "{\"ok\":false,\"error\":" +
               jl::json_escape("REFUSED: " + op + ": " + key + " changed since version " + std::to_string(*expect) +
                               "; it is at version " + std::to_string(at)) +
               ",\"version\":" + std::to_string(at) + "}";
    }
    if (!st.is_ok()) return "{\"ok\":false,\"error\":" + jl::json_escape(op + ": " + st.message()) + "}";
    if (jobs_audit_ != nullptr) {
        (void)jobs_audit_->record(jobs::AuditKind::capability_changed, caller_ai, op, grant_op ? "granted" : "revoked",
                                  key + "@" + std::to_string(committed));
    }
    return "{\"ok\":true,\"actor\":" + jl::json_escape(actor) + ",\"grant\":" + jl::json_escape(grant) +
           ",\"held\":" + (grant_op ? "true" : "false") + ",\"version\":" + std::to_string(committed) + "}";
}

} // namespace nexus::app::engine
