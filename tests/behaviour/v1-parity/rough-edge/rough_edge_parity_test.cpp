// v1 parity behaviour test for nexus_rough_edge (card rough-edge): drives v2's MCP surface (app/broker McpServer,
// JSON-RPC tools/list and tools/call, a server-bound caller and a clock) with v1's recorded behaviour
// (tests/fixtures/v1-parity/rough-edge: tool.json, driver.jsonl, server.jsonl; README there cites main's lines) and
// compares what the AI is answered, byte for byte: the text and isError.
//
// A scenario owns the in-memory disk across server restarts. Passes and acknowledgements use the same
// house as the MCP calls. Unknown setup requirements count against the result.
//
//   rough_edge_parity_test [fixture-dir]     (default: NEXUS_V1_PARITY_ROUGH_EDGE_DIR, set by CMakeLists.txt)
//
// No clock (each call's time is the fixture's), no disk, no process, no socket, no network. Invented example data.

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "app/broker/json.h"
#include "app/broker/mcp_server.h"

#ifndef NEXUS_V1_PARITY_ROUGH_EDGE_DIR
#define NEXUS_V1_PARITY_ROUGH_EDGE_DIR "tests/fixtures/v1-parity/rough-edge"
#endif

namespace {

using namespace nexus::app::broker;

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

struct Server {
    std::uint64_t now = 0;
    std::map<std::string, std::string> files;
    std::string failNext;
    std::string harness = "claude";
    std::optional<McpServer> mcp;
    int id = 1;
    explicit Server(const JsonValue* running = nullptr, bool enabled = true) { start(running, enabled); }
    void start(const JsonValue* running, bool enabled = true) {
        now = 0;
        BrokerConfig cfg;
        cfg.directory.owner = "olive";
        cfg.clock_ms = [this]() { return now; };
        cfg.house_dir = enabled ? "/srv/house" : "";
        if (running) {
            auto& source = cfg.house_source;
            running->get_string("version", source.version);
            running->get_string("build", source.build);
            if (!source.build.empty()) source.dir = "/srv/builds/" + source.build + "/source";
            if (const auto* fixed = running->find("fixed"))
                for (const auto& [edge, line] : fixed->object_val) source.fixed[edge] = line.string_val;
        }
        cfg.house_disk.append = [this](const std::string& path, const std::string& header,
                                       const std::string& text, std::string* why) {
            if (!failNext.empty()) {
                if (why) *why = failNext;
                failNext.clear();
                return false;
            }
            auto& file = files[path];
            if (file.empty()) file = header + "\n";
            file += text;
            return true;
        };
        cfg.house_disk.read = [this](const std::string& path, std::string* text) {
            const auto it = files.find(path);
            if (it == files.end()) return false;
            *text = it->second;
            return true;
        };
        cfg.house_disk.list = [this](const std::string& dir) {
            std::vector<std::string> names;
            for (const auto& [path, text] : files)
                if (path.rfind(dir + "/", 0) == 0 && path.find('/', dir.size() + 1) == std::string::npos)
                    names.push_back(path.substr(dir.size() + 1));
            return names;
        };
        mcp.emplace(std::move(cfg));
        if ((mcp->home() != nullptr) != enabled)
            fail("house setup", enabled ? "loaded" : "disabled", enabled ? "missing" : "enabled");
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
        auto context = caller(ai);
        context.health.harness = harness;
        raw = mcp->handle_json(context, dump_json(req));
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
    const std::string raw = s.mcp->handle_json(Server::caller("ada"), R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})");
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

const std::set<std::string> kCanSetUp = {"running-build", "fixed-list", "restart", "pass", "disk-fail", "no-house"};

void serverCases(const std::vector<JsonValue>& scenarios) {
    for (const JsonValue& sc : scenarios) {
        std::string id;
        sc.get_string("id", id);
        std::string missing;
        bool enabled = true;
        if (const JsonValue* needs = sc.find("needs"); needs != nullptr && needs->is_array())
            for (const JsonValue& n : needs->array_val) {
                if (n.string_val == "no-house") enabled = false;
                if (!kCanSetUp.count(n.string_val)) missing += (missing.empty() ? "" : ", ") + n.string_val;
            }
        if (!missing.empty()) {
            ++undriven;
            std::fprintf(stderr, "NOT DRIVEN server/%s (needs: %s)\n", id.c_str(), missing.c_str());
            continue;
        }
        Server s(sc.find("running"), enabled);
        std::vector<house::Message> owed;
        const JsonValue* steps = sc.find("steps");
        int n = 0;
        for (const JsonValue& st : steps->array_val) {
            ++n;
            std::string kind, ai, text;
            std::int64_t at = 0;
            bool isError = false;
            st.get_string("kind", kind);
            const auto what = "server/" + id + " step " + std::to_string(n);
            if (kind == "restart") {
                owed.clear();
                s.start(st.find("running"), enabled);
            } else if (kind == "disk_fail") {
                if (!st.get_string("problem", s.failNext) || s.failNext.empty())
                    fail(what, "disk error", dump_json(st));
            } else if (!st.get_int("at_ms", at) || at < 0) {
                fail(what, "timed step", dump_json(st));
            } else if (kind == "call") {
                if (!st.get_string("ai", ai) || !st.get_string("harness", s.harness) ||
                    !st.get_string("text", text) || !st.get_bool("is_error", isError) || !st.find("args")) {
                    fail(what, "complete call", dump_json(st));
                    continue;
                }
                expectCall(s, what, ai, static_cast<std::uint64_t>(at), *st.find("args"), text, isError);
            } else if (!s.mcp->home()) {
                fail(what, "loaded house", "missing");
            } else if (kind == "pass") {
                const auto* names = st.find("ais");
                const auto* want = st.find("messages");
                if (!names || !names->is_array() || !want || !want->is_array()) {
                    fail(what, "ais and messages", dump_json(st));
                    continue;
                }
                std::vector<std::string> ais;
                for (const auto& name : names->array_val) ais.push_back(name.string_val);
                s.now = static_cast<std::uint64_t>(at);
                owed = s.mcp->home()->pass(s.now, 0, ais);
                auto got = JsonValue::make_array();
                for (const auto& message : owed) {
                    if (message.kind != house::Message::Kind::Tell) continue;
                    auto tell = JsonValue::make_object();
                    tell.set("to", JsonValue::make_string(message.to));
                    tell.set("id", JsonValue::make_string(message.id));
                    tell.set("from", JsonValue::make_string(house::kSender));
                    tell.set("body", JsonValue::make_string(message.body));
                    got.array_val.push_back(std::move(tell));
                }
                if (!same(*want, got)) fail(what, dump_json(*want), dump_json(got));
                else pass(what);
            } else if (kind == "delivered") {
                std::string to, edge, why;
                st.get_string("to", to);
                st.get_string("edge", edge);
                s.now = static_cast<std::uint64_t>(at);
                auto it = owed.begin();
                while (it != owed.end() && (it->kind != house::Message::Kind::Tell || it->to != to || it->edge != edge))
                    ++it;
                if (it == owed.end()) fail(what, "owed tell for " + to + " " + edge, "missing");
                else if (!s.mcp->home()->delivered(*it, s.now, &why)) fail(what, "delivered", why);
                else {
                    owed.erase(it);
                    pass(what);
                }
            } else {
                fail(what, "known step", kind);
            }
        }
        if (!s.failNext.empty()) fail("server/" + id, "write attempted", "unused disk failure");
    }
}

} // namespace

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
    return failed == 0 && undriven == 0 && passed > 0 ? 0 : 1;
}
