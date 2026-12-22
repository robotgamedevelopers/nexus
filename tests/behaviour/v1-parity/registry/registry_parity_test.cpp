// v1-parity behaviour test, card registry: nexus_registry and nexus_config through v2's MCP surface (McpServer,
// tools/list and tools/call, the host nova bridge on), against v1's behaviour as data in
// tests/fixtures/v1-parity/registry/cases.json, with that directory's stub nova-config (synthetic records, no store, no
// network) as the only nova-config there is. Each case's text is v1's exactly; "<server>" in it is the server directory
// (where tool-grants lives). Expected to fail on v2 today wherever the feature is not ported yet: that is its point.
//
// Seams this test needs from v2, each found at compile time so the test builds before they exist:
//  - BrokerDirectory::server_dir (std::string): the server directory, whose tool-grants file (v1: "<ai> <capability>"
//    lines, mode 0600, owned by the server's login) grants registry.<kind>.<op> and config.<kind>.<op>. Absent: every
//    case that needs it fails, named.
//  - CallerContext::is_admin: v1's ais.json admin mark (present today).
//  - BrokerDirectory::raw_secrets_for_tests["NOVA_PG_CONFIG_PASSWORD"]: the registry password nova-config must get as
//    NOVA_PG_PASSWORD, and the AI must see only as <NOVA_PG_CONFIG_PASSWORD> (present today).
//
// Usage: v1_parity_registry_test [fixture-dir]. Exit 0 only when every case matches.

#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "app/broker/policy.h"
#include "app/broker/ssh_github.h"
#include "core/tests/check.h"

#include <cstdio>
#include <map>
#include <set>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

#ifndef NEXUS_V1_PARITY_REGISTRY_DIR
#define NEXUS_V1_PARITY_REGISTRY_DIR "tests/fixtures/v1-parity/registry"
#endif

namespace {

using namespace nexus::app::broker;
namespace fs = std::filesystem;

template <typename D, typename = void>
struct HasServerDir : std::false_type {};
template <typename D>
struct HasServerDir<D, std::void_t<decltype(std::declval<D&>().server_dir = std::string())>> : std::true_type {};

template <typename D>
bool set_server_dir(D& d, const std::string& path) {
    if constexpr (HasServerDir<D>::value) {
        d.server_dir = path;
        return true;
    } else {
        (void)d;
        (void)path;
        return false;
    }
}

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

void write_file(const fs::path& p, const std::string& text, mode_t mode) {
    {
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        out << text;
    }
    ::chmod(p.c_str(), mode);
}

std::string replace_all(std::string s, const std::string& from, const std::string& to) {
    for (std::size_t at = s.find(from); at != std::string::npos; at = s.find(from, at + to.size())) {
        s.replace(at, from.size(), to);
    }
    return s;
}

// Structural JSON equality, object keys in any order (v1's tools.json and v2's tools/list need not agree on order).
bool json_equal(const JsonValue& a, const JsonValue& b) {
    if (a.is_number() && b.is_number()) return a.as_double() == b.as_double();
    if (a.kind != b.kind) return false;
    switch (a.kind) {
        case JsonKind::null_v: return true;
        case JsonKind::bool_v: return a.bool_val == b.bool_val;
        case JsonKind::string_v: return a.string_val == b.string_val;
        case JsonKind::array_v:
            if (a.array_val.size() != b.array_val.size()) return false;
            for (std::size_t i = 0; i < a.array_val.size(); ++i) {
                if (!json_equal(a.array_val[i], b.array_val[i])) return false;
            }
            return true;
        case JsonKind::object_v:
            if (a.object_val.size() != b.object_val.size()) return false;
            for (const auto& kv : a.object_val) {
                const JsonValue* other = b.find(kv.first);
                if (other == nullptr || !json_equal(kv.second, *other)) return false;
            }
            return true;
        default: return false;
    }
}

struct Reply {
    bool is_error = false;
    std::string text;
    bool well_formed = false;
};

Reply tool_reply(const std::string& rpc) {
    Reply r;
    JsonValue doc;
    std::string why;
    if (!parse_json(rpc, doc, why)) return r;
    const JsonValue* res = doc.find("result");
    if (res == nullptr) {
        // A JSON-RPC error (unknown tool, bad arguments): v1 answers each case with a tool result, so this is a miss.
        r.text = "JSON-RPC: " + rpc;
        return r;
    }
    res->get_bool("isError", r.is_error);
    const JsonValue* content = res->find("content");
    if (content != nullptr && content->is_array() && !content->array_val.empty()) {
        content->array_val[0].get_string("text", r.text);
    }
    r.well_formed = true;
    return r;
}

int g_failed_cases = 0;

void miss(const std::string& name, const std::string& detail) {
    ++g_failed_cases;
    check::report(false, name.c_str(), __FILE__, __LINE__, detail);
}

CallerContext caller_for(const std::string& ai, bool admin) {
    CallerContext c;
    c.ai_name = ai;
    c.owner = "owner";
    c.workspace_org = "robotgamedevelopers";
    c.session_id = "sess-parity-" + ai;
    c.is_admin = admin;
    return c;
}

struct Workspace {
    fs::path base, server, bin;
};

Workspace make_workspace(const fs::path& fixture, int n) {
    Workspace w;
    w.base = fs::temp_directory_path() / ("nexus-v1-parity-registry-" + std::to_string(::getpid()) + "-" + std::to_string(n));
    std::error_code ec;
    fs::remove_all(w.base, ec);
    w.server = w.base / "server";
    w.bin = w.base / "bin";
    fs::create_directories(w.server, ec);
    fs::create_directories(w.bin, ec);
    ::chmod(w.base.c_str(), 0700);
    ::chmod(w.server.c_str(), 0700);
    ::chmod(w.bin.c_str(), 0700);
    write_file(w.bin / "nova-config", read_file(fixture / "nova-config"), 0755);
    return w;
}

BrokerConfig make_config(const Workspace& w, HostProcessRunner& runner, const std::string& secret,
                         const std::string& password, bool& seam) {
    BrokerConfig cfg;
    cfg.directory.owner = "owner";
    cfg.directory.nova_bin_dir = w.bin.string();
    cfg.directory.enable_host_nova_bridge = true;
    cfg.directory.raw_secrets_for_tests[secret] = password;
    seam = set_server_dir(cfg.directory, w.server.string());
    cfg.process_runner = &runner;
    cfg.inherited_env = {"PATH=/usr/bin:/bin", "HOME=" + w.base.string(),
                         "NOVA_PG_DSN=postgres://fixture@registry.invalid/fixture", "NOVA_PG_PASSWORD=" + password};
    return cfg;
}

void check_tools_list(const JsonValue& want_tools, const fs::path& fixture) {
    HostProcessRunner runner;
    Workspace w = make_workspace(fixture, 0);
    bool seam = false;
    McpServer srv(make_config(w, runner, "NOVA_PG_CONFIG_PASSWORD", "unused", seam));
    const std::string list = srv.handle_json(caller_for("wren", false), R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})");
    JsonValue doc;
    std::string why;
    const JsonValue* tools = nullptr;
    if (parse_json(list, doc, why) && doc.find("result") != nullptr) tools = doc.find("result")->find("tools");
    for (const auto& kv : want_tools.object_val) {
        const std::string name = "tools/list " + kv.first;
        const JsonValue* got = nullptr;
        if (tools != nullptr && tools->is_array()) {
            for (const JsonValue& t : tools->array_val) {
                std::string n;
                if (t.get_string("name", n) && n == kv.first) got = &t;
            }
        }
        if (got == nullptr) {
            miss(name, "not listed");
            continue;
        }
        std::string want_desc, got_desc;
        kv.second.get_string("description", want_desc);
        got->get_string("description", got_desc);
        if (want_desc != got_desc) miss(name + " description", "got:  " + got_desc + "\n    want: " + want_desc);
        else check::report(true, "", __FILE__, __LINE__);
        const JsonValue* want_schema = kv.second.find("inputSchema");
        const JsonValue* got_schema = got->find("inputSchema");
        if (want_schema == nullptr || got_schema == nullptr || !json_equal(*want_schema, *got_schema)) {
            miss(name + " inputSchema", "got:  " + (got_schema ? dump_json(*got_schema) : std::string("none")) +
                                            "\n    want: " + (want_schema ? dump_json(*want_schema) : std::string("none")));
        } else {
            check::report(true, "", __FILE__, __LINE__);
        }
    }
    std::error_code ec;
    fs::remove_all(w.base, ec);
}

}  // namespace

int main(int argc, char** argv) {
    const fs::path fixture = argc > 1 ? fs::path(argv[1]) : fs::path(NEXUS_V1_PARITY_REGISTRY_DIR);
    JsonValue doc;
    std::string why;
    if (!parse_json(read_file(fixture / "cases.json"), doc, why)) {
        std::fprintf(stderr, "cannot read %s/cases.json: %s\n", fixture.c_str(), why.c_str());
        return 2;
    }
    const JsonValue* callers = doc.find("callers");
    const JsonValue* cases = doc.find("cases");
    const JsonValue* password = doc.find("registry_password");
    std::string secret, value, placeholder = "<server>";
    if (password) {
        password->get_string("secret", secret);
        password->get_string("value", value);
    }
    doc.get_string("server_placeholder", placeholder);
    if (callers == nullptr || cases == nullptr || !cases->is_array() || secret.empty()) {
        std::fprintf(stderr, "cases.json is not the fixture this test reads\n");
        return 2;
    }
    JsonValue ovdoc;
    std::map<std::string, const JsonValue*> overrides;
    const fs::path ov_path = fixture / "overrides.json";
    if (fs::exists(ov_path)) {
        if (!parse_json(read_file(ov_path), ovdoc, why)) {
            std::fprintf(stderr, "cannot read %s: %s\n", ov_path.string().c_str(), why.c_str());
            return 2;
        }
        const JsonValue* ovs = ovdoc.find("cases");
        if (ovs == nullptr || !ovs->is_array()) {
            std::fprintf(stderr, "overrides.json has no cases array\n");
            return 2;
        }
        for (const JsonValue& ov : ovs->array_val) {
            std::string oname, reason;
            ov.get_string("name", oname);
            ov.get_string("reason", reason);
            if (oname.empty() || reason.empty()) {
                std::fprintf(stderr, "overrides.json entry needs a name and a reason\n");
                return 2;
            }
            if (!overrides.emplace(oname, &ov).second) {
                std::fprintf(stderr, "overrides.json repeats %s\n", oname.c_str());
                return 2;
            }
        }
    }
    std::set<std::string> applied;
    int differ_n = 0;


    if (const JsonValue* tl = doc.find("tools_list")) check_tools_list(*tl, fixture);

    bool seam_reported = false;
    int n = 0;
    for (const JsonValue& c : cases->array_val) {
        ++n;
        std::string name, case_name, tool, ai, stub_mode;
        c.get_string("name", case_name);
        c.get_string("tool", tool);
        c.get_string("caller", ai);
        c.get_string("stub_mode", stub_mode);
        name = tool + ": " + case_name;
        bool admin = false;
        if (const JsonValue* who = callers->find(ai)) who->get_bool("admin", admin);
        const JsonValue* arguments = c.find("arguments");
        const JsonValue* expect = c.find("expect");
        bool want_error = false;
        std::string want_text;
        expect->get_bool("is_error", want_error);
        expect->get_string("text", want_text);
        const JsonValue* ran = c.find("ran");
        if (const auto found = overrides.find(case_name); found != overrides.end()) {
            const JsonValue* ov = found->second;
            if (const JsonValue* ex = ov->find("expect")) {
                ex->get_bool("is_error", want_error);
                ex->get_string("text", want_text);
            }
            if (ov->find("ran") != nullptr) ran = ov->find("ran");
            std::string reason;
            ov->get_string("reason", reason);
            ++differ_n;
            applied.insert(case_name);
            std::printf("differ from v1: %s: %s\n", case_name.c_str(), reason.c_str());
        }


        Workspace w = make_workspace(fixture, n);
        HostProcessRunner runner;
        bool seam = false;
        McpServer srv(make_config(w, runner, secret, value, seam));
        const JsonValue* grants = c.find("grants");
        const bool needs_server = grants != nullptr || want_text.find(placeholder) != std::string::npos;
        if (!seam && needs_server) {
            if (!seam_reported) {
                std::fprintf(stderr, "v2 has no BrokerDirectory::server_dir: no tool-grants, no <server> in a refusal\n");
                seam_reported = true;
            }
        }
        if (grants != nullptr) {
            std::string text, mode;
            grants->get_string("text", text);
            grants->get_string("mode", mode);
            write_file(w.server / "tool-grants", text, mode == "0644" ? 0644 : 0600);
        }
        if (!stub_mode.empty()) write_file(w.bin / "nova-config.mode", stub_mode + "\n", 0600);

        const std::string rpc = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(n) +
                                ",\"method\":\"tools/call\",\"params\":{\"name\":\"" + tool +
                                "\",\"arguments\":" + dump_json(*arguments) + "}}";
        const Reply got = tool_reply(srv.handle_json(caller_for(ai, admin), rpc));
        want_text = replace_all(want_text, placeholder, w.server.string());

        std::string detail;
        if (!got.well_formed) detail += "no tool result: " + got.text + "\n    ";
        if (got.is_error != want_error) {
            detail += std::string("isError ") + (got.is_error ? "true" : "false") + ", want " +
                      (want_error ? "true" : "false") + "\n    ";
        }
        if (got.text != want_text) detail += "text\n    got:  " + got.text + "\n    want: " + want_text + "\n    ";

        // What nova-config was run with: nothing for a refusal, else exactly the argv v1 gives it (no --as, no flag).
        const std::string calls = read_file(w.bin / "nova-config.calls");
        std::string want_calls;
        if (ran != nullptr && ran->is_array() && !ran->array_val.empty()) {
            for (std::size_t i = 0; i < ran->array_val.size(); ++i) {
                want_calls += (i ? "|" : "") + ran->array_val[i].string_val;
            }
            want_calls += "\n";
        }
        if (tool == "nexus_registry" && calls != want_calls) {
            detail += "nova-config ran\n    got:  " + (calls.empty() ? std::string("(nothing)\n") : calls) +
                      "    want: " + (want_calls.empty() ? std::string("(nothing)\n") : want_calls);
        }
        if (!seam && needs_server) detail += "(v2 has no server_dir seam for tool-grants)\n";
        if (detail.empty()) check::report(true, "", __FILE__, __LINE__);
        else miss(name, detail);

        std::error_code ec;
        fs::remove_all(w.base, ec);
    }
    for (const auto& kv : overrides) {
        if (!applied.count(kv.first)) {
            std::fprintf(stderr, "override names no case: %s\n", kv.first.c_str());
            return 2;
        }
    }
    std::printf("v1_parity_registry: %d cases, %d named differences, %d failed\n", n, differ_n, g_failed_cases);
    return check::finish("v1_parity_registry_test");
}
