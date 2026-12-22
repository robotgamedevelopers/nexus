// In-process port of tools/toolkit (v1 nexus-tools). Assets are read from the
// tree this binary was built with, or from BrokerDirectory::toolkit_assets.
// plan, check and probe spawn through ProcessRunner. A missing asset is an
// error, never a made-up catalog.
#include "app/broker/toolkit.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <system_error>

namespace nexus::app::broker {
namespace {

constexpr std::size_t kAnswerCap = 16u * 1024u;
constexpr const char* kOperations =
    "nexus_tools answers catalog [tool] [name] [full]; help [tool] [name]; plays with tool fleet; "
    "show with tool fleet and name (a play or file); schema with tool config; plan or check with tool fleet and name; "
    "check or probe with tool sandbox";
constexpr const char* kLiveSprint =
    "nova-sprint's own manual: nexus_sprint {\"action\":\"help\"}; one verb's table: nexus_sprint "
    "{\"action\":\"help\",\"args\":[\"<verb>\"]}; a role's playbook: nexus_sprint "
    "{\"action\":\"help\",\"args\":[\"playbook\",\"worker\"]}. nova-sprint v2 has no card render, lint or verify "
    "(those were nova-swarm's): add lints every brief, and nexus_sprint "
    "{\"action\":\"add\",\"args\":[\"--stream\",\"<s>\",\"--brief-file\",\"<f>\",\"--dry-run\"]} checks one without adding it.";

struct Port {
    std::string tool, verb, status, nexus, scope, evidence;
};

BrokerInfraResult refused(const CallerContext& caller, const std::string& action, const std::string& text) {
    return BrokerInfraResult{false, true, text, "tools." + action, "nexus_tools", action, caller.access_domain(), {}};
}

BrokerInfraResult answered(const CallerContext& caller, const std::string& action, bool ok, std::string text) {
    return BrokerInfraResult{ok, !ok, std::move(text), "tools." + action, "nexus_tools", action, caller.access_domain(), {}};
}

std::string go_quote(const std::string& s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        if (c == '\\' || c == '"') {
            o.push_back('\\');
            o.push_back(static_cast<char>(c));
        } else if (c == '\n') {
            o += "\\n";
        } else if (c < 0x20 || c == 0x7f) {
            char b[8];
            std::snprintf(b, sizeof b, "\\x%02x", c);
            o += b;
        } else {
            o.push_back(static_cast<char>(c));
        }
    }
    o.push_back('"');
    return o;
}

std::string trim_space(std::string s) {
    auto sp = [](unsigned char c) {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
    };
    std::size_t a = 0;
    while (a < s.size() && sp(static_cast<unsigned char>(s[a]))) ++a;
    std::size_t b = s.size();
    while (b > a && sp(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string read_file(const std::filesystem::path& p, std::string& err) {
    std::ifstream in(p, std::ios::binary);
    if (!in) {
        err = "open " + p.string() + ": failed";
        return {};
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    if (!in && !in.eof()) {
        err = "read " + p.string() + ": failed";
        return {};
    }
    return ss.str();
}

std::string assets_root(const BrokerDirectory& dir) {
    if (!dir.toolkit_assets.empty()) return dir.toolkit_assets;
    if (const char* env = std::getenv("NEXUS_TOOLKIT_ASSETS")) {
        if (env[0] != '\0') return env;
    }
#ifdef NEXUS_TOOLKIT_ASSETS
    return NEXUS_TOOLKIT_ASSETS;
#else
    return {};
#endif
}

std::string head(const std::string& text, const std::string& what, bool full) {
    if (full || text.size() <= kAnswerCap) return text;
    std::size_t cut = 0;
    bool saw = false;
    const std::size_t n = std::min(kAnswerCap, text.size());
    for (std::size_t i = 0; i < n; ++i) {
        if (text[i] == '\n') {
            cut = i + 1;
            saw = true;
        }
    }
    if (!saw) cut = kAnswerCap;
    return text.substr(0, cut) + "\n[" + what + " is " + std::to_string(text.size()) + " bytes; this is the first " +
           std::to_string(cut) + ". Ask again with \"full\": true for all of it.]\n";
}

bool load_ports(const std::filesystem::path& root, std::vector<Port>& rows, std::string& err) {
    const std::string raw = read_file(root / "ports.json", err);
    if (!err.empty()) return false;
    JsonValue doc;
    if (!parse_json(raw, doc, err, false, 8u * 1024u * 1024u) || !doc.is_array()) {
        if (err.empty()) err = "ports.json is not an array";
        return false;
    }
    for (const JsonValue& item : doc.array_val) {
        if (!item.is_object()) {
            err = "ports.json row is not an object";
            return false;
        }
        Port row;
        item.get_string("tool", row.tool);
        item.get_string("verb", row.verb);
        item.get_string("status", row.status);
        item.get_string("nexus", row.nexus);
        item.get_string("scope", row.scope);
        item.get_string("evidence", row.evidence);
        rows.push_back(std::move(row));
    }
    return true;
}

bool load_manuals(const std::filesystem::path& root, std::map<std::string, std::map<std::string, std::string>>& books,
                  std::string& err) {
    const std::string raw = read_file(root / "help.json", err);
    if (!err.empty()) return false;
    JsonValue doc;
    if (!parse_json(raw, doc, err, false, 8u * 1024u * 1024u) || !doc.is_object()) {
        if (err.empty()) err = "help.json is not an object";
        return false;
    }
    for (const auto& fam : doc.object_val) {
        if (!fam.second.is_object()) {
            err = "help.json family is not an object";
            return false;
        }
        auto& page = books[fam.first];
        for (const auto& topic : fam.second.object_val) {
            if (!topic.second.is_string()) {
                err = "help.json topic is not a string";
                return false;
            }
            page[topic.first] = topic.second.string_val;
        }
    }
    return true;
}

std::vector<std::string> families(const std::vector<Port>& all) {
    std::vector<std::string> out;
    for (const Port& row : all) {
        if (std::find(out.begin(), out.end(), row.tool) == out.end()) out.push_back(row.tool);
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::string how(const Port& row) {
    if (row.status == "pending" || row.nexus.empty()) return "not a tool (" + row.scope + ")";
    int depth = 0;
    for (std::size_t i = 0; i < row.nexus.size(); ++i) {
        const char c = row.nexus[i];
        if (c == '(') {
            ++depth;
        } else if (c == ')' && depth > 0) {
            --depth;
        } else if (c == ';' && depth == 0) {
            std::string cut = row.nexus.substr(0, i);
            while (!cut.empty() && (cut.back() == ' ' || cut.back() == '\t')) cut.pop_back();
            std::size_t a = 0;
            while (a < cut.size() && (cut[a] == ' ' || cut[a] == '\t')) ++a;
            return cut.substr(a);
        }
    }
    std::string all = row.nexus;
    while (!all.empty() && (all.back() == ' ' || all.back() == '\t')) all.pop_back();
    std::size_t a = 0;
    while (a < all.size() && (all[a] == ' ' || all[a] == '\t')) ++a;
    return all.substr(a);
}

std::string family_block(const std::vector<Port>& all, const std::string& tool) {
    std::string out = tool + " (nova-" + tool + ")\n";
    for (const Port& row : all) {
        if (row.tool == tool) out += "  " + row.verb + ": " + how(row) + "\n";
    }
    if (tool == "sprint") out += std::string("  ") + kLiveSprint + "\n";
    return out;
}

std::string catalog_summary(const std::vector<Port>& all) {
    const std::vector<std::string> names = families(all);
    std::string out = "Catalog: " + std::to_string(all.size()) + " verbs in " + std::to_string(names.size()) +
                      " families (the summary; rows are long).\n";
    for (const std::string& f : names) {
        std::map<std::string, int> count;
        int total = 0;
        for (const Port& row : all) {
            if (row.tool == f) {
                ++count[row.status];
                ++total;
            }
        }
        std::string statuses;
        for (const auto& kv : count) {
            if (!statuses.empty()) statuses += ", ";
            statuses += std::to_string(kv.second) + " " + kv.first;
        }
        out += "  " + f + ": " + std::to_string(total) + " verbs (" + statuses + ")\n";
    }
    out += "A family's rows: {\"action\":\"catalog\",\"tool\":\"<family>\"}; one verb's: add \"name\". Every row: add "
           "\"full\":true (about 30 KB). The verbs by family with the tool that runs each: {\"action\":\"help\"}.\n";
    return out;
}

std::string catalog_rows(const std::vector<Port>& all, const std::string& tool, const std::string& name) {
    std::string out;
    for (const Port& row : all) {
        if ((tool.empty() || row.tool == tool) && (name.empty() || row.verb == name)) {
            out += row.tool + " " + row.verb + " \u2014 " + row.status;
            if (!row.nexus.empty()) out += " \u2014 " + row.nexus;
            out += " \u2014 " + row.scope + " \u2014 " + row.evidence + "\n";
        }
    }
    return out;
}

std::string help_text(const std::vector<Port>& all, const std::map<std::string, std::map<std::string, std::string>>& books,
                      const std::string& tool, const std::string& name, std::string& err) {
    const std::vector<std::string> names = families(all);
    auto join = [](const std::vector<std::string>& v) {
        std::string s;
        for (std::size_t i = 0; i < v.size(); ++i) {
            if (i) s += ", ";
            s += v[i];
        }
        return s;
    };
    if (tool.empty() && name.empty()) {
        std::string out =
            "nexus tools: every nova-tools and nova-sprint verb, by family, and the nexus_* MCP tool that runs it.\n"
            "Call the tool named with \"action\" set to the verb and the rest of the command line in \"args\" where the "
            "tool takes them\n"
            "(nexus_fleet {\"action\":\"rented\"}, nexus_sprint {\"action\":\"take\",\"args\":[\"c1@2\"]}, nexus_registry "
            "{\"args\":[\"machine\",\"list\"]}).\n"
            "A family's manual: nexus_tools {\"action\":\"help\",\"tool\":\"<family>\"}; one verb's: add \"name\":\"<verb>\".\n"
            "Every row, with its scope and evidence: nexus_tools {\"action\":\"catalog\"} (narrow it with tool and name).\n"
            "Families: " +
            join(names) + ".\n";
        for (const std::string& f : names) out += "\n" + family_block(all, f);
        return out;
    }
    if (tool.empty()) {
        std::string out;
        for (const Port& row : all) {
            if (row.verb == name) out += row.tool + " " + row.verb + ": " + how(row) + "\n";
        }
        if (out.empty()) {
            err = "unknown help topic " + go_quote(name) +
                  ": no family has that verb; give tool (one of " + join(names) +
                  "), or leave both out for the whole catalog";
        }
        return out;
    }
    if (std::find(names.begin(), names.end(), tool) == names.end()) {
        err = "unknown help topic tool=" + go_quote(tool) + ": the families are " + join(names) +
              "; leave tool out for the whole catalog";
        return {};
    }
    if (name.empty()) {
        std::string manual;
        const auto fit = books.find(tool);
        if (fit != books.end()) {
            const auto mit = fit->second.find("");
            if (mit != fit->second.end()) manual = mit->second;
        }
        if (!manual.empty() && manual.back() != '\n') manual.push_back('\n');
        return manual + "\nIn nexus:\n" + family_block(all, tool);
    }
    const auto fit = books.find(tool);
    if (fit != books.end()) {
        const auto mit = fit->second.find(name);
        if (mit != fit->second.end()) return mit->second;
    }
    std::vector<std::string> topics;
    for (const Port& row : all) {
        if (row.tool != tool) continue;
        if (row.verb == name) {
            std::string line = row.tool + " " + row.verb + ": " + how(row) + "\n";
            if (tool == "sprint") line += std::string(kLiveSprint) + "\n";
            return line;
        }
        topics.push_back(row.verb);
    }
    err = "unknown help topic " + tool + " " + go_quote(name) + ": " + tool + "'s topics are " + join(topics);
    return {};
}

std::string combined(const CommandOutput& out) {
    std::string text = out.stdout_text;
    if (!out.stderr_text.empty()) {
        if (!text.empty() && text.back() != '\n') text.push_back('\n');
        text += out.stderr_text;
    }
    return text;
}

std::string fleet_root_for(const BrokerDirectory& dir) {
    if (dir.nova_bin_dir.empty()) return {};
    return (std::filesystem::path(dir.nova_bin_dir).parent_path() / "drivers" / "fleet").string();
}

struct TempDir {
    std::filesystem::path path;
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

std::string fleet_preview(const BrokerDirectory& dir, ProcessRunner& runner, const std::string& action,
                          const std::string& name, std::string& err) {
    const std::string root = fleet_root_for(dir);
    if (root.empty()) {
        err = "fleet controller: nova bin dir is not set";
        return {};
    }
    std::string read_err;
    const std::string catalog = read_file(std::filesystem::path(assets_root(dir)) / "plays.txt", read_err);
    if (!read_err.empty()) {
        err = read_err;
        return {};
    }
    bool known = false;
    std::size_t at = 0;
    while (at <= catalog.size()) {
        const std::size_t nl = catalog.find('\n', at);
        const std::string line = catalog.substr(at, (nl == std::string::npos ? catalog.size() : nl) - at);
        std::size_t i = 0;
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
        std::size_t j = i;
        while (j < line.size() && line[j] != ' ' && line[j] != '\t') ++j;
        if (j > i && line.substr(i, j - i) == name) {
            known = true;
            break;
        }
        if (nl == std::string::npos) break;
        at = nl + 1;
    }
    std::vector<std::string> args = {"-IB", "-m", "ansible.cli.playbook"};
    if (action == "check" && name.empty()) {
        args.push_back("--version");
    } else if (action == "plan" && known) {
        args.push_back("--list-tasks");
        args.push_back("-i");
        args.push_back(root + "/inventory.ini");
        args.push_back(root + "/plays/" + name + ".yml");
    } else {
        err = "unknown fleet operation or play";
        return {};
    }
    static std::atomic<std::uint64_t> seq{0};
    TempDir tmp;
    std::error_code ec;
    const auto base = std::filesystem::temp_directory_path(ec);
    if (ec) {
        err = "fleet temp dir: " + ec.message();
        return {};
    }
    tmp.path = base / ("nexus-fleet-" + std::to_string(++seq));
    std::filesystem::create_directories(tmp.path, ec);
    if (ec) {
        err = "fleet temp dir: " + ec.message();
        return {};
    }
    const std::string py = root + "/python/bin/python3.13";
    CommandSpec spec;
    spec.program = py;
    spec.argv.push_back(py);
    spec.argv.insert(spec.argv.end(), args.begin(), args.end());
    spec.cwd = tmp.path.string();
    const std::string home = tmp.path.string();
    spec.env = {"HOME=" + home,
                "TMPDIR=" + home,
                "PATH=/usr/bin:/bin",
                "LANG=C.UTF-8",
                "ANSIBLE_CONFIG=" + root + "/ansible.cfg",
                "ANSIBLE_COLLECTIONS_PATH=" + root + "/collections",
                "ANSIBLE_NOCOLOR=1"};
    const CommandOutput out = runner.run(spec, 10, {});
    const std::string body = trim_space(combined(out));
    if (!out.spawn_error.empty()) {
        err = "fleet controller: " + out.spawn_error + " " + body;
        return {};
    }
    if (out.timed_out) {
        err = "fleet controller: signal: killed " + body;
        return {};
    }
    if (out.exit_code != 0) {
        err = "fleet controller: exit status " + std::to_string(out.exit_code) + " " + body;
        return {};
    }
    return combined(out);
}

std::string sandbox_run(const BrokerDirectory& dir, ProcessRunner& runner, const std::string& action, std::string& err) {
    if (dir.nova_bin_dir.empty()) {
        err = "sandbox " + action + " failed:  (nova bin dir is not set)";
        return {};
    }
    const std::string prog = dir.nova_bin_dir + "/nexus-sandbox";
    CommandSpec spec;
    spec.program = prog;
    spec.argv = {prog, action};
    spec.env = {"PATH=/usr/bin:/bin"};
    const CommandOutput out = runner.run(spec, 12, {});
    if (!out.spawn_error.empty()) {
        err = "sandbox " + action + " failed: " + trim_space(combined(out)) + " (" + out.spawn_error + ")";
        return {};
    }
    if (out.timed_out || out.exit_code != 0) {
        const std::string why = out.timed_out ? "signal: killed" : ("exit status " + std::to_string(out.exit_code));
        err = "sandbox " + action + " failed: " + trim_space(combined(out)) + " (" + why + ")";
        return {};
    }
    return combined(out);
}

std::string stem_of(const std::string& filename) {
    const auto slash = filename.find_last_of("/\\");
    const std::string base = slash == std::string::npos ? filename : filename.substr(slash + 1);
    const auto dot = base.find_last_of('.');
    if (dot == std::string::npos || dot == 0) return base;
    return base.substr(0, dot);
}

}  // namespace

BrokerInfraResult handle_toolkit(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                                 const BrokerDirectory& dir, ProcessRunner& runner) {
    if (!args.is_object()) return refused(caller, "", "invalid toolkit request");
    static const std::set<std::string> allowed = {"action", "tool", "name", "full"};
    for (const auto& kv : args.object_val) {
        if (!allowed.count(kv.first)) return refused(caller, "", "invalid toolkit request");
    }
    std::string dumped = dump_json(args);
    if (dumped.size() > 4096) return refused(caller, "", "invalid toolkit request");

    std::string action, tool, name;
    bool full = false;
    if (const JsonValue* a = args.find("action")) {
        if (!a->is_string()) return refused(caller, "", "invalid toolkit request");
        action = a->string_val;
    }
    if (const JsonValue* t = args.find("tool")) {
        if (!t->is_string()) return refused(caller, "", "invalid toolkit request");
        tool = t->string_val;
    }
    if (const JsonValue* n = args.find("name")) {
        if (!n->is_string()) return refused(caller, "", "invalid toolkit request");
        name = n->string_val;
    }
    if (const JsonValue* f = args.find("full")) {
        if (!f->is_bool()) return refused(caller, "", "invalid toolkit request");
        full = f->bool_val;
    }

    const PolicyDecision dec = policy.evaluate(PolicyQuery{caller, "nexus_tools", action, "nexus_tools", false, args});
    if (!dec.allowed) return refused(caller, action, dec.reason);

    const std::string root_s = assets_root(dir);
    const std::filesystem::path root(root_s);
    std::error_code ec;
    if (root_s.empty() || !std::filesystem::is_directory(root, ec)) {
        return refused(caller, action, "toolkit assets are not on this server");
    }

    auto unsupported = [&]() {
        return refused(caller, action,
                       "unsupported toolkit operation (action " + go_quote(action) + ", tool " + go_quote(tool) +
                           ", name " + go_quote(name) + "): " + kOperations);
    };

    if (action == "catalog") {
        std::vector<Port> rows;
        std::string err;
        if (!load_ports(root, rows, err)) return refused(caller, action, err);
        if (tool.empty() && name.empty() && !full) return answered(caller, action, true, catalog_summary(rows));
        const std::string out = catalog_rows(rows, tool, name);
        if (out.empty()) return refused(caller, action, "unknown upstream tool or verb");
        return answered(caller, action, true, out);
    }
    if (action == "help") {
        std::vector<Port> rows;
        std::map<std::string, std::map<std::string, std::string>> books;
        std::string err;
        if (!load_ports(root, rows, err)) return refused(caller, action, err);
        if (!load_manuals(root, books, err)) return refused(caller, action, err);
        const std::string out = help_text(rows, books, tool, name, err);
        if (!err.empty()) return refused(caller, action, err);
        return answered(caller, action, true, out);
    }
    if (action == "plays" && tool == "fleet" && name.empty()) {
        std::string err;
        const std::string text = read_file(root / "plays.txt", err);
        if (!err.empty()) return refused(caller, action, err);
        return answered(caller, action, true, text);
    }
    if (action == "show" && tool == "fleet" && !name.empty()) {
        std::error_code dec_ec;
        std::vector<std::filesystem::directory_entry> files;
        for (std::filesystem::directory_iterator it(root / "fleet", dec_ec);
             !dec_ec && it != std::filesystem::directory_iterator(); it.increment(dec_ec)) {
            files.push_back(*it);
        }
        if (dec_ec) return refused(caller, action, "read fleet assets: " + dec_ec.message());
        std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) {
            return a.path().filename().string() < b.path().filename().string();
        });
        for (const auto& file : files) {
            const std::string fname = file.path().filename().string();
            if (name == stem_of(fname)) {
                std::string err;
                const std::string text = read_file(file.path(), err);
                if (!err.empty()) return refused(caller, action, err);
                return answered(caller, action, true, head(text, fname, full));
            }
        }
        return refused(caller, action, "unknown bundled fleet play or file");
    }
    if (action == "schema" && tool == "config" && name.empty()) {
        std::string err;
        const std::string text = read_file(root / "schema.sql", err);
        if (!err.empty()) return refused(caller, action, err);
        return answered(caller, action, true, head(text, "schema.sql", full));
    }
    if (action == "plan" || action == "check" || action == "probe") {
        if (tool == "fleet" && action != "probe") {
            std::string err;
            const std::string text = fleet_preview(dir, runner, action, name, err);
            if (!err.empty()) return refused(caller, action, err);
            return answered(caller, action, true, text);
        }
        if (tool == "sandbox" && name.empty()) {
            std::string err;
            const std::string text = sandbox_run(dir, runner, action, err);
            if (!err.empty()) return refused(caller, action, err);
            return answered(caller, action, true, text);
        }
    }
    return unsupported();
}

}  // namespace nexus::app::broker
