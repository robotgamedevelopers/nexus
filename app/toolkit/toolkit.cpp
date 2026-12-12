// nexus-tools, folded from tools/toolkit (Go). Bundled catalog, help, plays, show, and schema.
// In-process callers (no HostRunner) keep fleet plan/check and sandbox check/probe/plan strictly fail-closed;
// standalone nexus-tools provides a HostRunner for those fixed host diagnostics.
#include "app/toolkit/toolkit.h"

#include "app/broker/json.h"
#include "toolkit_assets.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::toolkit {
namespace {

constexpr std::size_t kAnswerCap = 16u * 1024u;
constexpr std::size_t kMaxRequest = 4096u;

const char kOperations[] =
    "nexus_tools answers catalog [tool] [name] [full]; help [tool] [name]; plays with tool fleet; "
    "show with tool fleet and name (a play or file); schema with tool config; plan or check with tool fleet and name; "
    "check or probe with tool sandbox";

const char kIntro[] =
    "nexus tools: every nova-tools and nova-sprint verb, by family, and the nexus_* MCP tool that runs it.\n"
    "Call the tool named with \"action\" set to the verb and the rest of the command line in \"args\" where the tool takes them\n"
    "(nexus_fleet {\"action\":\"rented\"}, nexus_sprint {\"action\":\"take\",\"args\":[\"c1@2\"]}, nexus_registry {\"args\":[\"machine\",\"list\"]}).\n"
    "A family's manual: nexus_tools {\"action\":\"help\",\"tool\":\"<family>\"}; one verb's: add \"name\":\"<verb>\".\n"
    "Every row, with its scope and evidence: nexus_tools {\"action\":\"catalog\"} (narrow it with tool and name).\n";

const char kLiveSprint[] =
    "nova-sprint's own manual: nexus_sprint {\"action\":\"help\"}; one verb's table: nexus_sprint "
    "{\"action\":\"help\",\"args\":[\"<verb>\"]}; a role's playbook: nexus_sprint "
    "{\"action\":\"help\",\"args\":[\"playbook\",\"worker\"]}. nova-sprint v2 has no card render, lint or verify "
    "(those were nova-swarm's): add lints every brief, and nexus_sprint "
    "{\"action\":\"add\",\"args\":[\"--stream\",\"<s>\",\"--brief-file\",\"<f>\",\"--dry-run\"]} checks one without adding it.";

const char kDash[] = " \xE2\x80\x94 ";

struct Port {
    std::string tool;
    std::string verb;
    std::string status;
    std::string nexus;
    std::string scope;
    std::string evidence;
};

struct Catalog {
    std::vector<Port> rows;
    std::map<std::string, std::map<std::string, std::string>> books;
    std::string plays;
    std::string schema;
    std::string error;
};

CallResult fail(std::string text) {
    CallResult r;
    r.ok = false;
    r.text = std::move(text);
    return r;
}

CallResult ok_text(std::string text) {
    CallResult r;
    r.ok = true;
    r.text = std::move(text);
    return r;
}

std::string go_quote(std::string_view s) {
    std::string out;
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '\\':
                out += "\\\\";
                break;
            case '"':
                out += "\\\"";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (c < 0x20u) {
                    constexpr char kHex[] = "0123456789abcdef";
                    out += "\\x";
                    out.push_back(kHex[c >> 4]);
                    out.push_back(kHex[c & 0x0fu]);
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

bool read_asset(std::string_view path, std::string& out) {
    const EmbeddedAsset* assets = embedded_assets();
    for (std::size_t i = 0; i < kEmbeddedAssetCount; ++i) {
        if (path == assets[i].path) {
            out.assign(reinterpret_cast<const char*>(assets[i].data), assets[i].size);
            return true;
        }
    }
    return false;
}

std::vector<std::string> fleet_names() {
    std::vector<std::string> names;
    const EmbeddedAsset* assets = embedded_assets();
    for (std::size_t i = 0; i < kEmbeddedAssetCount; ++i) {
        const std::string_view path = assets[i].path;
        constexpr std::string_view kPrefix = "fleet/";
        if (path.size() > kPrefix.size() && path.substr(0, kPrefix.size()) == kPrefix &&
            path.find('/', kPrefix.size()) == std::string_view::npos) {
            names.emplace_back(path.substr(kPrefix.size()));
        }
    }
    std::sort(names.begin(), names.end());
    return names;
}

std::string_view stem_of(std::string_view name) {
    const std::size_t dot = name.rfind('.');
    if (dot == std::string_view::npos) return name;
    return name.substr(0, dot);
}

bool json_string_field(const broker::JsonValue& obj, const char* key, std::string& out, bool& bad) {
    const broker::JsonValue* v = obj.find(key);
    if (v == nullptr) {
        out.clear();
        return true;
    }
    if (!v->is_string()) {
        bad = true;
        return false;
    }
    out = v->string_val;
    return true;
}

Catalog load_catalog() {
    Catalog cat;
    std::string raw;
    if (!read_asset("ports.json", raw)) {
        cat.error = "toolkit assets: ports.json is missing";
        return cat;
    }
    broker::JsonValue root;
    std::string why;
    if (!broker::parse_json(raw, root, why, true, 8u * 1024u * 1024u) || !root.is_array()) {
        cat.error = "toolkit assets: ports.json: " + why;
        return cat;
    }
    for (const broker::JsonValue& item : root.array_val) {
        if (!item.is_object()) {
            cat.error = "toolkit assets: ports.json: a row is not an object";
            return cat;
        }
        Port row;
        bool bad = false;
        if (!json_string_field(item, "tool", row.tool, bad) || !json_string_field(item, "verb", row.verb, bad) ||
            !json_string_field(item, "status", row.status, bad) || !json_string_field(item, "nexus", row.nexus, bad) ||
            !json_string_field(item, "scope", row.scope, bad) ||
            !json_string_field(item, "evidence", row.evidence, bad) || bad) {
            cat.error = "toolkit assets: ports.json: a row field is not a string";
            return cat;
        }
        cat.rows.push_back(std::move(row));
    }
    if (!read_asset("help.json", raw)) {
        cat.error = "toolkit assets: help.json is missing";
        return cat;
    }
    if (!broker::parse_json(raw, root, why, true, 8u * 1024u * 1024u) || !root.is_object()) {
        cat.error = "toolkit assets: help.json: " + why;
        return cat;
    }
    for (const auto& fam : root.object_val) {
        if (!fam.second.is_object()) {
            cat.error = "toolkit assets: help.json: " + fam.first + " is not an object";
            return cat;
        }
        std::map<std::string, std::string> topics;
        for (const auto& topic : fam.second.object_val) {
            if (!topic.second.is_string()) {
                cat.error = "toolkit assets: help.json: " + fam.first + " " + topic.first + " is not a string";
                return cat;
            }
            topics.emplace(topic.first, topic.second.string_val);
        }
        cat.books.emplace(fam.first, std::move(topics));
    }
    if (!read_asset("plays.txt", cat.plays)) {
        cat.error = "toolkit assets: plays.txt is missing";
        return cat;
    }
    if (!read_asset("schema.sql", cat.schema)) {
        cat.error = "toolkit assets: schema.sql is missing";
        return cat;
    }
    return cat;
}

const Catalog& catalog() {
    static const Catalog loaded = load_catalog();
    return loaded;
}

std::string join_comma(const std::vector<std::string>& names) {
    std::string out;
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (i != 0) out += ", ";
        out += names[i];
    }
    return out;
}

std::vector<std::string> families_of(const std::vector<Port>& rows) {
    std::vector<std::string> names;
    for (const Port& row : rows) {
        bool seen = false;
        for (const std::string& have : names) {
            if (have == row.tool) {
                seen = true;
                break;
            }
        }
        if (!seen) names.push_back(row.tool);
    }
    std::sort(names.begin(), names.end());
    return names;
}

std::string trim_copy(std::string_view s) {
    std::size_t b = 0;
    while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    std::size_t e = s.size();
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return std::string(s.substr(b, e - b));
}

std::string how_of(const Port& row) {
    if (row.status == "pending" || row.nexus.empty()) return "not a tool (" + row.scope + ")";
    int depth = 0;
    for (std::size_t i = 0; i < row.nexus.size(); ++i) {
        const char c = row.nexus[i];
        if (c == '(') {
            ++depth;
        } else if (c == ')' && depth > 0) {
            --depth;
        } else if (c == ';' && depth == 0) {
            return trim_copy(std::string_view(row.nexus).substr(0, i));
        }
    }
    return trim_copy(row.nexus);
}

std::string live_manual(std::string_view tool) {
    if (tool == "sprint") return kLiveSprint;
    return {};
}

std::string family_text(const std::vector<Port>& rows, const std::string& tool) {
    std::string out;
    out += tool;
    out += " (nova-";
    out += tool;
    out += ")\n";
    for (const Port& row : rows) {
        if (row.tool != tool) continue;
        out += "  ";
        out += row.verb;
        out += ": ";
        out += how_of(row);
        out += '\n';
    }
    const std::string live = live_manual(tool);
    if (!live.empty()) {
        out += "  ";
        out += live;
        out += '\n';
    }
    return out;
}

std::string catalog_summary(const std::vector<Port>& rows) {
    const std::vector<std::string> names = families_of(rows);
    std::string out;
    out += "Catalog: ";
    out += std::to_string(rows.size());
    out += " verbs in ";
    out += std::to_string(names.size());
    out += " families (the summary; rows are long).\n";
    for (const std::string& fam : names) {
        std::map<std::string, int> count;
        int total = 0;
        for (const Port& row : rows) {
            if (row.tool != fam) continue;
            ++count[row.status];
            ++total;
        }
        std::string statuses;
        for (const auto& kv : count) {
            if (!statuses.empty()) statuses += ", ";
            statuses += std::to_string(kv.second);
            statuses += ' ';
            statuses += kv.first;
        }
        out += "  ";
        out += fam;
        out += ": ";
        out += std::to_string(total);
        out += " verbs (";
        out += statuses;
        out += ")\n";
    }
    out +=
        "A family's rows: {\"action\":\"catalog\",\"tool\":\"<family>\"}; one verb's: add \"name\". Every row: add "
        "\"full\":true (about 30 KB). The verbs by family with the tool that runs each: {\"action\":\"help\"}.\n";
    return out;
}

std::string head_of(std::string_view text, std::string_view what, bool full) {
    if (full || text.size() <= kAnswerCap) return std::string(text);
    const std::string_view window = text.substr(0, kAnswerCap);
    const std::size_t nl = window.rfind('\n');
    std::size_t cut = kAnswerCap;
    if (nl != std::string_view::npos) cut = nl + 1;
    std::string out(text.substr(0, cut));
    out += "\n[";
    out += what;
    out += " is ";
    out += std::to_string(text.size());
    out += " bytes; this is the first ";
    out += std::to_string(cut);
    out += ". Ask again with \"full\": true for all of it.]\n";
    return out;
}

std::string row_line(const Port& row) {
    std::string out;
    out += row.tool;
    out += ' ';
    out += row.verb;
    out += kDash;
    out += row.status;
    if (!row.nexus.empty()) {
        out += kDash;
        out += row.nexus;
    }
    out += kDash;
    out += row.scope;
    out += kDash;
    out += row.evidence;
    out += '\n';
    return out;
}

CallResult help_of(const Catalog& cat, std::string_view tool, std::string_view name) {
    const std::vector<std::string> names = families_of(cat.rows);
    if (tool.empty() && name.empty()) {
        std::string out = kIntro;
        out += "Families: ";
        out += join_comma(names);
        out += ".\n";
        for (const std::string& fam : names) {
            out += '\n';
            out += family_text(cat.rows, fam);
        }
        return ok_text(std::move(out));
    }
    if (tool.empty()) {
        std::string out;
        for (const Port& row : cat.rows) {
            if (row.verb != name) continue;
            out += row.tool;
            out += ' ';
            out += row.verb;
            out += ": ";
            out += how_of(row);
            out += '\n';
        }
        if (out.empty()) {
            return fail("unknown help topic " + go_quote(name) +
                        ": no family has that verb; give tool (one of " + join_comma(names) +
                        "), or leave both out for the whole catalog");
        }
        return ok_text(std::move(out));
    }
    bool known = false;
    for (const std::string& fam : names) {
        if (fam == tool) {
            known = true;
            break;
        }
    }
    if (!known) {
        return fail("unknown help topic tool=" + go_quote(tool) + ": the families are " + join_comma(names) +
                    "; leave tool out for the whole catalog");
    }
    const std::string tool_s(tool);
    if (name.empty()) {
        std::string manual;
        const auto fam = cat.books.find(tool_s);
        if (fam != cat.books.end()) {
            const auto topic = fam->second.find("");
            if (topic != fam->second.end()) manual = topic->second;
        }
        if (!manual.empty() && (manual.back() != '\n')) manual.push_back('\n');
        manual += "\nIn nexus:\n";
        manual += family_text(cat.rows, tool_s);
        return ok_text(std::move(manual));
    }
    const auto fam = cat.books.find(tool_s);
    if (fam != cat.books.end()) {
        const auto topic = fam->second.find(std::string(name));
        if (topic != fam->second.end()) return ok_text(topic->second);
    }
    std::vector<std::string> topics;
    for (const Port& row : cat.rows) {
        if (row.tool != tool) continue;
        if (row.verb == name) {
            std::string line;
            line += row.tool;
            line += ' ';
            line += row.verb;
            line += ": ";
            line += how_of(row);
            line += '\n';
            const std::string live = live_manual(tool);
            if (!live.empty()) {
                line += live;
                line += '\n';
            }
            return ok_text(std::move(line));
        }
        topics.push_back(row.verb);
    }
    return fail("unknown help topic " + tool_s + " " + go_quote(name) + ": " + tool_s + "'s topics are " +
                join_comma(topics));
}

bool play_known(const std::string& plays, std::string_view name) {
    std::size_t i = 0;
    while (i < plays.size()) {
        std::size_t nl = plays.find('\n', i);
        if (nl == std::string::npos) nl = plays.size();
        std::string_view line(plays.data() + i, nl - i);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        std::size_t a = 0;
        while (a < line.size() && std::isspace(static_cast<unsigned char>(line[a]))) ++a;
        std::size_t b = a;
        while (b < line.size() && !std::isspace(static_cast<unsigned char>(line[b]))) ++b;
        if (b > a && line.substr(a, b - a) == name) return true;
        if (nl == plays.size()) break;
        i = nl + 1;
    }
    return false;
}

std::string parent_dir(std::string_view path) {
    while (path.size() > 1 && (path.back() == '/' || path.back() == '\\')) {
        path.remove_suffix(1);
    }
    const std::size_t slash = path.find_last_of("/\\");
    if (slash == std::string_view::npos) return ".";
    if (slash == 0) return std::string(path.substr(0, 1));
    return std::string(path.substr(0, slash));
}

std::string path_join(std::string_view dir, std::string_view rel) {
    if (dir.empty()) return std::string(rel);
    if (rel.empty()) return std::string(dir);
    std::string out(dir);
#if defined(_WIN32)
    constexpr char kSep = '\\';
#else
    constexpr char kSep = '/';
#endif
    if (out.back() != '/' && out.back() != '\\') out.push_back(kSep);
    for (char c : rel) {
        out.push_back(c == '/' ? kSep : c);
    }
    return out;
}

std::string output_error_reason(const HostOutput& out) {
    if (!out.error.empty()) return out.error;
    if (out.timed_out) return "timed out";
    return "exit status " + std::to_string(out.exit_code);
}

CallResult fleet_run(std::string_view action, std::string_view name, const std::string& plays, const HostRunner* runner) {
    const bool known = play_known(plays, name);
    const bool is_check = (action == "check" && name.empty());
    const bool is_plan = (action == "plan" && known);
    if (!is_check && !is_plan) {
        return fail("unknown fleet operation or play");
    }
    if (runner == nullptr) {
        return fail("fleet controller refused: the application layer does not run ansible");
    }
    std::string exe;
    std::string err;
    if (!runner->executable_path(exe, err)) {
        return fail("fleet controller: " + err);
    }
    const std::string root = path_join(parent_dir(parent_dir(exe)), "drivers/fleet");
    std::string tmp;
    if (!runner->make_temp_dir("nexus-fleet-", tmp, err)) {
        return fail("fleet controller: " + err);
    }
    struct TempDirGuard {
        const HostRunner* runner;
        std::string dir;
        ~TempDirGuard() { runner->remove_dir(dir); }
    } guard{runner, tmp};

    HostCommand cmd;
    cmd.program = path_join(root, "python/bin/python3.13");
    cmd.argv = {cmd.program, "-IB", "-m", "ansible.cli.playbook"};
    if (is_check) {
        cmd.argv.emplace_back("--version");
    } else {
        cmd.argv.emplace_back("--list-tasks");
        cmd.argv.emplace_back("-i");
        cmd.argv.push_back(path_join(root, "inventory.ini"));
        cmd.argv.push_back(path_join(root, "plays/" + std::string(name) + ".yml"));
    }
    cmd.cwd = tmp;
    cmd.env = {
        "HOME=" + tmp,
        "TMPDIR=" + tmp,
        "PATH=/usr/bin:/bin",
        "LANG=C.UTF-8",
        "ANSIBLE_CONFIG=" + path_join(root, "ansible.cfg"),
        "ANSIBLE_COLLECTIONS_PATH=" + path_join(root, "collections"),
        "ANSIBLE_NOCOLOR=1",
    };
    cmd.timeout_seconds = 10;
    const HostOutput out = runner->run(cmd);
    if (!out.error.empty() || out.timed_out || out.exit_code != 0) {
        const std::string why = output_error_reason(out);
        const std::string trimmed = trim_copy(out.combined_output);
        if (trimmed.empty()) return fail("fleet controller: " + why);
        return fail("fleet controller: " + why + " " + trimmed);
    }
    return ok_text(out.combined_output);
}

CallResult sandbox_run(std::string_view action, const HostRunner* runner) {
    if (runner == nullptr) {
        return fail("sandbox " + std::string(action) +
                    " refused: the application layer does not spawn nexus-sandbox");
    }
    std::string exe;
    std::string err;
    if (!runner->executable_path(exe, err)) {
        return fail("sandbox " + std::string(action) + " failed: (" + err + ")");
    }
    HostCommand cmd;
#if defined(_WIN32)
    cmd.program = path_join(parent_dir(exe), "nexus-sandbox.exe");
#else
    cmd.program = path_join(parent_dir(exe), "nexus-sandbox");
#endif
    cmd.argv = {cmd.program, std::string(action)};
    cmd.env = {"PATH=/usr/bin:/bin"};
    cmd.timeout_seconds = 12;
    const HostOutput out = runner->run(cmd);
    if (!out.error.empty() || out.timed_out || out.exit_code != 0) {
        const std::string why = output_error_reason(out);
        return fail("sandbox " + std::string(action) + " failed: " + trim_copy(out.combined_output) + " (" + why + ")");
    }
    return ok_text(out.combined_output);
}

CallResult unsupported(std::string_view action, std::string_view tool, std::string_view name) {
    return fail("unsupported toolkit operation (action " + go_quote(action) + ", tool " + go_quote(tool) + ", name " +
                go_quote(name) + "): " + kOperations);
}

}  // namespace

CallResult call_fields(std::string_view action, std::string_view tool, std::string_view name, bool full) {
    return call_fields(action, tool, name, full, nullptr);
}

CallResult call_fields(std::string_view action, std::string_view tool, std::string_view name, bool full,
                       const HostRunner* runner) {
    const Catalog& cat = catalog();
    if (!cat.error.empty()) return fail(cat.error);
    if (action == "catalog") {
        if (tool.empty() && name.empty() && !full) return ok_text(catalog_summary(cat.rows));
        std::string out;
        for (const Port& row : cat.rows) {
            if ((tool.empty() || row.tool == tool) && (name.empty() || row.verb == name)) out += row_line(row);
        }
        if (out.empty()) return fail("unknown upstream tool or verb");
        return ok_text(std::move(out));
    }
    if (action == "help") return help_of(cat, tool, name);
    if (action == "plays") {
        if (tool == "fleet" && name.empty()) return ok_text(cat.plays);
    } else if (action == "show") {
        if (tool == "fleet" && !name.empty()) {
            for (const std::string& file : fleet_names()) {
                if (name == stem_of(file)) {
                    std::string text;
                    if (!read_asset(std::string("fleet/") + file, text)) {
                        return fail("toolkit assets: fleet/" + file + " is missing");
                    }
                    return ok_text(head_of(text, file, full));
                }
            }
            return fail("unknown bundled fleet play or file");
        }
    } else if (action == "schema") {
        if (tool == "config" && name.empty()) return ok_text(head_of(cat.schema, "schema.sql", full));
    } else if (action == "plan" || action == "check" || action == "probe") {
        if (tool == "fleet" && action != "probe") return fleet_run(action, name, cat.plays, runner);
        if (tool == "sandbox" && name.empty()) return sandbox_run(action, runner);
    }
    return unsupported(action, tool, name);
}

CallResult call_json(std::string_view raw) {
    return call_json(raw, nullptr);
}

CallResult call_json(std::string_view raw, const HostRunner* runner) {
    if (raw.size() > kMaxRequest) return fail("invalid toolkit request");
    broker::JsonValue root;
    std::string why;
    if (!broker::parse_json(raw, root, why, true) || !root.is_object()) return fail("invalid toolkit request");
    std::string action;
    std::string tool;
    std::string name;
    bool full = false;
    bool saw_action = false;
    bool saw_tool = false;
    bool saw_name = false;
    bool saw_full = false;
    for (const auto& kv : root.object_val) {
        std::string key;
        key.reserve(kv.first.size());
        for (unsigned char c : kv.first) key.push_back(static_cast<char>(std::tolower(c)));
        const broker::JsonValue& val = kv.second;
        if (key == "action" || key == "tool" || key == "name") {
            bool& saw = key == "action" ? saw_action : (key == "tool" ? saw_tool : saw_name);
            std::string& dst = key == "action" ? action : (key == "tool" ? tool : name);
            if (saw) return fail("invalid toolkit request");
            saw = true;
            if (val.is_null()) continue;
            if (!val.is_string()) return fail("invalid toolkit request");
            dst = val.string_val;
        } else if (key == "full") {
            if (saw_full) return fail("invalid toolkit request");
            saw_full = true;
            if (val.is_null()) continue;
            if (!val.is_bool()) return fail("invalid toolkit request");
            full = val.bool_val;
        } else {
            return fail("invalid toolkit request");
        }
    }
    return call_fields(action, tool, name, full, runner);
}

int mcp_main(int argc, char** argv, std::string_view stdin_data, std::string& stdout_text, std::string& stderr_text,
             const HostRunner* runner) {
    stdout_text.clear();
    stderr_text.clear();
    if (argc != 2 || argv == nullptr || argv[1] == nullptr || std::string_view(argv[1]) != "mcp-call") return 2;
    const CallResult ran = call_json(stdin_data, runner);
    if (!ran.ok) {
        stderr_text = ran.text;
        if (stderr_text.empty() || stderr_text.back() != '\n') stderr_text.push_back('\n');
        return 1;
    }
    stdout_text = ran.text;
    return 0;
}

}  // namespace nexus::app::toolkit
