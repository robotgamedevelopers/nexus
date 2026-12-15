// nexus application, layer A7: nexus_registry and nexus_config, nova-config inside nexus (v1 parity, registry_tool.h).
#include "app/broker/registry_tool.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdio>
#include <map>
#include <set>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::broker {
namespace {

bool has_nul(std::string_view s) { return s.find('\0') != std::string_view::npos; }

bool has_ctrl_or_nul(std::string_view s) {
    for (const unsigned char c : s) if (c < 0x20u || c == 0x7Fu) return true;
    return false;
}

bool starts_with(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.substr(0, p.size()) == p; }

// v1 grantIdentifier: ^[a-zA-Z0-9][a-zA-Z0-9._-]{0,127}$
bool grant_identifier(std::string_view s) {
    if (s.empty() || s.size() > 128) return false;
    auto alnum = [](unsigned char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); };
    if (!alnum(static_cast<unsigned char>(s.front()))) return false;
    for (const unsigned char c : s) if (!alnum(c) && c != '.' && c != '_' && c != '-') return false;
    return true;
}

std::string find_env_val(const std::vector<std::string>& env, std::string_view key) {
    for (const std::string& e : env) {
        const auto eq = e.find('=');
        if (eq != std::string::npos && std::string_view(e.data(), eq) == key) {
            std::string val = e.substr(eq + 1);
            if (!has_ctrl_or_nul(val)) return val;
        }
    }
    return {};
}

// v1 serverFlag: ^--?(pg|actor|output)(=|$). Go's flag package takes one dash or two, with or without "=".
bool server_flag(std::string_view a) {
    if (!starts_with(a, "-")) return false;
    a.remove_prefix(starts_with(a, "--") ? 2 : 1);
    for (std::string_view f : {"pg", "actor", "output"}) {
        if (starts_with(a, f) && (a.size() == f.size() || a[f.size()] == '=')) return true;
    }
    return false;
}

bool plain(std::string_view v) { return !v.empty() && v.front() != '-'; }

// The kinds of row nova-config keeps (its manual, tools/toolkit/assets/help.json).
const std::set<std::string, std::less<>>& registry_kinds() {
    static const std::set<std::string, std::less<>> k = {"machine", "service", "friend", "harness", "provider", "model", "rented"};
    return k;
}

// The fields each kind's add and set take (v1 tools/config/rows.go kinds, fields and extra).
bool kind_has_field(std::string_view kind, std::string_view field) {
    static const std::map<std::string, std::set<std::string, std::less<>>, std::less<>> f = {
        {"machine", {"address", "public", "user", "os", "arch", "cores", "roles", "routes", "runners", "runner_scopes",
                     "windows_runners", "windows_admin_runners", "runner_env", "note"}},
        {"service", {"machine", "argv", "seat", "keys", "every", "keepalive", "enabled", "env", "log"}},
        {"harness", {"display_name"}},
        {"friend", {"harness", "model", "pronouns", "note", "enabled", "width", "tiers"}},
        {"provider", {"url", "api", "key", "models_url", "balance_url", "concurrency", "note", "enabled"}},
        {"model", {"harness", "price_in", "price_out", "price_cache_read", "machine", "note", "enabled"}},
        {"rented", {"provider", "provider_id", "market", "spot_request", "address", "user", "price", "price_from",
                    "purpose", "rented_by", "rented_at", "return_by"}},
    };
    const auto it = f.find(kind);
    return it != f.end() && it->second.count(field) > 0;
}

// Go's encoding/json words for a document that does not start as JSON (v1 parsed the inventory with it).
std::string go_json_error(std::string_view t, const std::string& ours) {
    if (t.empty()) return "unexpected end of JSON input";
    const unsigned char c = static_cast<unsigned char>(t.front());
    if (std::string_view("{[\"-0123456789tfn").find(static_cast<char>(c)) == std::string_view::npos) {
        std::string q;
        if (c == '\'') q = "'\\''";
        else if (c == '"') q = "'\"'";
        else if (c >= 0x20 && c < 0x7f) q = std::string("'") + static_cast<char>(c) + "'";
        else {
            char buf[16];
            std::snprintf(buf, sizeof buf, "'\\x%02x'", c);
            q = buf;
        }
        return "invalid character " + q + " looking for beginning of value";
    }
    return ours;
}

std::string json_quote(const std::string& s) { return dump_json(JsonValue::make_string(s)); }

std::string json_array(const std::vector<std::string>& v) {
    std::string out = "[";
    for (std::size_t i = 0; i < v.size(); ++i) out += (i ? "," : "") + json_quote(v[i]);
    return out + "]";
}

std::string join(const std::vector<std::string>& v, std::string_view sep) {
    std::string out;
    for (std::size_t i = 0; i < v.size(); ++i) { if (i) out += sep; out += v[i]; }
    return out;
}

// v1 capabilities.WayOut: the end of every capability refusal nexus gives an AI.
std::string way_out(const std::string& how, const std::string& what) {
    return "the person, or the AI marked admin in ais.json, grants it by " + how + "; ask for it with nexus_bus_send "
           "to the admin AI, or ask the person in your tab, naming " + what + " and what you need it for";
}

const std::string kRegistryRefused =
    "nova-config: without the admin mark an AI runs help, schema, inventory [--list | --host <name> | --group <name> | --hosts <a,b>], "
    "history [<kind> [<name>]] [--since <t>] [--max <n>] [--json], <kind> list [--json], <kind> show <name> [--json], "
    "and with its capability registry.<kind>.<op> <kind> add|set|remove <name> [--<field> <value>]... [--reason <line>] [--dry-run]; " +
    way_out("adding the line \"<your AI name> registry.<kind>.<op>\" to the server's tool-grants", "the capability");

// v1 errWatchStreams (Emma, 2026-12-02): a streaming call ran to its timeout and held the calls made beside it.
const std::string kWatchStreams =
    "nova-config: friend watch streams until it is stopped, and a tool call answers once, so nexus_registry refuses it. "
    "Read the AIs now with nexus_registry [\"friend\", \"list\"] (or [\"friend\", \"show\", <name>]), again when you need to see a change";

// v1 registryGrant: what nova-config args need from an AI that is not the admin. Returns false with why for a call
// it may not make at all; grant is "" for a read, registry.<kind>.<op> for a write.
bool registry_grant(const std::vector<std::string>& args, std::string& grant, std::string& why) {
    grant.clear();
    if (args.empty()) { why = kRegistryRefused; return false; }
    const std::vector<std::string> rest(args.begin() + 1, args.end());
    const std::string& verb = args[0];
    if (verb == "help") {
        if (rest.size() <= 2 && std::all_of(rest.begin(), rest.end(), [](const std::string& v) { return plain(v); })) return true;
        why = kRegistryRefused; return false;
    }
    if (verb == "schema") {
        if (rest.empty()) return true;
        why = kRegistryRefused; return false;
    }
    if (verb == "inventory") {
        if (rest.empty() || (rest.size() == 1 && rest[0] == "--list") ||
            (rest.size() == 2 && (rest[0] == "--host" || rest[0] == "--group" || rest[0] == "--hosts") && plain(rest[1]))) return true;
        why = kRegistryRefused; return false;
    }
    if (verb == "history") {
        int words = 0;
        for (std::size_t i = 0; i < rest.size(); ++i) {
            const std::string& a = rest[i];
            if (a == "--json") continue;
            if ((a == "--since" || a == "--max") && i + 1 < rest.size() && plain(rest[i + 1])) { ++i; continue; }
            if (starts_with(a, "--since=") || starts_with(a, "--max=")) continue;
            if (plain(a) && words < 2) { ++words; continue; }
            why = kRegistryRefused; return false;
        }
        return true;
    }
    if (!registry_kinds().count(verb) || rest.empty()) { why = kRegistryRefused; return false; }
    const std::string& op = rest[0];
    const std::vector<std::string> more(rest.begin() + 1, rest.end());
    if (op == "list" && (more.empty() || (more.size() == 1 && more[0] == "--json"))) return true;
    if (op == "show" && ((more.size() == 1 && plain(more[0])) || (more.size() == 2 && plain(more[0]) && more[1] == "--json"))) return true;
    if (op == "watch" && verb == "friend" && more.empty()) return true;
    if ((op == "add" || op == "set" || op == "remove") && !more.empty() && plain(more[0])) {
        grant = "registry." + verb + "." + op;
        return true;
    }
    why = kRegistryRefused;
    return false;
}

const std::set<std::string_view>& identity_keys() {
    static const std::set<std::string_view> k = {"as", "from", "ai", "ai_name", "caller", "caller_ai", "account",
                                                 "owner", "is_admin", "admin", "session_id", "actor", "pg", "output"};
    return k;
}

bool check_keys(const JsonValue& a, const std::set<std::string_view>& allowed, std::string& why) {
    if (!a.is_object()) { why = "arguments must be a JSON object"; return false; }
    for (const auto& kv : a.object_val) {
        if (identity_keys().count(kv.first)) {
            why = "REFUSED: forbidden identity/credential selector key '" + kv.first + "'; caller identity is bound by server session";
            return false;
        }
        if (!allowed.count(kv.first)) { why = "unknown argument key '" + kv.first + "'"; return false; }
    }
    return true;
}

// What nexus adds to the bridge's environment for nova-config: the actor every write is recorded under (the caller,
// never an argument) and the registry's address and password as the engine holds them (v1: NOVA_PG_DSN, and
// NOVA_PG_PASSWORD from the server login's store).
std::vector<std::string> nova_config_env(const CallerContext& caller, const std::vector<std::string>& inherited) {
    std::vector<std::string> env{"NOVA_ACTOR=" + caller.ai_name};
    for (const char* k : {"NOVA_PG_DSN", "NOVA_PG_PASSWORD"}) {
        const std::string v = find_env_val(inherited, k);
        if (!v.empty()) env.push_back(std::string(k) + "=" + v);
    }
    return env;
}

std::string action_words(const std::vector<std::string>& args) {
    std::vector<std::string> w;
    for (const std::string& a : args) {
        if (!plain(a) || w.size() == 2) break;
        w.push_back(a);
    }
    return join(w, " ");
}

// ---- inventory (v1 registry_inventory.go) ----

constexpr std::size_t kSummaryHostsShown = 40;

struct InventoryDoc {
    std::map<std::string, std::vector<std::string>> groups;
    std::vector<std::string> order;                // sorted
    std::map<std::string, JsonValue> hostvars;
};

bool parse_inventory(const std::string& full, InventoryDoc& d, std::string& why) {
    auto bad = [&](const std::string& w) {
        why = "nexus_registry: nova-config's inventory is not the JSON nexus expects (" + w +
              "); ask for the whole of it with args [\"inventory\", \"--list\"]";
        return false;
    };
    JsonValue raw;
    std::string perr;
    std::string_view t(full);
    while (!t.empty() && (t.front() == ' ' || t.front() == '\n' || t.front() == '\t' || t.front() == '\r')) t.remove_prefix(1);
    while (!t.empty() && (t.back() == ' ' || t.back() == '\n' || t.back() == '\t' || t.back() == '\r')) t.remove_suffix(1);
    if (!parse_json(t, raw, perr, false, 64u * 1024u * 1024u)) return bad(go_json_error(t, perr));
    if (!raw.is_object()) return bad("not an object");
    for (const auto& kv : raw.object_val) {
        if (kv.first == "_meta") {
            if (!kv.second.is_object()) return bad("_meta: not an object");
            if (const JsonValue* hv = kv.second.find("hostvars")) {
                if (!hv->is_object() && !hv->is_null()) return bad("_meta: hostvars is not an object");
                if (hv->is_object()) for (const auto& h : hv->object_val) d.hostvars[h.first] = h.second;
            }
            continue;
        }
        if (!kv.second.is_object() && !kv.second.is_null()) return bad("group " + kv.first + ": not an object");
        std::vector<std::string> hosts;
        if (kv.second.is_object()) {
            if (const JsonValue* hs = kv.second.find("hosts")) {
                if (!hs->is_array() && !hs->is_null()) return bad("group " + kv.first + ": hosts is not an array");
                for (const JsonValue& h : hs->array_val) {
                    if (!h.is_string()) return bad("group " + kv.first + ": a host is not a string");
                    hosts.push_back(h.string_val);
                }
            }
        }
        d.groups[kv.first] = std::move(hosts);
        d.order.push_back(kv.first);
    }
    std::sort(d.order.begin(), d.order.end());
    d.order.erase(std::unique(d.order.begin(), d.order.end()), d.order.end());
    return true;
}

std::vector<std::string> host_names(const InventoryDoc& d) {
    std::set<std::string> all;
    for (const auto& h : d.hostvars) all.insert(h.first);
    for (const auto& g : d.groups) all.insert(g.second.begin(), g.second.end());
    return {all.begin(), all.end()};
}

// Go's json.MarshalIndent(v, "", "  ") shape.
void indent_json(const JsonValue& v, int depth, std::string& out) {
    const std::string pad(static_cast<std::size_t>(depth + 1) * 2, ' '), close(static_cast<std::size_t>(depth) * 2, ' ');
    if (v.is_object()) {
        if (v.object_val.empty()) { out += "{}"; return; }
        out += "{\n";
        for (std::size_t i = 0; i < v.object_val.size(); ++i) {
            out += pad + json_quote(v.object_val[i].first) + ": ";
            indent_json(v.object_val[i].second, depth + 1, out);
            out += (i + 1 < v.object_val.size()) ? ",\n" : "\n";
        }
        out += close + "}";
    } else if (v.is_array()) {
        if (v.array_val.empty()) { out += "[]"; return; }
        out += "[\n";
        for (std::size_t i = 0; i < v.array_val.size(); ++i) {
            out += pad;
            indent_json(v.array_val[i], depth + 1, out);
            out += (i + 1 < v.array_val.size()) ? ",\n" : "\n";
        }
        out += close + "]";
    } else {
        out += dump_json(v);
    }
}

// The inventory with the named groups, each holding only the hosts keep allows, and the variables of the hosts that
// remain: nova-config's own shape, keys in Go's sorted order.
template <typename Keep>
std::string subset(const InventoryDoc& d, const std::vector<std::string>& groups, Keep keep) {
    std::map<std::string, JsonValue> out;
    std::map<std::string, JsonValue> vars;
    for (const std::string& g : groups) {
        JsonValue hs = JsonValue::make_array();
        const auto it = d.groups.find(g);
        if (it != d.groups.end()) {
            for (const std::string& h : it->second) {
                if (!keep(h)) continue;
                hs.array_val.push_back(JsonValue::make_string(h));
                if (const auto hv = d.hostvars.find(h); hv != d.hostvars.end()) vars[h] = hv->second;
            }
        }
        if (!hs.array_val.empty() || groups.size() == 1) {
            JsonValue go = JsonValue::make_object();
            go.set("hosts", std::move(hs));
            out[g] = std::move(go);
        }
    }
    JsonValue hostvars = JsonValue::make_object();
    for (auto& kv : vars) hostvars.object_val.emplace_back(kv.first, std::move(kv.second));
    JsonValue meta = JsonValue::make_object();
    meta.set("hostvars", std::move(hostvars));
    out["_meta"] = std::move(meta);
    JsonValue top = JsonValue::make_object();
    for (auto& kv : out) top.object_val.emplace_back(kv.first, std::move(kv.second));
    std::string text;
    indent_json(top, 0, text);
    return text + "\n";
}

// v1 capabilities.HintCall: the nexus_* call for `nova-<family> <rest>`, or false.
bool hint_call(const std::string& family, const std::string& rest, std::string& call) {
    if (rest.find_first_of("|;&$`'\"\\") != std::string::npos) return false;
    std::vector<std::string> words, kept;
    for (std::size_t i = 0; i < rest.size();) {
        while (i < rest.size() && (rest[i] == ' ' || rest[i] == '\t' || rest[i] == '\r' || rest[i] == '\v' || rest[i] == '\f')) ++i;
        std::size_t j = i;
        while (j < rest.size() && !(rest[j] == ' ' || rest[j] == '\t' || rest[j] == '\r' || rest[j] == '\v' || rest[j] == '\f')) ++j;
        if (j > i) words.push_back(rest.substr(i, j - i));
        i = j;
    }
    for (std::size_t i = 0; i < words.size(); ++i) {
        const std::string& w = words[i];
        if (w == "--as" || w == "--actor" || w == "--pg") { ++i; continue; }
        if (starts_with(w, "--as=") || starts_with(w, "--actor=") || starts_with(w, "--pg=")) continue;
        kept.push_back(w);
    }
    if (kept.empty()) return false;
    auto with_args = [&](const char* tool) {
        std::string s = std::string(tool) + " {\"action\":" + json_quote(kept[0]);
        if (kept.size() > 1) s += ",\"args\":" + json_array(std::vector<std::string>(kept.begin() + 1, kept.end()));
        return s + "}";
    };
    if (family == "sprint") { call = with_args("nexus_sprint"); return true; }
    if (family == "fleet") { call = with_args("nexus_fleet"); return true; }
    if (family == "sandbox") {
        if (kept.size() != 1) return false;
        call = "nexus_sandbox {\"action\":" + json_quote(kept[0]) + "}";
        return true;
    }
    if (family == "config") { call = "nexus_registry {\"args\":" + json_array(kept) + "}"; return true; }
    return false;
}

// One line: v1's hint regex (?m)(^|[ (;,])((?:next|run): )nova-(sprint|sandbox|fleet|config) ([^\n]*)$, first match.
std::string hint_line(const std::string& line) {
    for (std::size_t p = 0; p < line.size(); ++p) {
        if (p > 0 && std::string_view(" (;,").find(line[p - 1]) == std::string_view::npos) continue;
        const std::string_view at(line.data() + p, line.size() - p);
        std::size_t lead = 0;
        if (starts_with(at, "next: ")) lead = 6;
        else if (starts_with(at, "run: ")) lead = 5;
        else continue;
        const std::string_view after = at.substr(lead);
        if (!starts_with(after, "nova-")) continue;
        for (const char* fam : {"sprint", "sandbox", "fleet", "config"}) {
            const std::string_view f(fam);
            const std::string_view tail = after.substr(5);
            if (!starts_with(tail, f) || tail.size() <= f.size() || tail[f.size()] != ' ') continue;
            const std::string rest(tail.substr(f.size() + 1));
            std::string call;
            if (!hint_call(std::string(f), rest, call)) return line;   // matched, not mappable: left as it is
            return line.substr(0, p) + std::string(at.substr(0, lead)) + call;
        }
    }
    return line;
}

}  // namespace

bool tool_grants_allow(const std::string& path, const std::string& ai, const std::string& capability) {
    if (path.empty() || !grant_identifier(ai)) return false;
#if defined(_WIN32)
    (void)capability;
    return false;
#else
    const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || (st.st_mode & 0077) != 0 || st.st_uid != ::geteuid() ||
        st.st_nlink != 1) {
        ::close(fd);
        return false;
    }
    std::string raw;
    char buf[4096];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0) { ::close(fd); return false; }
        if (n == 0) break;
        raw.append(buf, static_cast<std::size_t>(n));
        if (raw.size() > 65536) { ::close(fd); return false; }
    }
    ::close(fd);
    bool allow = false;
    std::size_t i = 0;
    while (i <= raw.size()) {
        std::size_t nl = raw.find('\n', i);
        if (nl == std::string::npos) nl = raw.size();
        std::vector<std::string> fields;
        for (std::size_t k = i; k < nl;) {
            while (k < nl && std::isspace(static_cast<unsigned char>(raw[k]))) ++k;
            std::size_t e = k;
            while (e < nl && !std::isspace(static_cast<unsigned char>(raw[e]))) ++e;
            if (e > k) fields.push_back(raw.substr(k, e - k));
            k = e;
        }
        i = nl + 1;
        if (fields.empty() || fields[0].front() == '#') continue;
        if (fields.size() != 2 || !grant_identifier(fields[0]) || !grant_identifier(fields[1])) return false;
        if (fields[0] == ai && fields[1] == capability) allow = true;
    }
    return allow;
#endif
}

std::string tool_grants_path(const std::string& server_dir, const std::vector<std::string>& inherited_env) {
    if (!server_dir.empty()) return server_dir + "/tool-grants";
    return default_tool_grants_path(inherited_env);
}

std::string default_tool_grants_path(const std::vector<std::string>& inherited_env) {
    const std::string home = find_env_val(inherited_env, "HOME");
    if (home.empty() || home.front() != '/') return {};
    return home + "/.nexus/server/tool-grants";
}

std::string capability_refusal(const std::string& grants_path, const std::string& ai, const std::string& capability) {
    std::string who = ai, line = ai + " " + capability;
    if (ai.empty()) { who = "this AI"; line = "<your AI name> " + capability; }
    const std::string where = grants_path.empty() ? std::string("the server's tool-grants") : grants_path;
    return "requires the " + capability + " capability, which " + who + " does not hold; " +
           way_out("adding the line \"" + line + "\" to " + where, capability);
}

std::string registry_permit(const std::vector<std::string>& args, bool admin, const std::string& ai,
                            const GrantCheck& granted, const std::string& grants_path, std::string* grant_out) {
    if (grant_out) grant_out->clear();
    if (args.size() >= 2 && args[0] == "friend" && args[1] == "watch") return kWatchStreams;
    // Set by nexus for every AI, the admin too: the actor a write is recorded under is the caller, never a word of it.
    for (const std::string& a : args) {
        if (server_flag(a)) return "nova-config: --pg, --actor and --output are set by nexus, never by an AI";
    }
    std::string grant, why;
    const bool known = registry_grant(args, grant, why);
    if (grant_out) *grant_out = grant;
    if (admin) return {};
    if (!known) return why;
    if (!grant.empty() && (!granted || !granted(ai, grant))) {
        return "nova-config: " + args[0] + " " + args[1] + " " + capability_refusal(grants_path, ai, grant);
    }
    return {};
}

NovaConfigPlan plan_registry_call(const CallerContext& caller, const JsonValue& arguments, const GrantCheck& granted,
                                  const std::string& grants_path, const std::vector<std::string>& inherited_env) {
    NovaConfigPlan plan;
    static const std::set<std::string_view> allowed = {"args", "timeoutSeconds"};
    if (!check_keys(arguments, allowed, plan.refusal)) return plan;
    const JsonValue* av = arguments.find("args");
    if (av == nullptr || !av->is_array() || av->array_val.empty()) {
        plan.refusal = "nova-config: give its arguments in args, e.g. [\"machine\", \"list\"]";
        return plan;
    }
    for (const JsonValue& v : av->array_val) {
        if (!v.is_string() || has_nul(v.string_val)) {
            plan.refusal = "nexus_registry: every arg must be a string without NUL";
            return plan;
        }
        plan.args.push_back(v.string_val);
    }
    if (const JsonValue* tv = arguments.find("timeoutSeconds")) {
        if (!tv->is_int() || tv->int_val < 1) {
            plan.refusal = "timeoutSeconds is a whole number of seconds, at least 1";
            return plan;
        }
        plan.timeout_seconds = tv->int_val > INT_MAX ? INT_MAX : static_cast<int>(tv->int_val);
    }
    const bool admin = caller.is_admin && !caller.is_child;
    plan.refusal = registry_permit(plan.args, admin, caller.ai_name, granted, grants_path, &plan.grant);
    if (!plan.refusal.empty()) return plan;
    plan.writes = !plan.grant.empty() ||
                  (plan.args.size() >= 2 && (plan.args[1] == "add" || plan.args[1] == "set" || plan.args[1] == "remove"));
    plan.action = action_words(plan.args);
    // inventory, --group and --hosts are answered from nova-config's whole inventory (registry_inventory.go).
    if (plan.args[0] == "inventory") {
        if (plan.args.size() == 1) plan.shape = InventoryShape::summary;
        else if (plan.args.size() == 3 && plan.args[1] == "--group") plan.shape = InventoryShape::group;
        else if (plan.args.size() == 3 && plan.args[1] == "--hosts") plan.shape = InventoryShape::hosts;
        if (plan.shape != InventoryShape::none) {
            if (plan.args.size() == 3) plan.shape_arg = plan.args[2];
            plan.args = {"inventory", "--list"};
        }
    }
    plan.env = nova_config_env(caller, inherited_env);
    plan.ok = true;
    return plan;
}

NovaConfigPlan plan_config_call(const CallerContext& caller, const JsonValue& arguments, const GrantCheck& granted,
                                const std::string& grants_path, const std::vector<std::string>& inherited_env) {
    NovaConfigPlan plan;
    plan.timeout_seconds = 15;   // v1 tools.json nexus_config timeoutSeconds
    static const std::set<std::string_view> allowed = {"action", "kind", "name", "fields", "reason", "since", "limit",
                                                       "after", "waitSeconds", "dryRun", "runId"};
    if (!check_keys(arguments, allowed, plan.refusal)) return plan;
    // v1 tools/config/call.go configActions, word for word.
    static const std::string invalid =
        "invalid config arguments: action is <kind> list|show|add|set|remove (kind machine, service, friend, harness, "
        "model, provider or rented; name the row in name, a write's fields in fields), history (kind and name narrow "
        "it), inventory (name: one host), friend watch, or fleet targets|rented|commit-guard|apply|status|cancel; "
        "fields, reason and dryRun go only with add, set or remove";
    auto str = [&](const char* key, std::string& out) -> bool {
        const JsonValue* v = arguments.find(key);
        if (v == nullptr) return true;
        if (!v->is_string() || has_ctrl_or_nul(v->string_val)) return false;
        out = v->string_val;
        return true;
    };
    std::string action, kind, name, reason, since, run_id;
    if (!str("action", action) || !str("kind", kind) || !str("name", name) || !str("reason", reason) ||
        !str("since", since) || !str("runId", run_id) || action.empty()) {
        plan.refusal = invalid;
        return plan;
    }
    bool dry_run = false;
    if (const JsonValue* v = arguments.find("dryRun")) {
        if (!v->is_bool()) { plan.refusal = invalid; return plan; }
        dry_run = v->bool_val;
    }
    std::int64_t limit = -1;
    if (const JsonValue* v = arguments.find("limit")) {
        if (!v->is_int() || v->int_val < 0) { plan.refusal = invalid; return plan; }
        limit = v->int_val;
    }
    std::vector<std::pair<std::string, std::string>> fields;
    if (const JsonValue* v = arguments.find("fields")) {
        if (!v->is_object()) { plan.refusal = invalid; return plan; }
        for (const auto& kv : v->object_val) {
            const bool word = !kv.first.empty() && std::all_of(kv.first.begin(), kv.first.end(), [](char c) {
                return (c >= 'a' && c <= 'z') || c == '_';
            });
            if (!word || !kv.second.is_string() || has_nul(kv.second.string_val)) { plan.refusal = invalid; return plan; }
            fields.emplace_back(kv.first, kv.second.string_val);
        }
        std::sort(fields.begin(), fields.end());
    }

    // v1 call.go: the watch cursor is checked before anything else.
    {
        const JsonValue* after = arguments.find("after");
        const JsonValue* wait = arguments.find("waitSeconds");
        const bool bad_after = after != nullptr && (!after->is_int() || after->int_val < 0);
        const bool bad_wait = wait != nullptr && (!wait->is_int() || wait->int_val < 0 || wait->int_val > 8);
        const bool cursor = after != nullptr || (wait != nullptr && wait->is_int() && wait->int_val != 0);
        if (bad_after || bad_wait || (cursor && action != "friend watch")) {
            plan.refusal = "invalid watch cursor";
            return plan;
        }
    }
    if (action == "friend watch") {
        plan.refusal = "nova-config: friend watch streams until it is stopped, and a tool call answers once, so nexus_config "
                       "refuses it. Read the AIs now with nexus_config {\"action\":\"friend list\"} (or \"friend show\" with "
                       "name), again when you need to see a change";
        return plan;
    }
    if (starts_with(action, "fleet ")) {
        plan.refusal = "nexus_config " + action + " is not in nexus v2 yet: in v1 it ran on nexus's own fleet-config store. "
                       "Plays run through nexus_fleet; the registry's rows are nexus_config <kind> list|show and nexus_registry";
        return plan;
    }

    std::vector<std::string> args;
    std::string op;
    if (action == "inventory") {
        args = {"inventory"};
        if (!name.empty()) {
            if (!plain(name)) { plan.refusal = invalid; return plan; }
            args.insert(args.end(), {"--host", name});
        } else {
            args.push_back("--list");
        }
    } else if (action == "history") {
        args = {"history"};
        if (!kind.empty()) {
            if (!registry_kinds().count(kind)) { plan.refusal = invalid; return plan; }
            args.push_back(kind);
        }
        if (!name.empty()) {
            if (kind.empty() || !plain(name)) { plan.refusal = invalid; return plan; }
            args.push_back(name);
        }
        args.push_back("--json");
        if (!since.empty()) args.insert(args.end(), {"--since", since});
        if (limit >= 0) args.insert(args.end(), {"--max", std::to_string(limit)});
    } else {
        const std::size_t sp = action.find(' ');
        if (sp == std::string::npos) { plan.refusal = invalid; return plan; }
        const std::string k = action.substr(0, sp);
        op = action.substr(sp + 1);
        if (!registry_kinds().count(k) || (op != "list" && op != "show" && op != "add" && op != "set" && op != "remove")) {
            plan.refusal = invalid;
            return plan;
        }
        for (const auto& f : fields) {
            if (op == "remove" || !kind_has_field(k, f.first)) { plan.refusal = invalid; return plan; }
        }
        args = {k, op};
        if (!name.empty()) {
            if (!plain(name)) { plan.refusal = invalid; return plan; }
            args.push_back(name);
        }
    }
    const bool write = op == "add" || op == "set" || op == "remove";
    if (!write && (!fields.empty() || dry_run || !reason.empty())) { plan.refusal = invalid; return plan; }
    if (op == "remove" && !fields.empty()) { plan.refusal = invalid; return plan; }
    if (write) {
        for (const auto& f : fields) args.push_back("--" + f.first + "=" + f.second);
        if (!reason.empty()) args.insert(args.end(), {"--reason", reason});
        if (dry_run) args.push_back("--dry-run");
    } else if (op == "list" || op == "show") {
        args.push_back("--json");
    }

    const bool admin = caller.is_admin && !caller.is_child;
    plan.refusal = registry_permit(args, admin, caller.ai_name, granted, grants_path, &plan.grant);
    if (!plan.refusal.empty()) return plan;
    if (!run_id.empty()) { plan.refusal = "runId only applies to fleet jobs"; return plan; }
    plan.writes = write;
    plan.action = action;
    // nexus sets the actor after the permit, which refuses an AI's own --actor.
    if (write) args.insert(args.begin() + static_cast<std::ptrdiff_t>(name.empty() ? 2 : 3), {"--actor", caller.ai_name});
    plan.args = std::move(args);
    plan.env = nova_config_env(caller, inherited_env);
    plan.ok = true;
    return plan;
}

std::string inventory_summary(const std::string& full, std::string& why) {
    InventoryDoc d;
    if (!parse_inventory(full, d, why)) return {};
    std::string b = "inventory (summary): " + std::to_string(host_names(d).size()) + " hosts in " +
                    std::to_string(d.order.size()) + " groups. The full JSON is [\"inventory\", \"--list\"] (large); "
                    "[\"inventory\", \"--group\", <group>] or [\"inventory\", \"--hosts\", \"a,b\"] answers with those hosts' "
                    "variables; [\"inventory\", \"--host\", <name>] is one host.\n";
    for (const std::string& g : d.order) {
        const std::vector<std::string>& hs = d.groups[g];
        std::vector<std::string> shown = hs;
        std::string more;
        if (hs.size() > kSummaryHostsShown) {
            shown.assign(hs.begin(), hs.begin() + kSummaryHostsShown);
            more = " ... +" + std::to_string(hs.size() - kSummaryHostsShown) + " more";
        }
        b += g + " (" + std::to_string(hs.size()) + "): " + join(shown, ", ") + more + "\n";
    }
    return b;
}

std::string inventory_group(const std::string& full, const std::string& group, std::string& why) {
    InventoryDoc d;
    if (!parse_inventory(full, d, why)) return {};
    if (!d.groups.count(group)) {
        why = "nexus_registry: inventory has no group " + json_quote(group) + "; its groups are " + join(d.order, ", ");
        return {};
    }
    return subset(d, {group}, [](const std::string&) { return true; });
}

std::string inventory_hosts(const std::string& full, const std::vector<std::string>& want, std::string& why) {
    InventoryDoc d;
    if (!parse_inventory(full, d, why)) return {};
    const std::vector<std::string> known = host_names(d);
    for (const std::string& h : want) {
        if (!std::binary_search(known.begin(), known.end(), h)) {
            why = "nexus_registry: inventory has no host " + json_quote(h) + "; its hosts are " + join(known, ", ");
            return {};
        }
    }
    return subset(d, d.order, [&](const std::string& h) { return std::find(want.begin(), want.end(), h) != want.end(); });
}

std::string nova_config_hints(const std::string& text) {
    if (text.find("nova-") == std::string::npos) return text;
    std::string out;
    std::size_t i = 0;
    while (i <= text.size()) {
        std::size_t nl = text.find('\n', i);
        const bool last = nl == std::string::npos;
        if (last) nl = text.size();
        out += hint_line(text.substr(i, nl - i));
        if (last) break;
        out += '\n';
        i = nl + 1;
    }
    return out;
}

std::string finish_nova_config_output(const NovaConfigPlan& plan, std::string text, bool& ok) {
    text = nova_config_hints(text);
    if (plan.shape == InventoryShape::none || !ok) return text;
    std::string why, shaped;
    switch (plan.shape) {
        case InventoryShape::summary: shaped = inventory_summary(text, why); break;
        case InventoryShape::group: shaped = inventory_group(text, plan.shape_arg, why); break;
        case InventoryShape::hosts: {
            std::vector<std::string> hosts;
            std::size_t s = 0;
            for (;;) {
                const std::size_t c = plan.shape_arg.find(',', s);
                hosts.push_back(plan.shape_arg.substr(s, c == std::string::npos ? std::string::npos : c - s));
                if (c == std::string::npos) break;
                s = c + 1;
            }
            shaped = inventory_hosts(text, hosts, why);
            break;
        }
        case InventoryShape::none: break;
    }
    if (!why.empty()) {
        ok = false;
        return why;
    }
    return shaped;
}

}  // namespace nexus::app::broker
