// In-process port of tools/toolkit (v1 nexus-tools). Assets are compiled into this
// binary, or read from an explicit BrokerDirectory::toolkit_assets (tests). No
// environment variable and no absolute build path. plan, check and probe do not
// run a program. A missing asset is an error, never a made-up catalog.
#include "app/broker/toolkit.h"

#include <algorithm>
#include <cstdio>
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

bool read_asset(const BrokerDirectory& dir, std::string_view rel, std::string& out, std::string& err) {
    err.clear();
    out.clear();
    if (rel.empty() || rel.front() == '/' || rel.find('\\') != std::string::npos || rel.find("..") != std::string::npos) {
        err = "toolkit asset path is not bundled";
        return false;
    }
    if (!dir.toolkit_assets.empty()) {
        out = read_file(std::filesystem::path(dir.toolkit_assets) / std::string(rel), err);
        return err.empty();
    }
    if (!copy_embedded_toolkit_asset(rel, out)) {
        err = "missing bundled toolkit asset " + std::string(rel);
        return false;
    }
    return true;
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

bool load_ports(const BrokerDirectory& dir, std::vector<Port>& rows, std::string& err) {
    std::string raw;
    if (!read_asset(dir, "ports.json", raw, err)) return false;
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

bool load_manuals(const BrokerDirectory& dir, std::map<std::string, std::map<std::string, std::string>>& books,
                  std::string& err) {
    std::string raw;
    if (!read_asset(dir, "help.json", raw, err)) return false;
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

std::vector<std::pair<std::string, std::string>> fleet_files(const BrokerDirectory& dir, std::string& err) {
    std::vector<std::pair<std::string, std::string>> files;
    if (!dir.toolkit_assets.empty()) {
        std::error_code dec_ec;
        const auto folder = std::filesystem::path(dir.toolkit_assets) / "fleet";
        for (std::filesystem::directory_iterator it(folder, dec_ec);
             !dec_ec && it != std::filesystem::directory_iterator(); it.increment(dec_ec)) {
            std::string one = read_file(it->path(), err);
            if (!err.empty()) return {};
            files.emplace_back(it->path().filename().string(), std::move(one));
        }
        if (dec_ec) {
            err = "read fleet assets: " + dec_ec.message();
            return {};
        }
    } else {
        for (const std::string_view rel : embedded_toolkit_asset_paths()) {
            constexpr std::string_view prefix = "fleet/";
            if (rel.size() <= prefix.size() || rel.substr(0, prefix.size()) != prefix) continue;
            const std::string_view rest = rel.substr(prefix.size());
            if (rest.find('/') != std::string_view::npos) continue;
            std::string one;
            if (!copy_embedded_toolkit_asset(rel, one)) {
                err = "missing bundled toolkit asset " + std::string(rel);
                return {};
            }
            files.emplace_back(std::string(rest), std::move(one));
        }
    }
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    err.clear();
    return files;
}

std::string stem_of(const std::string& filename) {
    const auto slash = filename.find_last_of("/\\");
    const std::string base = slash == std::string::npos ? filename : filename.substr(slash + 1);
    const auto dot = base.find_last_of('.');
    if (dot == std::string::npos || dot == 0) return base;
    return base.substr(0, dot);
}

}  // namespace

std::string v2_toolkit_text(std::string text) {
    auto replace_all = [](std::string& s, const std::string& from, const std::string& to) {
        if (from.empty()) return;
        std::size_t at = 0;
        while ((at = s.find(from, at)) != std::string::npos) {
            s.replace(at, from.size(), to);
            at += to.size();
        }
    };
    const std::string honest =
        "not served in this build; secrets exec waits for a later runner and this server does not run it";
    replace_all(text,
                "nexus_secrets exec (only, command, cwd): the server login's store and seat; output returned with each "
                "value printed as-is replaced by its name (hygiene, not a wall); or a named operator job",
                honest);
    replace_all(text, "nexus_secrets exec (only, command, cwd): the server login's store and seat", honest);
    replace_all(text,
                "The admin AI, and an AI granted the explicit secrets.exec capability; runs on the server in the "
                "session's directory; a named job needs secrets.exec.JOB",
                "not available in this build");
    replace_all(text, "the server login's store", "no store read by this server");
    replace_all(text, "an AI granted secrets.exec may call it", "secrets exec is not in this build");
    replace_all(text, "an AI granted the explicit secrets.exec capability",
                "not this build, which does not run secrets exec");
    return text;
}

static int embedded_nybble(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool copy_embedded_toolkit_asset(std::string_view rel, std::string& out) {
    out.clear();
    int count = 0;
    const ToolkitEmb* rows = toolkit_embedded_rows(count);
    const ToolkitEmb* found = nullptr;
    for (int i = 0; i < count; ++i) {
        if (rel == rows[i].path) {
            found = &rows[i];
            break;
        }
    }
    if (found == nullptr) return false;
    out.resize(found->raw_size);
    std::size_t n = 0;
    for (int i = 0; i < found->nchunks; ++i) {
        const char* p = found->chunks[i];
        if (p == nullptr) {
            out.clear();
            return false;
        }
        while (*p) {
            const int hi = embedded_nybble(static_cast<unsigned char>(*p++));
            if (*p == 0) {
                out.clear();
                return false;
            }
            const int lo = embedded_nybble(static_cast<unsigned char>(*p++));
            if (hi < 0 || lo < 0 || n >= out.size()) {
                out.clear();
                return false;
            }
            out[n++] = static_cast<char>((hi << 4) | lo);
        }
    }
    if (n != out.size()) {
        out.clear();
        return false;
    }
    return true;
}

const std::vector<std::string_view>& embedded_toolkit_asset_paths() {
    static const std::vector<std::string_view> paths = [] {
        int count = 0;
        const ToolkitEmb* rows = toolkit_embedded_rows(count);
        std::vector<std::string_view> v;
        v.reserve(static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i) v.emplace_back(rows[i].path);
        std::sort(v.begin(), v.end());
        return v;
    }();
    return paths;
}

BrokerInfraResult handle_toolkit(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                                 const BrokerDirectory& dir) {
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

    if (name.find('/') != std::string::npos || name.find('\\') != std::string::npos ||
        name.find("..") != std::string::npos) {
        return refused(caller, action, "a play name must not contain '/' or \"..\"");
    }
    if (action == "plan" || action == "check" || action == "probe") {
        return refused(caller, action, "This build does not run the fleet controller or the sandbox.");
    }

    auto have_assets = [&]() {
        if (!dir.toolkit_assets.empty()) {
            std::error_code ec;
            return std::filesystem::is_directory(dir.toolkit_assets, ec);
        }
        return !embedded_toolkit_asset_paths().empty();
    };
    if (!have_assets()) return refused(caller, action, "toolkit assets are not on this server");

    auto serve = [&](std::string body) {
        return answered(caller, action, true, v2_toolkit_text(std::move(body)));
    };

    if (action == "catalog") {
        std::vector<Port> rows;
        std::string err;
        if (!load_ports(dir, rows, err)) return refused(caller, action, err);
        if (tool.empty() && name.empty() && !full) return serve(catalog_summary(rows));
        const std::string out = catalog_rows(rows, tool, name);
        if (out.empty()) return refused(caller, action, "unknown upstream tool or verb");
        return serve(out);
    }
    if (action == "help") {
        std::vector<Port> rows;
        std::map<std::string, std::map<std::string, std::string>> books;
        std::string err;
        if (!load_ports(dir, rows, err)) return refused(caller, action, err);
        if (!load_manuals(dir, books, err)) return refused(caller, action, err);
        const std::string out = help_text(rows, books, tool, name, err);
        if (!err.empty()) return refused(caller, action, err);
        return serve(out);
    }
    if (action == "plays" && tool == "fleet" && name.empty()) {
        std::string err;
        std::string body;
        if (!read_asset(dir, "plays.txt", body, err)) return refused(caller, action, err);
        return serve(std::move(body));
    }
    if (action == "show" && tool == "fleet" && !name.empty()) {
        std::string err;
        const std::vector<std::pair<std::string, std::string>> files = fleet_files(dir, err);
        if (!err.empty()) return refused(caller, action, err);
        for (const auto& file : files) {
            if (name == stem_of(file.first)) return serve(head(file.second, file.first, full));
        }
        return refused(caller, action, "unknown bundled fleet play or file");
    }
    if (action == "schema" && tool == "config" && name.empty()) {
        std::string err;
        std::string body;
        if (!read_asset(dir, "schema.sql", body, err)) return refused(caller, action, err);
        return serve(head(body, "schema.sql", full));
    }
    return refused(caller, action,
                   "unsupported toolkit operation (action " + go_quote(action) + ", tool " + go_quote(tool) +
                       ", name " + go_quote(name) + "): " + kOperations);
}

}  // namespace nexus::app::broker
