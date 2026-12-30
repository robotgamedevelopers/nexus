// v1 parity, card ws-tools: nexus_sprint, nexus_tools and nexus_go_cache_clean, the three passthrough tools. Drives v2's
// MCP surface (McpServer::handle_json: tools/list, then tools/call for every case of
// tests/fixtures/v1-parity/ws-tools/cases.json) and compares what v2 does with what v1 (main 01058c7a) does: the
// result's isError and exact text, and each program the call ran (the fixture's stub binaries, real processes started by
// v2's HostProcessRunner): its argv and the environment names the case names (a null value: must not be set).
//
// The stubs (tests/fixtures/v1-parity/ws-tools/stubs) are copied into a temporary release tree laid out as v1's:
//   <root>/release/bin                         nova-sprint, nova-go-cache-clean, nexus-sandbox (BrokerDirectory::nova_bin_dir)
//   <root>/release/drivers/fleet/python/bin    python3.13, the fleet controller nexus_tools plan and check run
//   <root>/work/<ai>                           each AI's own directory (BrokerDirectory::ai_work_root_base)
//   <root>/gocache/go-build                    a Go build cache (its README carries the go command's mark)
// Each stub appends what it was given to calls.log beside it; nothing else is written, nothing reaches the network.
// One case (gc-timed-out) waits for its 1 s timeoutSeconds, as v1 does; the stub it runs sleeps 30 s.
//
// Expected to fail on v2 at 2542e007f: its nexus_tools answers one fixed line; its nexus_sprint puts --as before the
// arguments, has no hook-in-first answer, no stdin, no path rule and no output rewriting; its nexus_go_cache_clean takes
// action/args, not cache/ageMinutes/pressedMinutes/warnPercent, and gives no "Exit N" result.
// Usage: v1_parity_ws_tools_test [cases.json] (default: the path CMake compiled in).
#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "app/broker/policy.h"
#include "app/broker/ssh_github.h"
#include "../common/v1_check.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

#ifndef NEXUS_V1_PARITY_WS_TOOLS_CASES
#define NEXUS_V1_PARITY_WS_TOOLS_CASES ""
#endif

namespace {

using namespace nexus::app::broker;
namespace fs = std::filesystem;

// One counted check of the fixture case `id`.
void expect(bool ok, const std::string& id, const std::string& what) {
    v1p::Case kase(id);
    CHECK_V1(ok, what);
}

std::string shown(const std::string& s, std::size_t max = 600) {
    std::string out = "\"";
    for (char c : s.substr(0, max)) {
        if (c == '\n') out += "\\n";
        else if (c == '\t') out += "\\t";
        else if (c == '"') out += "\\\"";
        else if (static_cast<unsigned char>(c) < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\x%02x", c & 0xff); out += b; }
        else out += c;
    }
    return out + (s.size() > max ? "\"... (" + std::to_string(s.size()) + " bytes)" : "\"");
}

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void write_file(const fs::path& p, const std::string& data) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << data;
}

std::map<std::string, std::string> g_places;

std::string placed(std::string s) {
    for (const auto& [key, value] : g_places) {
        for (std::size_t at = s.find(key); at != std::string::npos; at = s.find(key, at + value.size())) {
            s.replace(at, key.size(), value);
        }
    }
    return s;
}

JsonValue placed(const JsonValue& v) {
    if (v.is_string()) return JsonValue::make_string(placed(v.string_val));
    if (v.is_array()) {
        JsonValue out = JsonValue::make_array();
        for (const auto& e : v.array_val) out.array_val.push_back(placed(e));
        return out;
    }
    if (v.is_object()) {
        JsonValue out = JsonValue::make_object();
        for (const auto& [k, e] : v.object_val) out.set(k, placed(e));
        return out;
    }
    return v;
}

struct Call {
    std::string program;
    std::vector<std::string> argv;
    std::map<std::string, std::string> env;
};

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::size_t start = 0;
    for (std::size_t at = s.find(sep); at != std::string::npos; at = s.find(sep, start)) {
        out.push_back(s.substr(start, at - start));
        start = at + 1;
    }
    out.push_back(s.substr(start));
    return out;
}

std::vector<Call> read_calls(const std::vector<fs::path>& logs) {
    std::vector<Call> out;
    for (const auto& log : logs) {
        if (!fs::exists(log)) continue;
        Call cur;
        bool open = false;
        for (const std::string& line : split(read_file(log), '\n')) {
            const std::vector<std::string> parts = split(line, '\t');
            if (parts[0] == "call" && parts.size() >= 2) {
                cur = Call{parts[1], std::vector<std::string>(parts.begin() + 2, parts.end()), {}};
                open = true;
            } else if (parts[0] == "env" && parts.size() >= 2 && open) {
                const std::string kv = line.substr(4);
                const auto eq = kv.find('=');
                cur.env[kv.substr(0, eq)] = eq == std::string::npos ? "" : kv.substr(eq + 1);
            } else if (parts[0] == "end" && open) {
                out.push_back(cur);
                open = false;
            }
        }
    }
    return out;
}

std::string joined(const std::vector<std::string>& v) {
    std::string out = "[";
    for (std::size_t i = 0; i < v.size(); ++i) out += (i ? ", " : "") + shown(v[i]);
    return out + "]";
}

void copy_stub(const fs::path& from, const fs::path& to_dir, const std::string& name) {
    std::error_code ec;
    fs::copy_file(from / name, to_dir / name, fs::copy_options::overwrite_existing, ec);
#if !defined(_WIN32)
    ::chmod((to_dir / name).c_str(), name == "stub-log.sh" ? 0644 : 0755);
#endif
}

// tools/list against v1's input schemas (schemas.json): property names, required, and each property's type, enum,
// pattern, minimum and maximum; additionalProperties false.
void check_schemas(McpServer& srv, const CallerContext& caller, const JsonValue& v1) {
    JsonValue reply;
    std::string why;
    const std::string raw = srv.handle_json(caller, R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})");
    if (!parse_json(raw, reply, why)) {
        expect(false, "schemas", "tools/list did not answer JSON: " + why);
        return;
    }
    const JsonValue* result = reply.find("result");
    const JsonValue* tools = result ? result->find("tools") : nullptr;
    const JsonValue* want_tools = v1.find("tools");
    if (!want_tools) return;
    for (const auto& [name, want] : want_tools->object_val) {
        const std::string id = "schema-" + name;
        const JsonValue* got = nullptr;
        if (tools && tools->is_array()) {
            for (const auto& t : tools->array_val) {
                std::string n;
                if (t.get_string("name", n) && n == name) got = t.find("inputSchema");
            }
        }
        expect(got != nullptr, id, "tools/list does not offer " + name + " with an inputSchema");
        if (!got) continue;
        bool addl = true;
        got->get_bool("additionalProperties", addl);
        expect(!addl, id, "additionalProperties is not false");
        auto names = [](const JsonValue* v) {
            std::set<std::string> out;
            if (v && v->is_array()) for (const auto& e : v->array_val) out.insert(e.string_val);
            return out;
        };
        expect(names(got->find("required")) == names(want.find("required")), id, "required differs from v1's");
        const JsonValue* gp = got->find("properties");
        const JsonValue* wp = want.find("properties");
        std::set<std::string> gk, wk;
        if (gp) for (const auto& [k, _] : gp->object_val) gk.insert(k);
        if (wp) for (const auto& [k, _] : wp->object_val) wk.insert(k);
        std::string gks, wks;
        for (const auto& k : gk) gks += k + " ";
        for (const auto& k : wk) wks += k + " ";
        expect(gk == wk, id, "properties [" + gks + "], v1 has [" + wks + "]");
        if (!wp || !gp) continue;
        for (const auto& [k, wv] : wp->object_val) {
            const JsonValue* gv = gp->find(k);
            if (!gv) continue;
            for (const char* field : {"type", "pattern"}) {
                std::string a, b;
                wv.get_string(field, b);
                gv->get_string(field, a);
                expect(a == b, id, k + "." + field + " is " + shown(a) + ", v1's is " + shown(b));
            }
            for (const char* field : {"minimum", "maximum"}) {
                std::int64_t a = -1, b = -1;
                const bool hb = wv.get_int(field, b);
                const bool ha = gv->get_int(field, a);
                expect(ha == hb && a == b, id, k + "." + field + " differs from v1's");
            }
            expect(names(gv->find("enum")) == names(wv.find("enum")), id, k + ".enum differs from v1's");
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
#if defined(_WIN32)
    std::puts("v1_parity_ws_tools_test: skipped on Windows (the stubs are POSIX shell scripts)");
    return 0;
#else
    v1p::card("v1_parity_ws_tools_test");
    // nexus_sprint, nexus_tools and go-cache-clean are not v1s helpers (rows 1.5, 1.7).
    v1p::expected_fail({
        {"tk-plan-health", "nexus_sprint, nexus_tools and go-cache-clean are not v1s helpers"},
        {"tk-plan-fails", "nexus_sprint, nexus_tools and go-cache-clean are not v1s helpers"},
        {"tk-plan-unknown-play", "nexus_sprint, nexus_tools and go-cache-clean are not v1s helpers"},
        {"tk-check-fleet", "nexus_sprint, nexus_tools and go-cache-clean are not v1s helpers"},
        {"tk-check-fleet-named", "nexus_sprint, nexus_tools and go-cache-clean are not v1s helpers"},
        {"tk-check-sandbox", "nexus_sprint, nexus_tools and go-cache-clean are not v1s helpers"},
        {"tk-probe-sandbox-fails", "nexus_sprint, nexus_tools and go-cache-clean are not v1s helpers"},
        {"tk-probe-fleet", "nexus_sprint, nexus_tools and go-cache-clean are not v1s helpers"},
        {"tk-check-sandbox-named", "nexus_sprint, nexus_tools and go-cache-clean are not v1s helpers"},
        {"sp-take", "nexus_sprint, nexus_tools and go-cache-clean are not v1s helpers"},
        {"sp-help-cold", "nexus_sprint, nexus_tools and go-cache-clean are not v1s helpers"},
        {"sp-unseen-line", "nexus_sprint, nexus_tools and go-cache-clean are not v1s helpers"},
        {"sp-hook-in-first-worker", "nexus_sprint, nexus_tools and go-cache-clean are not v1s helpers"},
        {"sp-coordinator-verb-from-worker-row", "nexus_sprint, nexus_tools and go-cache-clean are not v1s helpers"},
        {"sp-hook-in-first-coordinator", "nexus_sprint, nexus_tools and go-cache-clean are not v1s helpers"},
        {"sp-work-board-no-fix", "nexus_sprint, nexus_tools and go-cache-clean are not v1s helpers"},
        {"sp-refusal-for-another-ai", "nexus_sprint, nexus_tools and go-cache-clean are not v1s helpers"},
        {"sp-hook-verb-no-fix", "nexus_sprint, nexus_tools and go-cache-clean are not v1s helpers"},
        {"sp-exit-status-passes", "nexus_sprint, nexus_tools and go-cache-clean are not v1s helpers"},
        {"sp-brief-outside", "nexus_sprint, nexus_tools and go-cache-clean are not v1s helpers"},
        {"sp-brief-tilde", "nexus_sprint, nexus_tools and go-cache-clean are not v1s helpers"},
        {"sp-as-refused", "nexus_sprint, nexus_tools and go-cache-clean are not v1s helpers"},
        {"sp-as-eq-refused", "nexus_sprint, nexus_tools and go-cache-clean are not v1s helpers"},
        {"sp-as-single-dash-refused", "nexus_sprint, nexus_tools and go-cache-clean are not v1s helpers"},
    });
    {
    const fs::path cases_path = argc > 1 ? fs::path(argv[1]) : fs::path(NEXUS_V1_PARITY_WS_TOOLS_CASES);
    const fs::path fixture = cases_path.parent_path();
    JsonValue doc, schemas;
    std::string why;
    if (!parse_json(read_file(cases_path), doc, why, false, 64u * 1024u * 1024u) ||
        !parse_json(read_file(fixture / "schemas.json"), schemas, why, false, 64u * 1024u * 1024u))
        SETUP(false, "cannot read the fixture at " + fixture.string() + ": " + why);

    std::error_code ec;
    const fs::path root = fs::weakly_canonical(fs::temp_directory_path(ec), ec) /
                          ("v1parity-ws-tools-" + std::to_string(::getpid()));
    fs::remove_all(root, ec);
    const fs::path bin = root / "release" / "bin";
    const fs::path fleet_root = root / "release" / "drivers" / "fleet";
    const fs::path py = fleet_root / "python" / "bin";
    const fs::path work = root / "work";
    const fs::path cache = root / "gocache" / "go-build";
    const fs::path notcache = root / "notcache";
    for (const auto& d : {bin, py, work / "quill", work / "marlow", cache, notcache, root / "home"}) fs::create_directories(d, ec);
    write_file(cache / "README",
               "This directory holds cached build artifacts from the Go build system.\nSee golang.org to learn more about Go.\n");
    for (const char* s : {"nova-sprint", "nova-go-cache-clean", "nexus-sandbox", "stub-log.sh"}) copy_stub(fixture / "stubs", bin, s);
    for (const char* s : {"python3.13", "stub-log.sh"}) copy_stub(fixture / "stubs", py, s);
    const std::vector<fs::path> logs = {bin / "calls.log", py / "calls.log"};
    g_places = {{"{workdir}", (work / "quill").string()}, {"{cache}", cache.string()}, {"{notcache}", notcache.string()},
                {"{fleet_root}", fleet_root.string()}, {"{bin}", bin.string()}};

    HostProcessRunner runner;
    MemoryAuditSink audit;
    BrokerConfig cfg;
    cfg.directory.owner = "glenn";
    cfg.directory.ai_work_root_base = work.string();
    cfg.directory.nova_bin_dir = bin.string();
    cfg.directory.enable_host_nova_bridge = true;
    cfg.process_runner = &runner;
    cfg.audit_sink = &audit;
    // The server's own environment, as v1's driver had it: a zone that is not UTC, so a nova-* time printed without
    // v1's TZ=UTC shows.
    cfg.inherited_env = {"PATH=/usr/bin:/bin", "HOME=" + (root / "home").string(), "TZ=America/New_York", "LANG=C"};
    McpServer srv(std::move(cfg));

    const CallerContext quill{"quill", "glenn", "mas-bandwidth", false, "sess-ws-tools-quill", false, {}, {}, ""};
    const CallerContext marlow{"marlow", "glenn", "mas-bandwidth", true, "sess-ws-tools-marlow", false, {}, {}, ""};

    check_schemas(srv, quill, schemas);

    int id = 10, cases = 0;
    const JsonValue* list = doc.find("cases");
    for (const auto& c : list ? list->array_val : JsonValue::Array{}) {
        std::string cid, tool, caller;
        c.get_string("id", cid);
        c.get_string("tool", tool);
        c.get_string("caller", caller);
        const JsonValue* args = c.find("args");
        const JsonValue* e = c.find("expect");
        if (!args || !e) continue;
        ++cases;
        for (const auto& log : logs) fs::remove(log, ec);

        const std::string rpc = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id++) +
                                ",\"method\":\"tools/call\",\"params\":{\"name\":\"" + tool +
                                "\",\"arguments\":" + dump_json(placed(*args)) + "}}";
        const std::string raw = srv.handle_json(caller == "marlow" ? marlow : quill, rpc);
        JsonValue reply;
        bool is_error = false, have_result = false;
        std::string text;
        if (parse_json(raw, reply, why)) {
            if (const JsonValue* r = reply.find("result")) {
                have_result = true;
                r->get_bool("isError", is_error);
                if (const JsonValue* content = r->find("content"); content && content->is_array() && !content->array_val.empty()) {
                    content->array_val[0].get_string("text", text);
                }
            } else if (const JsonValue* err = reply.find("error")) {
                // A JSON-RPC error (an unknown tool, a malformed call) is a refusal too.
                is_error = true;
                err->get_string("message", text);
            }
        }
        bool want_error = false, schema_level = false;
        e->get_bool("is_error", want_error);
        e->get_bool("schema_level", schema_level);
        expect(is_error == want_error, cid,
               std::string("isError ") + (is_error ? "true" : "false") + ", v1's is " + (want_error ? "true" : "false") +
                   (have_result ? "" : " (no tools/call result: " + shown(raw, 200) + ")") + "; text " + shown(text, 200));
        if (!schema_level) {
            std::string want;
            std::string file;
            if (e->get_string("text_file", file)) want = read_file(fixture / file);
            else e->get_string("text", want);
            want = placed(want);
            expect(text == want, cid, "text\n    got  " + shown(text) + "\n    want " + shown(want));
        }
        if (const JsonValue* wc = e->find("calls"); wc && wc->is_array()) {
            const std::vector<Call> got = read_calls(logs);
            std::string seen;
            for (const auto& g : got) seen += " " + g.program + joined(g.argv);
            expect(got.size() == wc->array_val.size(), cid,
                   std::to_string(got.size()) + " programs ran, v1 ran " + std::to_string(wc->array_val.size()) +
                       (seen.empty() ? "" : ":" + seen));
            for (std::size_t i = 0; i < got.size() && i < wc->array_val.size(); ++i) {
                const JsonValue& w = wc->array_val[i];
                std::string program;
                w.get_string("program", program);
                std::vector<std::string> wargv;
                if (const JsonValue* a = w.find("argv")) for (const auto& s : a->array_val) wargv.push_back(placed(s.string_val));
                expect(got[i].program == program && got[i].argv == wargv, cid,
                       "ran " + got[i].program + " " + joined(got[i].argv) + ", v1 ran " + program + " " + joined(wargv));
                if (const JsonValue* env = w.find("env")) {
                    for (const auto& [k, v] : env->object_val) {
                        const auto it = got[i].env.find(k);
                        if (v.is_null()) {
                            expect(it == got[i].env.end(), cid, program + " got " + k + "=" + (it == got[i].env.end() ? "" : it->second) + ", v1 leaves it unset");
                        } else {
                            const std::string wv = placed(v.string_val);
                            expect(it != got[i].env.end() && it->second == wv, cid,
                                   program + " got " + k + (it == got[i].env.end() ? " unset" : "=" + shown(it->second)) + ", v1 gives " + shown(wv));
                        }
                    }
                }
            }
        }
    }
    fs::remove_all(root, ec);
    std::printf("v1_parity_ws_tools_test: %d cases, 3 schemas\n", cases);
    }  // the server, its runner and the work tree are gone here, before finish()
    return v1p::finish();
#endif
}
