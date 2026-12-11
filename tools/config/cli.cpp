#include "config.hpp"
#include "capabilities.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <set>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace nexus::config {
namespace {

constexpr const char* kConfigActions =
    "invalid config arguments: action is <kind> list|show|add|set|remove (kind machine, service, "
    "friend, harness, model, provider or rented; name the row in name, a write's fields in fields), history (kind and "
    "name narrow it), inventory (name: one host), friend watch, or fleet targets|rented|commit-guard|apply|status|cancel; "
    "fields, reason and dryRun go only with add, set or remove";

constexpr const char* kNoInventory =
    "nexus's own records hold no machines, so nexus_config has no inventory to give; the fleet's "
    "inventory is the registry's: nexus_registry [\"inventory\"] (a summary), [\"inventory\", \"--host\", <name>] or "
    "[\"inventory\", \"--list\"]";

constexpr const char* kHistoryHint =
    "history takes [<kind> [<name>]] --since <duration|RFC3339> --max <n> --json --pg <dsn>; kinds: "
    "machine, service, friend, harness, provider, model, rented";

constexpr const char* kInventoryHint = "inventory flags: --list, --host <name>, --pg <dsn>";

std::string trim_ws(std::string_view s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return std::string(s.substr(a, b - a));
}

std::string join_strings(const std::vector<std::string>& items, std::string_view sep) {
    std::string out;
    for (size_t i = 0; i < items.size(); ++i) {
        if (i > 0) out.append(sep);
        out += items[i];
    }
    return out;
}

std::string clean_path_dir(std::string p) {
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    const size_t sl = p.rfind('/');
    if (sl == std::string::npos) return ".";
    if (sl == 0) return "/";
    return p.substr(0, sl);
}

std::string clean_path_base(std::string p) {
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    if (p == "/") return "/";
    const size_t sl = p.rfind('/');
    return (sl == std::string::npos) ? p : p.substr(sl + 1);
}

bool wants_help(const std::vector<std::string>& args) {
    for (const auto& a : args) {
        if (a == "--") return false;
        if (a == "-h" || a == "--help") return true;
    }
    return false;
}

enum class FlagKind { Bool, Int, String };

struct FlagDef {
    std::string name;
    FlagKind kind = FlagKind::String;
    std::string value;
    bool visited = false;
};

struct FlagSet {
    std::vector<FlagDef> defs;

    void add_bool(std::string name, bool def) { defs.push_back({std::move(name), FlagKind::Bool, def ? "true" : "false", false}); }
    void add_int(std::string name, int def) { defs.push_back({std::move(name), FlagKind::Int, std::to_string(def), false}); }
    void add_string(std::string name, std::string def) { defs.push_back({std::move(name), FlagKind::String, std::move(def), false}); }

    FlagDef* find(std::string_view name) {
        for (auto& d : defs) {
            if (d.name == name) return &d;
        }
        return nullptr;
    }

    std::string get(std::string_view name) const {
        for (const auto& d : defs) {
            if (d.name == name) return d.value;
        }
        return "";
    }
};

bool parse_go_bool(std::string_view s, bool& out) {
    if (s == "1" || s == "t" || s == "T" || s == "TRUE" || s == "true" || s == "True") { out = true; return true; }
    if (s == "0" || s == "f" || s == "F" || s == "FALSE" || s == "false" || s == "False") { out = false; return true; }
    return false;
}

bool parse_go_int(std::string_view s, int& out) {
    if (s.empty()) return false;
    char* endp = nullptr;
    errno = 0;
    const std::string buf(s);
    const long v = std::strtol(buf.c_str(), &endp, 10);
    if (errno != 0 || endp == nullptr || *endp != '\0' || v < -2147483648LL || v > 2147483647LL) return false;
    out = static_cast<int>(v);
    return true;
}

Status parse_flags(const std::string& verb, const std::string& hint, const std::vector<std::string>& args,
                   FlagSet& fs, std::vector<std::string>& out_words) {
    out_words.clear();
    size_t i = 0;
    while (i < args.size() && (args[i].empty() || args[i][0] != '-')) {
        out_words.push_back(args[i]);
        ++i;
    }
    while (i < args.size()) {
        const std::string& a = args[i];
        if (a.empty() || a[0] != '-' || a == "-") break;
        if (a == "--") {
            ++i;
            break;
        }
        size_t num_minuses = 1;
        if (a.size() >= 2 && a[1] == '-') {
            num_minuses = 2;
            if (a.size() == 2) {
                ++i;
                break;
            }
        }
        std::string name = a.substr(num_minuses);
        if (name.empty() || name[0] == '-' || name[0] == '=') {
            return Status::Usage(verb, hint, "bad flag syntax: " + a);
        }
        bool has_val = false;
        std::string val;
        const size_t eq = name.find('=');
        if (eq != std::string::npos) {
            has_val = true;
            val = name.substr(eq + 1);
            name = name.substr(0, eq);
        }
        FlagDef* fd = fs.find(name);
        if (fd == nullptr) {
            return Status::Usage(verb, hint, "unknown flag --" + name);
        }
        ++i;
        if (fd->kind == FlagKind::Bool) {
            if (has_val) {
                bool b = false;
                if (!parse_go_bool(val, b)) {
                    return Status::Usage(verb, hint, "--" + name + " " + json_quote(val, false) + ": not a valid value");
                }
                fd->value = b ? "true" : "false";
            } else {
                fd->value = "true";
            }
            fd->visited = true;
        } else {
            if (!has_val) {
                if (i >= args.size()) {
                    return Status::Usage(verb, hint, "--" + name + " wants a value");
                }
                val = args[i++];
            }
            if (fd->kind == FlagKind::Int) {
                int iv = 0;
                if (!parse_go_int(val, iv)) {
                    return Status::Usage(verb, hint, "--" + name + " " + json_quote(val, false) + ": not a valid value");
                }
            }
            fd->value = val;
            fd->visited = true;
        }
    }
    while (i < args.size()) {
        out_words.push_back(args[i++]);
    }
    return Status::Ok();
}

int fail_status(const std::string& verb, const Status& err, std::string& stderr_out) {
    if (err.ok()) return 0;
    if (err.kind == ErrKind::Usage) {
        stderr_out += escape_text(err.format_usage()) + "\n";
        return 2;
    }
    stderr_out += "nova-config " + verb + ": " + escape_text(err.msg) + "\n";
    return (err.kind == ErrKind::Refusal) ? 1 : 2;
}

Status run_kind(const Kind& k, const std::string& verb, const std::vector<std::string>& args, const Deps& d,
                std::string& stdout_out) {
    const std::string op = verb.substr(k.name.size() + 1);
    const bool write = (op == "add" || op == "set" || op == "remove");
    const std::string hint = k.fields_line();

    std::string def_actor;
    if (d.getenv_fn) {
        def_actor = d.getenv_fn("NOVA_ACTOR");
        if (def_actor.empty()) def_actor = d.getenv_fn("USER");
        if (def_actor.empty()) def_actor = d.getenv_fn("LOGNAME");
    }

    FlagSet fs;
    fs.add_bool("json", false);
    if (write) {
        fs.add_string("actor", def_actor);
        fs.add_string("reason", "");
        fs.add_bool("dry-run", false);
        if (op != "remove") {
            for (const auto& f : k.fields) fs.add_string(f.name, "");
            for (const auto& f : k.extra) fs.add_string(f.name, "");
        }
    }
    std::vector<std::string> words;
    Status ps = parse_flags(verb, hint, args, fs, words);
    if (!ps.ok()) return ps;

    std::map<std::string, std::string> given;
    auto collect_given = [&](const std::vector<Field>& list) {
        for (const auto& f : list) {
            if (const FlagDef* fd = fs.find(f.name); fd != nullptr && fd->visited) {
                given[f.name] = fd->value;
            }
        }
    };
    collect_given(k.fields);
    collect_given(k.extra);

    if (words.size() > 1) {
        std::vector<std::string> extra(words.begin() + 1, words.end());
        return Status::Usage(verb, hint, "unexpected words " + json_marshal_string_array(extra));
    }
    const std::string name = words.empty() ? "" : words[0];
    if ((op == "list") != name.empty()) {
        return Status::Usage(verb, hint, op == "list" ? "wants no name" : "wants a name");
    }
    const std::string actor = fs.get("actor");
    const std::string reason = fs.get("reason");
    Row after;
    if (write) {
        std::vector<std::string> missing, problems;
        for (const auto& f : k.fields) {
            if (op == "add" && f.required && given.find(f.name) == given.end()) {
                missing.push_back("--" + f.name);
            }
        }
        if (trim_ws(actor).empty()) missing.push_back("--actor");
        if (!missing.empty()) {
            problems.push_back("missing required flag " + join_strings(missing, ", "));
        }
        if (reason.find_first_of("\r\n") != std::string::npos) {
            problems.push_back("--reason wants one line");
        }
        Status rs = Status::Ok();
        if (op == "set" && given.empty()) {
            problems.push_back("no field given to set");
        } else if (op == "add") {
            rs = k.new_row(name, given, after);
        } else if (op == "set") {
            Kind nocheck;
            nocheck.fields = k.fields;
            nocheck.extra = k.extra;
            Row dummy;
            rs = nocheck.merge(Row{}, given, dummy);
        }
        if (!rs.ok()) problems.push_back(rs.msg);
        if (!problems.empty()) {
            return Status::Usage(verb, hint, join_strings(problems, "; "));
        }
    }

    if (d.store == nullptr) return Status::Error("no config store");
    std::vector<Row> rows;
    Status ls = d.store->list(k, rows);
    if (!ls.ok()) return ls;

    Row cur;
    bool found = false;
    for (const auto& r : rows) {
        if (r.name == name) {
            cur = r;
            found = true;
            break;
        }
    }
    if (op == "list") {
        print_rows(stdout_out, k, verb, rows, {}, false, fs.get("json") == "true");
        return Status::Ok();
    }
    if (op != "add" && !found) {
        return Status::Refused(k.name + " " + name + " not found; run: nova-config " + k.name + " list");
    }
    if (op == "show") {
        std::vector<std::string> services;
        if (k.name == "machine") {
            std::vector<Row> svcs;
            Status ss = d.store->list(*find_kind("service"), svcs);
            if (!ss.ok()) return ss;
            for (const auto& l : svcs) {
                auto it = l.f.find("machine");
                if (it != l.f.end() && it->second == name) services.push_back(l.name);
            }
        }
        print_rows(stdout_out, k, verb, {cur}, services, k.name == "machine", fs.get("json") == "true");
        return Status::Ok();
    }

    Row before = cur;
    if (k.name == "rented" && op == "remove") {
        const std::string handles = rent_handles(cur);
        if (!handles.empty()) {
            auto pit = cur.f.find("provider");
            const std::string prov = (pit == cur.f.end()) ? "" : pit->second;
            return Status::Refused("rented " + name + " still has " + handles + " at " + prov +
                                   ", which may bill; return it, which removes this record once each is gone at the provider (or, once each is gone, clear it: nova-config rented set " +
                                   name + " --provider_id '' --spot_request ''); run: nova-fleet rented");
        }
    }
    if (op == "add") {
        before = Row{};
    } else if (op == "set") {
        Status ms = k.merge(cur, given, after);
        if (!ms.ok()) return Status::Refused(ms.msg);
        if (k.name == "rented") {
            Status hf = handle_fixed(cur, after);
            if (!hf.ok()) return hf;
        }
    }
    Status rel = check_related(*d.store, k, op, name, after);
    if (!rel.ok()) return rel;

    if (k.name == "machine" && op != "remove") {
        std::vector<Row> fleet_rows = {after};
        for (const auto& r : rows) {
            if (r.name != name) fleet_rows.push_back(r);
        }
        const auto clashes = admin_clashes(fleet_rows, name);
        if (!clashes.empty()) {
            std::vector<std::string> msgs;
            for (const auto& c : clashes) msgs.push_back(c.msg);
            return Status::Refused(join_strings(msgs, "; "));
        }
    }
    if (fs.get("dry-run") == "true") {
        int64_t dummy_rev = 0;
        Status ws = d.store->write(k, op, before, after, actor, reason, true, dummy_rev);
        if (!ws.ok()) return ws;
        stdout_out += plan_lines(k, op, name, actor, reason, before.f, after.f) + "\n";
        return Status::Ok();
    }
    std::vector<std::string> changed;
    for (const auto& kv : given) {
        auto ait = after.f.find(kv.first);
        auto cit = cur.f.find(kv.first);
        const std::string av = (ait == after.f.end()) ? "" : ait->second;
        const std::string cv = (cit == cur.f.end()) ? "" : cit->second;
        if (av != cv) changed.push_back(kv.first);
    }
    if (op == "set" && changed.empty()) {
        stdout_out += "CONFIG SET kind=" + k.name + " name=" + value_token(name) + " changed=none rev=unchanged\n";
        return Status::Ok();
    }
    int64_t rev = 0;
    Status ws = d.store->write(k, op, before, after, actor, reason, false, rev);
    if (!ws.ok()) return ws;
    std::string line = "CONFIG " + [&]() {
        std::string u = op;
        for (char& c : u) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return u;
    }() + " kind=" + k.name + " name=" + value_token(name) + " rev=" + std::to_string(rev);
    if (op == "set") line += " changed=" + value_token(join_strings(changed, ","));
    stdout_out += line + "\n";
    if (k.name == "machine" && op == "add") {
        stdout_out += "next: nova-fleet join " + name + "\n";
    } else if (k.name == "service" && op != "remove") {
        stdout_out += "next: nova-fleet services --check\n";
    }
    return Status::Ok();
}

Status run_watch_friends(const std::vector<std::string>& args, const Deps& d, std::string& stdout_out) {
    FlagSet fs;
    fs.add_string("output", "");
    std::vector<std::string> words;
    Status ps = parse_flags("friend watch", "", args, fs, words);
    if (!ps.ok()) return ps;
    if (!words.empty()) return Status::Usage("friend watch", "", "takes no arguments");
    if (d.store == nullptr) return Status::Error("no config store");
    const std::string out_path = fs.get("output");
    return d.store->watch_friends([&](const Json& dir_j) -> Status {
        const std::string line = json_dump(dir_j, true, false) + "\n";
        if (out_path.empty()) {
            stdout_out += line;
            return Status::Ok();
        }
        const std::string tmp = out_path + ".tmp";
        const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd < 0) return Status::Error(std::strerror(errno));
        size_t sent = 0;
        bool ok = true;
        while (sent < line.size()) {
            const ssize_t n = ::write(fd, line.data() + sent, line.size() - sent);
            if (n < 0) {
                if (errno == EINTR) continue;
                ok = false;
                break;
            }
            sent += static_cast<size_t>(n);
        }
        const int saved = errno;
        if (::close(fd) != 0 || !ok) return Status::Error(std::strerror(saved));
        if (::rename(tmp.c_str(), out_path.c_str()) != 0) return Status::Error(std::strerror(errno));
        return Status::Ok();
    });
}

Status run_inventory(const std::vector<std::string>& args, const Deps& d, std::string& stdout_out) {
    FlagSet fs;
    fs.add_bool("list", false);
    fs.add_string("host", "");
    std::vector<std::string> words;
    Status ps = parse_flags("inventory", kInventoryHint, args, fs, words);
    if (!ps.ok()) return ps;
    const std::string host = fs.get("host");
    if (!words.empty() || (!host.empty() && fs.get("list") == "true")) {
        return Status::Usage("inventory", kInventoryHint, "takes --list or --host <name>, not both");
    }
    if (d.store == nullptr) return Status::Error("no config store");
    std::vector<Row> machines, services;
    Status ms = d.store->list(*find_kind("machine"), machines);
    if (!ms.ok()) return ms;
    Status ss = d.store->list(*find_kind("service"), services);
    if (!ss.ok()) return ss;

    std::string local;
    if (d.hostname_fn) {
        std::string h;
        if (d.hostname_fn(h)) {
            const size_t dot = h.find('.');
            if (dot != std::string::npos) h.resize(dot);
            for (char& c : h) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            local = h;
        }
    }
    Inventory inv;
    Status bs = build_inventory(machines, services, local, inv);
    if (!bs.ok()) return bs;
    Json out_j;
    if (!host.empty()) {
        auto it = inv.hostvars.find(host);
        if (it == inv.hostvars.end()) {
            return Status::Refused("no machine row named " + host + "; the machines are " +
                                   join_strings(inv.all, ","));
        }
        out_j = it->second;
    } else {
        out_j = inv.to_json();
    }
    stdout_out += json_dump_indent(out_j, false) + "\n";
    return Status::Ok();
}

Status run_history(const std::vector<std::string>& args, const Deps& d, std::string& stdout_out) {
    FlagSet fs;
    fs.add_string("since", "");
    fs.add_int("max", 20);
    fs.add_bool("json", false);
    std::vector<std::string> words;
    Status ps = parse_flags("history", kHistoryHint, args, fs, words);
    if (!ps.ok()) return ps;

    HistoryQuery q;
    if (words.size() > 2) {
        std::vector<std::string> extra(words.begin() + 2, words.end());
        return Status::Usage("history", kHistoryHint, "unexpected words " + json_marshal_string_array(extra));
    }
    if (words.size() == 2) q.name = words[1];
    if (!words.empty()) {
        q.kind = words[0];
        if (find_kind(q.kind) == nullptr) {
            return Status::Usage("history", kHistoryHint, "unknown kind " + json_quote(q.kind, false));
        }
    }
    int max_rows = 20;
    (void)parse_go_int(fs.get("max"), max_rows);
    if (max_rows < 0) {
        return Status::Usage("history", kHistoryHint, "--max " + std::to_string(max_rows) + ": want a number, 0 for all");
    }
    if (max_rows > 0) q.limit = max_rows + 1;
    const std::string since_s = fs.get("since");
    if (!since_s.empty()) {
        std::string serr;
        const Timestamp now_ts = d.now_fn ? d.now_fn() : wall_now();
        if (!parse_since(since_s, now_ts, q.since, serr)) {
            return Status::Usage("history", kHistoryHint, serr);
        }
        q.has_since = true;
    }
    if (d.store == nullptr) return Status::Error("no config store");
    std::vector<HistoryEntry> entries;
    Status hs = d.store->history(q, entries);
    if (!hs.ok()) return hs;
    const bool more = (max_rows > 0 && static_cast<int>(entries.size()) > max_rows);
    if (more) entries.resize(static_cast<size_t>(max_rows));

    const bool as_json = (fs.get("json") == "true");
    std::vector<std::string> items;
    for (const auto& e : entries) {
        if (as_json) {
            auto marshal_opt = [](bool has, const std::map<std::string, std::string>& m) -> std::string {
                if (!has) return "null";
                return json_marshal_string_map(m);
            };
            items.push_back("{\"rev\":" + std::to_string(e.id) + ",\"at\":" + json_quote(e.at, true) +
                            ",\"actor\":" + json_quote(e.actor, true) + ",\"kind\":" + json_quote(e.kind, true) +
                            ",\"name\":" + json_quote(e.name, true) + ",\"op\":" + json_quote(e.op, true) +
                            ",\"before\":" + marshal_opt(e.has_before, e.before) +
                            ",\"after\":" + marshal_opt(e.has_after, e.after) + "}");
        } else {
            const std::string head = "HISTORY at=" + value_token(e.at) + " actor=" + value_token(e.actor) +
                                     " kind=" + value_token(e.kind) + " name=" + value_token(e.name) +
                                     " op=" + value_token(e.op) + " rev=" + std::to_string(e.id);
            const Kind* ek = find_kind(e.kind);
            Kind empty_k;
            const Kind& kref = (ek != nullptr) ? *ek : empty_k;
            auto lines = change_lines(kref, e.op, e.before, e.after);
            lines.insert(lines.begin(), head);
            stdout_out += join_strings(lines, "\n") + "\n";
        }
    }
    const std::string pointer = entries.empty() ? "nexus_registry history" : "";
    if (as_json) {
        const std::string reg = pointer.empty() ? "" : (",\"registry\":" + json_quote(pointer, true));
        stdout_out += "{\"result\":{\"verb\":\"history\",\"status\":\"ok\",\"exit\":0},\"facts\":{\"rows\":" +
                      std::to_string(entries.size()) + ",\"more\":" + (more ? "true" : "false") + reg +
                      "},\"items\":[" + join_strings(items, ",") + "]}\n";
    } else {
        stdout_out += "CONFIG HISTORY rows=" + std::to_string(entries.size()) + (more ? " more=true" : "") + "\n";
        if (!pointer.empty()) {
            stdout_out += "none in nexus's own records; the fleet's registry history is read with " + pointer + "\n";
        }
    }
    return Status::Ok();
}

}  // namespace

Deps system_deps(Store* st) {
    Deps d;
    d.getenv_fn = [](const std::string& k) -> std::string {
        const char* v = std::getenv(k.c_str());
        return (v != nullptr) ? std::string(v) : "";
    };
    d.hostname_fn = [](std::string& out) -> bool {
        char buf[256];
        if (::gethostname(buf, sizeof(buf) - 1) != 0) return false;
        buf[sizeof(buf) - 1] = '\0';
        out = buf;
        return true;
    };
    d.now_fn = wall_now;
    d.store = st;
    return d;
}

int run_cli(const std::vector<std::string>& args, const Deps& d, std::string& stdout_out, std::string& stderr_out) {
    if (args.empty() || args[0] == "-h" || args[0] == "--help" || (args[0] == "help" && args.size() == 1)) {
        stdout_out += root_usage();
        return 0;
    }
    if (args[0] == "help") {
        std::vector<std::string> sub(args.begin() + 1, args.end());
        if (sub.size() == 1 && wants_help(sub)) sub = {"help"};
        std::string text;
        if (help_text(sub, text)) {
            stdout_out += text;
            return 0;
        }
        std::vector<std::string> up_to_two(sub.begin(), sub.begin() + std::min<size_t>(2, sub.size()));
        return fail_status("help", unknown_verb(join_strings(up_to_two, " ")), stderr_out);
    }

    std::vector<std::string> path = {args[0]};
    std::vector<std::string> rest(args.begin() + 1, args.end());
    const Kind* k = find_kind(path[0]);
    if (k != nullptr && !rest.empty() && !rest[0].empty() && rest[0][0] != '-') {
        path.push_back(rest[0]);
        rest.erase(rest.begin());
    }
    const std::string name = join_strings(path, " ");
    std::string htext;
    if (help_text(path, htext) && wants_help(rest)) {
        stdout_out += htext;
        return 0;
    }

    Status err = Status::Ok();
    if (name == "friend watch") {
        err = run_watch_friends(rest, d, stdout_out);
    } else if (k != nullptr && path.size() == 1) {
        err = Status::Usage(name, "the verbs are " + join_strings(kind_ops(), ", "), "wants a verb");
    } else if (k != nullptr && std::find(kind_ops().begin(), kind_ops().end(), path[1]) != kind_ops().end()) {
        err = run_kind(*k, name, rest, d, stdout_out);
    } else if (path[0] == "schema" && !rest.empty()) {
        err = Status::Usage(name, "", (!rest[0].empty() && rest[0][0] == '-') ? ("unknown flag " + rest[0]) : "takes no arguments");
    } else if (path[0] == "schema") {
        stdout_out += schema_sql();
        stderr_out += "CONFIG SCHEMA OK\nnext: nova-config schema | PGPASSWORD=\"$NOVA_PG_PASSWORD\" psql \"$NOVA_PG_DSN\"\n";
    } else if (path[0] == "inventory") {
        err = run_inventory(rest, d, stdout_out);
    } else if (path[0] == "history") {
        err = run_history(rest, d, stdout_out);
    } else {
        std::vector<std::string> up_to_two(args.begin(), args.begin() + std::min<size_t>(2, args.size()));
        err = unknown_verb(join_strings(up_to_two, " "));
    }
    return fail_status(name, err, stderr_out);
}

Status command_for_request(const McpRequest& q, const std::string& actor, std::vector<std::string>& out_args,
                           std::string& out_grant) {
    out_args.clear();
    out_grant.clear();
    Status invalid = Status::Error(kConfigActions);

    // Split q.action on whitespace.
    std::vector<std::string> args;
    {
        size_t i = 0;
        while (i < q.action.size()) {
            while (i < q.action.size() && std::isspace(static_cast<unsigned char>(q.action[i]))) ++i;
            if (i >= q.action.size()) break;
            const size_t s = i;
            while (i < q.action.size() && !std::isspace(static_cast<unsigned char>(q.action[i]))) ++i;
            args.push_back(q.action.substr(s, i - s));
        }
    }

    if (q.action == "inventory") {
        if (!q.name.empty()) {
            args.push_back("--host");
            args.push_back(q.name);
        } else {
            args.push_back("--list");
        }
    } else if (q.action == "history") {
        if (!q.kind.empty()) {
            if (find_kind(q.kind) == nullptr) return invalid;
            args.push_back(q.kind);
        }
        if (!q.name.empty()) {
            if (q.kind.empty() || q.name[0] == '-') return invalid;
            args.push_back(q.name);
        }
        args.push_back("--json");
        if (!q.since.empty()) {
            args.push_back("--since");
            args.push_back(q.since);
        }
        if (q.limit.has_value()) {
            args.push_back("--max");
            args.push_back(std::to_string(*q.limit));
        }
    } else if (q.action == "friend watch" || q.action == "fleet targets" || q.action == "fleet rented" ||
               q.action == "fleet commit-guard" || q.action == "fleet apply" || q.action == "fleet status" ||
               q.action == "fleet cancel") {
        // pass through
    } else {
        const Kind* k = (args.size() == 2) ? find_kind(args[0]) : nullptr;
        if (args.size() != 2 || k == nullptr ||
            std::find(kind_ops().begin(), kind_ops().end(), args[1]) == kind_ops().end() ||
            join_strings(args, " ") != q.action) {
            return invalid;
        }
        const std::string op = args[1];
        if (!q.name.empty()) {
            if (q.name[0] == '-') return invalid;
            args.push_back(q.name);
        }
        if (op == "add" || op == "set" || op == "remove") {
            out_grant = "config." + k->name + "." + op;
            args.push_back("--actor");
            args.push_back(actor);
            if (!q.reason.empty()) {
                args.push_back("--reason");
                args.push_back(q.reason);
            }
            if (q.dry_run) args.push_back("--dry-run");
            for (const auto& kv : q.fields) {
                bool valid_field = false;
                for (const auto& f : k->fields) {
                    if (f.name == kv.first) { valid_field = true; break; }
                }
                for (const auto& f : k->extra) {
                    if (f.name == kv.first) { valid_field = true; break; }
                }
                if (!valid_field || op == "remove") return invalid;
                args.push_back("--" + kv.first + "=" + kv.second);
            }
        } else {
            args.push_back("--json");
        }
    }
    if (out_grant.empty() && (!q.fields.empty() || q.dry_run || !q.reason.empty())) {
        return invalid;
    }
    out_args = std::move(args);
    return Status::Ok();
}

bool parse_mcp_request(std::string_view raw, McpRequest& out, std::string& err) {
    out = McpRequest{};
    Json j;
    if (!json_parse(raw, j, err) || j.kind != JsonKind::Object) {
        err = "invalid config request";
        return false;
    }
    auto ieq = [](std::string_view a, std::string_view b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) {
                return false;
            }
        }
        return true;
    };
    auto fail_fields = [&](const std::string& why) {
        err = "invalid config fields (" + why +
              "): nexus_config takes action, kind, name, fields, reason, since, limit, after, waitSeconds, dryRun and runId; nova-config's own command line goes to nexus_registry as args";
        return false;
    };
    for (const auto& kv : j.obj) {
        const std::string& k = kv.first;
        const Json& v = kv.second;
        if (ieq(k, "RunID")) {
            if (v.kind == JsonKind::String) out.run_id = v.str;
            else if (v.kind != JsonKind::Null) return fail_fields("cannot unmarshal into Go struct field request.RunID of type string");
        } else if (ieq(k, "After")) {
            if (v.kind == JsonKind::Int) out.after = v.int_val;
            else if (v.kind == JsonKind::Null) out.after.reset();
            else return fail_fields("cannot unmarshal into Go struct field request.After of type int64");
        } else if (ieq(k, "WaitSeconds")) {
            if (v.kind == JsonKind::Int) out.wait_seconds = static_cast<int>(v.int_val);
            else if (v.kind != JsonKind::Null) return fail_fields("cannot unmarshal into Go struct field request.WaitSeconds of type int");
        } else if (ieq(k, "Action")) {
            if (v.kind == JsonKind::String) out.action = v.str;
            else if (v.kind != JsonKind::Null) return fail_fields("cannot unmarshal into Go struct field request.Action of type string");
        } else if (ieq(k, "Name")) {
            if (v.kind == JsonKind::String) out.name = v.str;
            else if (v.kind != JsonKind::Null) return fail_fields("cannot unmarshal into Go struct field request.Name of type string");
        } else if (ieq(k, "Fields")) {
            if (v.kind == JsonKind::Object) {
                for (const auto& fk : v.obj) {
                    if (fk.second.kind != JsonKind::String) {
                        return fail_fields("cannot unmarshal into Go struct field request.Fields of type map[string]string");
                    }
                    out.fields[fk.first] = fk.second.str;
                }
            } else if (v.kind != JsonKind::Null) {
                return fail_fields("cannot unmarshal into Go struct field request.Fields of type map[string]string");
            }
        } else if (ieq(k, "Reason")) {
            if (v.kind == JsonKind::String) out.reason = v.str;
            else if (v.kind != JsonKind::Null) return fail_fields("cannot unmarshal into Go struct field request.Reason of type string");
        } else if (ieq(k, "DryRun")) {
            if (v.kind == JsonKind::Bool) out.dry_run = v.boolean;
            else if (v.kind != JsonKind::Null) return fail_fields("cannot unmarshal into Go struct field request.DryRun of type bool");
        } else if (ieq(k, "Kind")) {
            if (v.kind == JsonKind::String) out.kind = v.str;
            else if (v.kind != JsonKind::Null) return fail_fields("cannot unmarshal into Go struct field request.Kind of type string");
        } else if (ieq(k, "Since")) {
            if (v.kind == JsonKind::String) out.since = v.str;
            else if (v.kind != JsonKind::Null) return fail_fields("cannot unmarshal into Go struct field request.Since of type string");
        } else if (ieq(k, "Limit")) {
            if (v.kind == JsonKind::Int) out.limit = static_cast<int>(v.int_val);
            else if (v.kind == JsonKind::Null) out.limit.reset();
            else return fail_fields("cannot unmarshal into Go struct field request.Limit of type int");
        } else {
            return fail_fields("json: unknown field " + json_quote(k, false));
        }
    }
    return true;
}

Status mcp_call(const std::vector<std::string>& args, std::string_view stdin_body, std::string& stdout_out) {
    if (args.size() < 3 || args.size() > 5 || args[0] != "mcp-call" ||
        args[1].empty() || args[1][0] != '/' || clean_path_base(args[1]) != "fleet-config" || args[2].empty()) {
        return Status::Error("missing server binding");
    }
    const std::string& dir = args[1];
    const std::string& actor = args[2];
    if (stdin_body.size() > 65536 || !json_valid(stdin_body)) {
        return Status::Error("invalid config request");
    }
    McpRequest q;
    std::string perr;
    if (!parse_mcp_request(stdin_body, q, perr)) {
        return Status::Error(perr);
    }
    if (q.wait_seconds < 0 || q.wait_seconds > 8 || (q.after.has_value() && *q.after < 0) ||
        ((q.after.has_value() || q.wait_seconds != 0) && q.action != "friend watch")) {
        return Status::Error("invalid watch cursor");
    }
    std::vector<std::string> argv;
    std::string grant;
    Status cs = command_for_request(q, actor, argv, grant);
    if (!cs.ok()) return cs;

    const std::string root = clean_path_dir(dir);
    auto allowed = [&]() { return grant.empty() || capabilities_granted(root, actor, grant); };
    if (!allowed()) return Status::Error(capabilities_refusal(root, actor, grant));

    if (::mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) {
        return Status::Error(std::strerror(errno));
    }
    const int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return Status::Error(std::strerror(errno));
    struct stat st_dir {};
    if (::fstat(fd, &st_dir) != 0 || (st_dir.st_mode & 0077) != 0 || st_dir.st_uid != ::geteuid()) {
        ::close(fd);
        return Status::Error("unsafe config store");
    }

    struct FdCloser {
        int fd;
        ~FdCloser() { if (fd >= 0) ::close(fd); }
    } closer{fd};

    if (q.action == "fleet apply" || q.action == "fleet status" || q.action == "fleet cancel") {
        if (args.size() != 5) return Status::Error("missing fleet session binding");
        return fleet_job(dir, actor, args[4], q, stdout_out);
    }
    if (!q.run_id.empty()) return Status::Error("runId only applies to fleet jobs");
    if (q.action == "fleet commit-guard") {
        if (args.size() < 4) return Status::Error("missing project binding");
        return check_commits(dir, args[3], q.name, stdout_out);
    }

    const int lock_mode = grant.empty() ? LOCK_SH : LOCK_EX;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(q.wait_seconds);
    while (true) {
        int frc = 0;
        while ((frc = ::flock(fd, lock_mode)) != 0 && errno == EINTR) {}
        if (frc != 0) return Status::Error(std::strerror(errno));
        if (!allowed()) return Status::Error(capabilities_refusal(root, actor, grant));

        LocalStore st;
        Status os = open_local(dir, st);
        if (!os.ok()) return os;

        if (q.action == "fleet targets") {
            Deps deps = system_deps(&st);
            deps.getenv_fn = [](const std::string&) { return ""; };
            std::string rows_json, diag;
            if (run_cli({"inventory", "--list"}, deps, rows_json, diag) != 0) {
                return Status::Error(trim_ws(diag));
            }
            // Re-parse inventory or build directly from st: build directly to compute host_hashes!
            std::vector<Row> machines, services;
            Status ms = st.list(*find_kind("machine"), machines);
            if (!ms.ok()) return ms;
            Status ss = st.list(*find_kind("service"), services);
            if (!ss.ok()) return ss;
            std::string local;
            if (deps.hostname_fn) {
                std::string h;
                if (deps.hostname_fn(h)) {
                    const size_t dot = h.find('.');
                    if (dot != std::string::npos) h.resize(dot);
                    for (char& c : h) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    local = h;
                }
            }
            Inventory inv;
            Status bs = build_inventory(machines, services, local, inv);
            if (!bs.ok()) return bs;
            std::map<std::string, std::string> hashes;
            Status hs = host_hashes(inv, hashes);
            if (!hs.ok()) return hs;
            stdout_out += json_marshal_string_map(hashes) + "\n";
            return Status::Ok();
        }
        if (q.action == "fleet rented") {
            return rent_report(st, wall_now(), stdout_out);
        }
        if (q.action == "friend watch") {
            int64_t cursor = 0;
            Status cs2 = st.friend_cursor(cursor);
            if (!cs2.ok()) return cs2;
            if (!q.after.has_value() || *q.after != cursor) {
                return st.watch_friends([&](const Json& snap) -> Status {
                    Json out_j = Json::make_object({
                        {"changed", Json::make_bool(true)},
                        {"cursor", Json::make_int(cursor)},
                        {"directory", snap},
                    });
                    stdout_out += json_dump(out_j, true, false) + "\n";
                    return Status::Ok();
                });
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                Json out_j = Json::make_object({
                    {"changed", Json::make_bool(false)},
                    {"cursor", Json::make_int(cursor)},
                });
                stdout_out += json_dump(out_j, true, false) + "\n";
                return Status::Ok();
            }
            int urc = 0;
            while ((urc = ::flock(fd, LOCK_UN)) != 0 && errno == EINTR) {}
            if (urc != 0) return Status::Error(std::strerror(errno));
            ::usleep(100000);
            continue;
        }
        if (q.action == "inventory") {
            auto mit = st.rows.find("machine");
            if (mit == st.rows.end() || mit->second.empty()) {
                return Status::Error(kNoInventory);
            }
        }
        Deps deps = system_deps(&st);
        deps.getenv_fn = [](const std::string&) { return ""; };
        std::string diag;
        if (run_cli(argv, deps, stdout_out, diag) != 0) {
            return Status::Error(trim_ws(diag));
        }
        return Status::Ok();
    }
}

int config_main(const std::vector<std::string>& args, std::string_view stdin_body, std::string& stdout_out,
                std::string& stderr_out) {
    if (args.size() == 1 && args[0] == "schema") {
        stdout_out += schema_sql();
        return 0;
    }
    if (args.size() == 2 && args[0] == "pre-push") {
        if (args[1] == "--help") {
            stdout_out += "nexus-config pre-push RULES < git-updates\n";
            return 0;
        }
        std::string err;
        if (!check_push(args[1], stdin_body, err).ok()) {
            stderr_out += err + "\n";
            return 1;
        }
        return 0;
    }
    if (args.size() == 6 && args[0] == "fleet-worker") {
        return (work_fleet(args[1], args[2], args[3], args[4], args[5]) == 0) ? 0 : 1;
    }
    Status s = mcp_call(args, stdin_body, stdout_out);
    if (!s.ok()) {
        stderr_out += s.msg + "\n";
        return 1;
    }
    return 0;
}

}  // namespace nexus::config
