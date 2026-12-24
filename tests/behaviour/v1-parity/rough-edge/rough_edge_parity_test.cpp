// v1 parity behaviour test for nexus_rough_edge (card rough-edge): drives v2's MCP surface (app/broker McpServer,
// JSON-RPC tools/list and tools/call, a server-bound caller and a clock) with v1's recorded behaviour
// (tests/fixtures/v1-parity/rough-edge: tool.json, driver.jsonl, server.jsonl; README there cites main's lines) and
// compares what the AI is answered, byte for byte: the text and isError.
//
// It passes only when every case matches and every scenario is driven.
// A server scenario whose `needs` this test cannot set up is NOT DRIVEN. The hooks below cover running-build,
// fixed-list, restart, pass, disk-fail and no-house.
//
//   rough_edge_parity_test [fixture-dir]     (default: NEXUS_V1_PARITY_ROUGH_EDGE_DIR, set by CMakeLists.txt)
//
// No clock (each call's time is the fixture's), no process, no socket, no network. The house directory is under the working directory. Invented example data.

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "app/broker/house_test_seam.h"
#include "app/broker/json.h"
#include "app/broker/mcp_server.h"

#include <filesystem>

#ifndef NEXUS_V1_PARITY_ROUGH_EDGE_DIR
#define NEXUS_V1_PARITY_ROUGH_EDGE_DIR "tests/fixtures/v1-parity/rough-edge"
#endif

namespace {

using namespace nexus::app::broker;
namespace fs = std::filesystem;

constexpr const char* kTool = "nexus_rough_edge";

int passed = 0, failed = 0, undriven = 0;

void pass(const std::string&) { ++passed; }

void fail(const std::string& what, const std::string& want, const std::string& got) {
    ++failed;
    std::fprintf(stderr, "FAIL %s\n  want: %s\n  got:  %s\n", what.c_str(), want.c_str(), got.c_str());
}

std::string clip(const std::string& s, std::size_t n = 600) { return s.size() <= n ? s : s.substr(0, n) + "..."; }

bool readLines(const std::string& path, std::vector<std::string>& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::string line;
    while (std::getline(f, line))
        if (!line.empty()) out.push_back(line);
    return true;
}

bool readFile(const std::string& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::ostringstream s;
    s << f.rdbuf();
    out = s.str();
    return true;
}

// JSON values equal, object keys in any order.
bool same(const JsonValue& a, const JsonValue& b) {
    if (a.is_number() && b.is_number()) return a.as_double() == b.as_double();
    if (a.kind != b.kind) return false;
    switch (a.kind) {
    case JsonKind::null_v: return true;
    case JsonKind::bool_v: return a.bool_val == b.bool_val;
    case JsonKind::string_v: return a.string_val == b.string_val;
    case JsonKind::array_v:
        if (a.array_val.size() != b.array_val.size()) return false;
        for (std::size_t i = 0; i < a.array_val.size(); ++i)
            if (!same(a.array_val[i], b.array_val[i])) return false;
        return true;
    case JsonKind::object_v:
        if (a.object_val.size() != b.object_val.size()) return false;
        for (const auto& [k, v] : a.object_val) {
            const JsonValue* o = b.find(k);
            if (o == nullptr || !same(v, *o)) return false;
        }
        return true;
    default: return false;
    }
}

struct Running {
    std::string version;
    std::string build;
    std::map<std::string, std::string> fixed;
    bool absent = false;
    nexus::app::house::Source source() const {
        nexus::app::house::Source out;
        out.version = version;
        out.build = build;
        out.fixed = fixed;
        return out;
    }
};

struct WorkDir {
    fs::path path;
    WorkDir() {
        static unsigned seq = 0;
        path = fs::current_path() / "v1-parity-rough-edge-work" / std::to_string(++seq);
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
    }
    ~WorkDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

struct Server {
    std::uint64_t now = 0;
    WorkDir work;
    McpServer mcp;
    int id = 1;
    explicit Server(const Running& running = {}) : mcp(config(this, running, work.path)) {}
    static BrokerConfig config(Server* self, const Running& running, const fs::path& house) {
        BrokerConfig cfg;
        cfg.directory.owner = "olive";
        cfg.clock_ms = [self]() { return self->now; };
        if (!running.absent) cfg.house_dir = house.string();
        cfg.house_running = running.source();
        return cfg;
    }
    static CallerContext caller(const std::string& ai) {
        CallerContext c;
        c.ai_name = ai;
        c.owner = "olive";
        c.workspace_org = "mas-bandwidth";
        c.session_id = "tab-" + ai + "-1";
        return c;
    }
    // One tools/call: the answer's text and isError, or why there is none.
    bool call(const std::string& ai, std::uint64_t at, const JsonValue& args, std::string& text, bool& isError,
              std::string& raw) {
        now = at;
        JsonValue params = JsonValue::make_object();
        params.set("name", JsonValue::make_string(kTool));
        params.set("arguments", args);
        JsonValue req = JsonValue::make_object();
        req.set("jsonrpc", JsonValue::make_string("2.0"));
        req.set("id", JsonValue::make_int(id++));
        req.set("method", JsonValue::make_string("tools/call"));
        req.set("params", std::move(params));
        raw = mcp.handle_json(caller(ai), dump_json(req));
        JsonValue doc;
        std::string why;
        if (!parse_json(raw, doc, why)) return false;
        const JsonValue* result = doc.find("result");
        if (result == nullptr) return false;
        isError = false;
        result->get_bool("isError", isError);
        const JsonValue* content = result->find("content");
        if (content == nullptr || !content->is_array() || content->array_val.size() != 1) return false;
        const JsonValue& item = content->array_val[0];
        std::string type;
        if (!item.get_string("type", type) || type != "text") return false;
        return item.get_string("text", text);
    }
};

void expectCall(Server& s, const std::string& what, const std::string& ai, std::uint64_t at, const JsonValue& args,
                const std::string& wantText, bool wantError) {
    std::string text, raw;
    bool isError = false;
    if (!s.call(ai, at, args, text, isError, raw)) {
        fail(what, std::string(wantError ? "[error] " : "") + clip(wantText), "no tool result: " + clip(raw));
        return;
    }
    if (text != wantText || isError != wantError)
        fail(what, std::string(wantError ? "[error] " : "") + clip(wantText), std::string(isError ? "[error] " : "") + clip(text));
    else
        pass(what);
}

// tools/list offers the tool with v1's description and input schema.
void listing(const std::string& dir) {
    std::string text, why;
    JsonValue want;
    if (!readFile(dir + "/tool.json", text) || !parse_json(text, want, why)) {
        fail("fixture tool.json", "readable JSON", why);
        return;
    }
    Server s;
    const std::string raw = s.mcp.handle_json(Server::caller("ada"), R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})");
    JsonValue doc;
    const JsonValue* tools = nullptr;
    if (parse_json(raw, doc, why) && doc.find("result") != nullptr) tools = doc.find("result")->find("tools");
    const JsonValue* found = nullptr;
    if (tools != nullptr && tools->is_array())
        for (const JsonValue& t : tools->array_val) {
            std::string name;
            if (t.get_string("name", name) && name == kTool) found = &t;
        }
    if (found == nullptr) {
        fail("tools/list offers nexus_rough_edge", kTool, "not listed");
        return;
    }
    std::string wantDesc, gotDesc;
    want.get_string("description", wantDesc);
    found->get_string("description", gotDesc);
    if (wantDesc != gotDesc) fail("tools/list description", wantDesc, gotDesc);
    else pass("tools/list description");
    const JsonValue* ws = want.find("inputSchema");
    const JsonValue* gs = found->find("inputSchema");
    if (ws == nullptr || gs == nullptr || !same(*ws, *gs))
        fail("tools/list inputSchema", ws ? clip(dump_json(*ws)) : "?", gs ? clip(dump_json(*gs)) : "none");
    else
        pass("tools/list inputSchema");
}

// The driver layer's refusals: answered at once, isError, and nothing recorded (mine still lists none).
void driverCases(const std::string& dir, const std::string& mineNone) {
    std::vector<std::string> lines;
    if (!readLines(dir + "/driver.jsonl", lines) || lines.empty()) {
        fail("fixture driver.jsonl", "cases", "none read");
        return;
    }
    constexpr std::uint64_t kAt = 1796306727000ULL;
    for (const std::string& line : lines) {
        JsonValue c;
        std::string why, id, text;
        bool isError = true;
        if (!parse_json(line, c, why) || !c.get_string("id", id) || !c.get_string("text", text) || c.find("args") == nullptr) {
            fail("fixture driver.jsonl line", "a case", why + ": " + clip(line, 120));
            continue;
        }
        c.get_bool("is_error", isError);
        Server s;
        expectCall(s, "driver/" + id, "ada", kAt, *c.find("args"), text, isError);
        JsonValue mine = JsonValue::make_object();
        mine.set("action", JsonValue::make_string("mine"));
        expectCall(s, "driver/" + id + " records nothing", "ada", kAt + 1, mine, mineNone, false);
    }
}

// What this test can set up beyond an MCP call with a caller and a clock (none on v2 at e7a726da4).
const std::set<std::string> kCanSetUp = {"no-house", "pass", "running-build", "fixed-list", "disk-fail", "restart"};

void serverCases(const std::vector<JsonValue>& scenarios) {
    for (const JsonValue& sc : scenarios) {
        std::string id;
        sc.get_string("id", id);
        std::string missing;
        if (const JsonValue* needs = sc.find("needs"); needs != nullptr && needs->is_array())
            for (const JsonValue& n : needs->array_val)
                if (!kCanSetUp.count(n.string_val)) missing += (missing.empty() ? "" : ", ") + n.string_val;
        if (!missing.empty()) {
            ++undriven;
            std::fprintf(stderr, "NOT DRIVEN server/%s (needs: %s)\n", id.c_str(), missing.c_str());
            continue;
        }
        Running running;
        if (const JsonValue* needs = sc.find("needs"); needs != nullptr && needs->is_array())
            for (const JsonValue& n : needs->array_val)
                if (n.string_val == "no-house") running.absent = true;
        if (const JsonValue* spec = sc.find("running"); spec != nullptr && spec->is_object()) {
            spec->get_string("version", running.version);
            spec->get_string("build", running.build);
            if (const JsonValue* fixed = spec->find("fixed"); fixed != nullptr && fixed->is_object())
                for (const auto& kv : fixed->object_val)
                    if (kv.second.is_string()) running.fixed[kv.first] = kv.second.string_val;
        }
        Server s(running);
        const JsonValue* steps = sc.find("steps");
        int n = 0;
        for (const JsonValue& st : steps->array_val) {
            ++n;
            const std::string where = "server/" + id + " step " + std::to_string(n);
            std::string kind;
            st.get_string("kind", kind);
            if (kind == "disk_fail") {
                std::string problem;
                st.get_string("problem", problem);
                house_test_fail_next_write(s.mcp, problem);
                pass(where);
                continue;
            }
            if (kind == "restart") {
                Running next;
                if (const JsonValue* spec = st.find("running"); spec != nullptr && spec->is_object()) {
                    spec->get_string("version", next.version);
                    spec->get_string("build", next.build);
                    if (const JsonValue* fixed = spec->find("fixed"); fixed != nullptr && fixed->is_object())
                        for (const auto& kv : fixed->object_val)
                            if (kv.second.is_string()) next.fixed[kv.first] = kv.second.string_val;
                }
                s.mcp.house().restart(next.source());
                pass(where);
                continue;
            }
            if (kind == "delivered") {
                std::string to, edge;
                std::int64_t at = 0;
                st.get_string("to", to);
                st.get_string("edge", edge);
                st.get_int("at_ms", at);
                s.now = static_cast<std::uint64_t>(at);
                nexus::app::house::Message told;
                told.to = to;
                told.edge = edge;
                if (!s.mcp.house().delivered(told, s.now, nullptr))
                    fail(where, "delivered", "not recorded");
                else
                    pass(where);
                continue;
            }
            if (kind == "pass") {
                std::int64_t at = 0;
                st.get_int("at_ms", at);
                s.now = static_cast<std::uint64_t>(at);
                std::vector<std::string> ais;
                if (const JsonValue* a = st.find("ais"); a != nullptr && a->is_array())
                    for (const JsonValue& one : a->array_val)
                        if (one.is_string()) ais.push_back(one.string_val);
                const auto got = s.mcp.house().pass(s.now, ais);
                const JsonValue* want = st.find("messages");
                const std::size_t want_n = want != nullptr && want->is_array() ? want->array_val.size() : 0;
                if (got.size() != want_n) {
                    fail(where, std::to_string(want_n) + " messages", std::to_string(got.size()) + " messages");
                    continue;
                }
                bool ok = true;
                for (std::size_t i = 0; i < got.size(); ++i) {
                    const JsonValue& w = want->array_val[i];
                    std::string to, idm, from, body;
                    w.get_string("to", to);
                    w.get_string("id", idm);
                    w.get_string("from", from);
                    w.get_string("body", body);
                    if (got[i].to != to || got[i].id != idm || nexus::app::house::kSender != from || got[i].body != body) {
                        fail(where, to + " " + idm + " " + body, got[i].to + " " + got[i].id + " " + got[i].body);
                        ok = false;
                        break;
                    }
                }
                if (ok) pass(where);
                continue;
            }
            if (kind != "call") {
                fail(where, "a known step", kind);
                continue;
            }
            std::string ai, text;
            std::int64_t at = 0;
            bool isError = false;
            st.get_string("ai", ai);
            st.get_int("at_ms", at);
            st.get_string("text", text);
            st.get_bool("is_error", isError);
            expectCall(s, where, ai, static_cast<std::uint64_t>(at), *st.find("args"), text, isError);
        }
    }
}

} // namespace

#include "../common/parity_line.h"
int main(int argc, char** argv) {
    const std::string dir = argc > 1 ? argv[1] : NEXUS_V1_PARITY_ROUGH_EDGE_DIR;
    std::vector<std::string> lines;
    std::vector<JsonValue> scenarios;
    std::string mineNone;
    if (!readLines(dir + "/server.jsonl", lines) || lines.empty()) {
        std::fprintf(stderr, "no fixture at %s/server.jsonl\n", dir.c_str());
        return 2;
    }
    for (const std::string& line : lines) {
        JsonValue sc;
        std::string why, id;
        if (!parse_json(line, sc, why) || !sc.get_string("id", id) || sc.find("steps") == nullptr ||
            !sc.find("steps")->is_array()) {
            fail("fixture server.jsonl line", "a scenario", why + ": " + clip(line, 120));
            continue;
        }
        if (id == "mine-none") sc.find("steps")->array_val.at(0).get_string("text", mineNone);
        scenarios.push_back(std::move(sc));
    }
    if (mineNone.empty()) {
        std::fprintf(stderr, "fixture lacks the mine-none scenario\n");
        return 2;
    }
    listing(dir);
    driverCases(dir, mineNone);
    serverCases(scenarios);
    std::fprintf(stderr, "rough_edge_parity_test: %d passed, %d failed, %d scenarios not driven\n", passed, failed, undriven);
    parity_line("v1_parity_rough_edge_test", passed, failed);
    return failed == 0 && undriven == 0 && passed > 0 ? 0 : 1;
}
