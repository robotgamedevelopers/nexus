// Seam (2026-12-15): v2 keeps the layer in the store, not in files, so the server is given the port's layer
// (app/broker/ui_tool.h ThemeStarUiLayer over the real scripts/views/theme.star) on an in-memory store of the two records
// the engine keeps (client.ui_layer layer and history, each the text v1 kept in ui-layer.json and
// ui-layer-history.jsonl); seeds go into those records and the "after" checks read them back. {DIR} is the layer's
// place as the server names it.
//
// v1 parity, nexus_ui: drives v2's MCP surface (app/broker McpServer, JSON-RPC tools/list and tools/call) with v1's
// recorded behaviour (tests/fixtures/v1-parity/ui/cases.json, README.md beside it) and compares what comes back: the
// tool's listing, each call's text and isError, and the two files a change writes in the client home
// ($HOME/.nexus/client/ui-layer.json and ui-layer-history.jsonl). v2 stores those same texts in the layer records.
// app_ui_tool_test separately checks intentional v2 differences. See README.md beside this test.
// Deliberate v2 differences are overrides.json beside the fixture: one {id, reason, patch} per case.
// This test merges each patch into that case and prints the reason. cases.json stays the generator's record.
//
// Placeholders in the fixture: {AI} is the caller the server binds (never an argument), {HOST} this machine's
// gethostname(2), {DIR} the store location, {TIME} any UTC time YYYY-MM-DDTHH:MM:SSZ.
//
// No network, no clock read by the test, no secrets: synthetic names only (the AI "quill", the person "sam").
#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "app/broker/ui_tool.h"
#include "starlark.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#if !defined(_WIN32)
#include <unistd.h>
#endif

#ifndef NEXUS_V1_PARITY_UI_FIXTURE
#define NEXUS_V1_PARITY_UI_FIXTURE "tests/fixtures/v1-parity/ui/cases.json"
#endif

namespace {

using nexus::app::broker::BrokerConfig;
using nexus::app::broker::CallerContext;
using nexus::app::broker::JsonValue;
using nexus::app::broker::McpServer;
using nexus::app::broker::dump_json;
using nexus::app::broker::parse_json;
namespace fs = std::filesystem;

const char* const kAi = "quill";

struct Places {
    std::string host, dir;
};

// The store's two records for the layer, by name. A missing key is an absent record.
struct LayerRecords {
    std::map<std::string, std::string> text;  // "layer", "history"
};

std::string readFile(const fs::path& path, bool* exists = nullptr) {
    std::ifstream in(path, std::ios::binary);
    if (exists) *exists = bool(in);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

std::string replaceAll(std::string text, const std::string& from, const std::string& to) {
    for (std::size_t at = 0; (at = text.find(from, at)) != std::string::npos; at += to.size()) text.replace(at, from.size(), to);
    return text;
}

std::string fill(const std::string& text, const Places& p) {
    return replaceAll(replaceAll(replaceAll(text, "{AI}", kAi), "{HOST}", p.host), "{DIR}", p.dir);
}

bool isTime(const std::string& s, std::size_t at) {
    static const char* const kShape = "dddd-dd-ddTdd:dd:ddZ";
    if (at + 20 > s.size()) return false;
    for (std::size_t i = 0; i < 20; ++i) {
        const char want = kShape[i], got = s[at + i];
        if (want == 'd' ? !std::isdigit(static_cast<unsigned char>(got)) : got != want) return false;
    }
    return true;
}

// Whether `actual` is `expected` with each {TIME} any UTC time; with `prefix`, whether it starts so.
bool matches(const std::string& expected, const std::string& actual, bool prefix) {
    std::size_t e = 0, a = 0;
    while (true) {
        const std::size_t next = expected.find("{TIME}", e);
        const std::string piece = expected.substr(e, next == std::string::npos ? std::string::npos : next - e);
        if (actual.compare(a, piece.size(), piece) != 0) return false;
        a += piece.size();
        if (next == std::string::npos) return prefix ? true : a == actual.size();
        if (!isTime(actual, a)) return false;
        a += 20;
        e = next + 6;
    }
}

bool sameNumber(const JsonValue& x, const JsonValue& y) {
    if (x.is_int() && y.is_int()) return x.int_val == y.int_val;
    return x.as_double() == y.as_double();
}

// Every member `want` names is in `got` and alike; arrays alike element by element, same length. With `exact`, objects
// have no other members.
bool alike(const JsonValue& want, const JsonValue& got, bool exact) {
    if (want.is_number() && got.is_number()) return sameNumber(want, got);
    if (want.kind != got.kind) return false;
    switch (want.kind) {
    case nexus::app::broker::JsonKind::null_v: return true;
    case nexus::app::broker::JsonKind::int_v:
    case nexus::app::broker::JsonKind::double_v: return sameNumber(want, got);
    case nexus::app::broker::JsonKind::bool_v: return want.bool_val == got.bool_val;
    case nexus::app::broker::JsonKind::string_v: return want.string_val == got.string_val;
    case nexus::app::broker::JsonKind::array_v:
        if (want.array_val.size() != got.array_val.size()) return false;
        for (std::size_t i = 0; i < want.array_val.size(); ++i)
            if (!alike(want.array_val[i], got.array_val[i], exact)) return false;
        return true;
    case nexus::app::broker::JsonKind::object_v:
        if (exact && want.object_val.size() != got.object_val.size()) return false;
        for (const auto& [key, value] : want.object_val) {
            const JsonValue* member = got.find(key);
            if (member == nullptr || !alike(value, *member, exact)) return false;
        }
        return true;
    }
    return false;
}

const JsonValue* at(const JsonValue& root, const JsonValue& path) {
    const JsonValue* v = &root;
    for (const auto& part : path.array_val) {
        if (!v->is_object()) return nullptr;
        v = v->find(part.string_val);
        if (v == nullptr) return nullptr;
    }
    return v;
}

std::string shorten(const std::string& s) {
    return s.size() <= 600 ? s : s.substr(0, 600) + "... (" + std::to_string(s.size()) + " bytes)";
}


// Objects merge member by member. An array or a scalar replaces the whole value.
void merge_patch(JsonValue& dst, const JsonValue& patch) {
    if (!(dst.is_object() && patch.is_object())) {
        dst = patch;
        return;
    }
    for (const auto& kv : patch.object_val) {
        JsonValue* slot = dst.mutable_find(kv.first);
        if (slot != nullptr && slot->is_object() && kv.second.is_object()) merge_patch(*slot, kv.second);
        else dst.set(kv.first, kv.second);
    }
}

JsonValue* find_case(JsonValue& cases, const std::string& id) {
    if (JsonValue* tools = cases.mutable_find("tools_list")) {
        std::string got;
        if (tools->get_string("id", got) && got == id) return tools;
    }
    JsonValue* steps = cases.mutable_find("steps");
    if (steps != nullptr && steps->is_array()) {
        for (JsonValue& step : steps->array_val) {
            std::string got;
            if (step.get_string("id", got) && got == id) return &step;
        }
    }
    return nullptr;
}

struct Run {
    McpServer& server;
    CallerContext caller;
    Places places;
    LayerRecords& records;
    long id = 0;
    int pass = 0, fail = 0;

    JsonValue rpc(const std::string& method, const JsonValue* params) {
        JsonValue req = JsonValue::make_object();
        req.set("jsonrpc", JsonValue::make_string("2.0"));
        req.set("id", JsonValue::make_int(++id));
        req.set("method", JsonValue::make_string(method));
        if (params) req.set("params", *params);
        JsonValue resp;
        std::string why;
        if (!parse_json(server.handle_json(caller, dump_json(req)), resp, why)) resp = JsonValue::make_null();
        return resp;
    }

    void verdict(const std::string& id, bool ok, const std::string& why) {
        if (ok) {
            ++pass;
            std::printf("PASS %s\n", id.c_str());
        } else {
            ++fail;
            std::printf("FAIL %s\n%s\n", id.c_str(), why.c_str());
        }
    }

    void toolsList(const JsonValue& c) {
        const JsonValue& want = *c.find("tool");
        const JsonValue resp = rpc("tools/list", nullptr);
        const JsonValue* tools = resp.is_object() && resp.find("result") ? resp.find("result")->find("tools") : nullptr;
        const JsonValue* got = nullptr;
        if (tools && tools->is_array())
            for (const auto& t : tools->array_val) {
                std::string name;
                if (t.get_string("name", name) && name == "nexus_ui") got = &t;
            }
        std::string id;
        c.get_string("id", id);
        if (got == nullptr) return verdict(id, false, "  tools/list has no nexus_ui");
        std::string why;
        if (!alike(*want.find("description"), *got->find("description"), true))
            why += "  description differs:\n    want " + dump_json(*want.find("description")) + "\n    got  " +
                   dump_json(*got->find("description")) + "\n";
        const JsonValue* schema = got->find("inputSchema");
        if (schema == nullptr || !alike(*want.find("inputSchema"), *schema, true))
            why += "  inputSchema differs:\n    want " + dump_json(*want.find("inputSchema")) + "\n    got  " +
                   (schema ? dump_json(*schema) : std::string("(none)")) + "\n";
        verdict(id, why.empty(), why);
    }

    void step(const JsonValue& s) {
        std::string id;
        s.get_string("id", id);
        if (const JsonValue* seed = s.find("seed")) {
            for (const char* file : {"layer", "history"}) {
                const JsonValue* text = seed->find(file);
                if (text == nullptr || text->is_null()) records.text.erase(file);
                else records.text[file] = text->string_val;
            }
        }
        JsonValue params = JsonValue::make_object();
        params.set("name", JsonValue::make_string("nexus_ui"));
        params.set("arguments", *s.find("arguments"));
        const JsonValue resp = rpc("tools/call", &params);

        std::string why;
        const JsonValue& expect = *s.find("expect");
        bool wantError = false;
        expect.get_bool("isError", wantError);
        std::string mode, wantText;
        expect.get_string("match", mode);
        expect.get_string("text", wantText);
        wantText = fill(wantText, places);

        const JsonValue* result = resp.is_object() ? resp.find("result") : nullptr;
        if (result == nullptr) {
            why += "  no tool result; the server answered " + shorten(dump_json(resp)) + "\n";
        } else {
            bool isError = false;
            result->get_bool("isError", isError);
            std::string text;
            const JsonValue* content = result->find("content");
            if (content && content->is_array() && !content->array_val.empty()) content->array_val[0].get_string("text", text);
            if (isError != wantError)
                why += std::string("  isError ") + (isError ? "true" : "false") + ", v1 " + (wantError ? "true" : "false") + "\n";
            bool ok = false;
            if (mode == "exact" || mode == "prefix") {
                ok = matches(wantText, text, mode == "prefix");
            } else if (mode == "json-subset") {
                JsonValue got;
                std::string perr;
                ok = text.compare(0, wantText.size(), wantText) == 0 &&
                     parse_json(text.substr(wantText.size()), got, perr) && alike(*expect.find("json"), got, false);
                if (ok)
                    if (const JsonValue* absent = expect.find("absent"))
                        for (const auto& path : absent->array_val)
                            if (at(got, path) != nullptr) ok = false;
            }
            if (!ok)
                why += "  text (" + mode + ") differs:\n    v1  " + shorten(mode == "json-subset" ? wantText +
                       dump_json(*expect.find("json")) : wantText) + "\n    got " + shorten(text) + "\n";
        }
        if (const JsonValue* after = s.find("after")) {
            for (const char* file : {"layer", "history"}) {
                const JsonValue* want = after->find(file);
                const auto it = records.text.find(file);
                const bool exists = it != records.text.end();
                const std::string got = exists ? it->second : std::string();
                const std::string name = std::string("client.ui_layer ") + file;
                if (want == nullptr || want->is_null()) {
                    if (exists) why += "  " + name + " exists; v1 wrote none:\n    " + shorten(got) + "\n";
                } else if (!exists || !matches(fill(want->string_val, places), got, false)) {
                    why += "  " + name + " differs:\n    v1  " + shorten(want->string_val) + "\n    got " +
                           (exists ? shorten(got) : std::string("(no record)")) + "\n";
                }
            }
        }
        verdict(id, why.empty(), why);
    }
};

}  // namespace

#include "../common/parity_line.h"
int main(int argc, char** argv) {
    const std::string fixture = argc > 1 ? argv[1] : NEXUS_V1_PARITY_UI_FIXTURE;
    bool exists = false;
    const std::string text = readFile(fixture, &exists);
    JsonValue cases;
    std::string why;
    if (!exists || !parse_json(text, cases, why, false, 16u * 1024u * 1024u) || !cases.is_object()) {
        std::fprintf(stderr, "cannot read the fixture %s: %s\n", fixture.c_str(), exists ? why.c_str() : "no such file");
        return 2;
    }

    const fs::path overrides_path = fs::path(fixture).parent_path() / "overrides.json";
    bool overrides_exist = false;
    const std::string overrides_text = readFile(overrides_path, &overrides_exist);
    JsonValue overrides;
    why.clear();
    if (!overrides_exist || !parse_json(overrides_text, overrides, why, false, 16u * 1024u * 1024u) ||
        !overrides.is_array()) {
        std::fprintf(stderr, "cannot read the overrides %s: %s\n", overrides_path.c_str(),
                     !overrides_exist ? "no such file" : (why.empty() ? "not a JSON array" : why.c_str()));
        return 2;
    }
    std::vector<std::string> seen_overrides;
    for (std::size_t i = 0; i < overrides.array_val.size(); ++i) {
        const JsonValue& entry = overrides.array_val[i];
        std::string id, reason;
        const JsonValue* patch = entry.is_object() ? entry.find("patch") : nullptr;
        const std::string nth = std::to_string(i);
        if (!entry.is_object() || !entry.get_string("id", id) || id.empty()) {
            std::fprintf(stderr, "override %s has no id\n", nth.c_str());
            return 2;
        }
        if (!entry.get_string("reason", reason) || reason.empty()) {
            std::fprintf(stderr, "override %s has no reason\n", id.c_str());
            return 2;
        }
        if (patch == nullptr || !patch->is_object()) {
            std::fprintf(stderr, "override %s has no patch object\n", id.c_str());
            return 2;
        }
        for (const std::string& prev : seen_overrides) {
            if (prev == id) {
                std::fprintf(stderr, "override %s is listed twice\n", id.c_str());
                return 2;
            }
        }
        seen_overrides.push_back(id);
        JsonValue* target = find_case(cases, id);
        if (target == nullptr) {
            std::fprintf(stderr, "override %s matches no case\n", id.c_str());
            return 2;
        }
        merge_patch(*target, *patch);
        std::printf("override %s: %s\n", id.c_str(), reason.c_str());
    }

#if !defined(_WIN32)
    char name[256] = {};
    const std::string host = gethostname(name, sizeof name - 1) == 0 && name[0] ? name : "this server's machine";
#else
    const std::string host = "this server's machine";
#endif
    const std::string where = "the store's client.ui_layer";

    // The window's rules, as the engine loads them.
    nexus::starlark::CapabilityHost caps;
    nexus::starlark::StarlarkHost star(caps);
    if (!star.load_modules({{"scripts/views/theme.star", readFile(NEXUS_V1_PARITY_UI_THEME_STAR)}}).ok) {
        std::fprintf(stderr, "cannot load %s\n", NEXUS_V1_PARITY_UI_THEME_STAR);
        return 2;
    }
    LayerRecords records;
    nexus::app::broker::ThemeStarUiLayer layer(
        nexus::app::broker::UiPlace{host, where},
        [&star](const std::string& fn, const std::string& args, std::string& out, std::string& err) {
            return star.call_into("scripts/views/theme.star", fn, args, out, err);
        },
        [&records](std::string& l, bool& le, std::string& h, bool& he, std::string&) {
            const auto li = records.text.find("layer"), hi = records.text.find("history");
            le = li != records.text.end();
            he = hi != records.text.end();
            l = le ? li->second : std::string();
            h = he ? hi->second : std::string();
            return true;
        },
        [&records](const std::string& l, const std::string& h, std::string&) {
            records.text["layer"] = l;
            records.text["history"] = h;
            return true;
        });

    BrokerConfig config;
    config.enforce_peer_uid = false;
    config.ui_layer_host = &layer;
    McpServer server(std::move(config));
    CallerContext caller;
    caller.ai_name = kAi;
    caller.owner = "sam";
    caller.workspace_org = "example-org";
    caller.session_id = "v1-parity-ui";

    Run run{server, caller, Places{host, where}, records};
    run.toolsList(*cases.find("tools_list"));
    for (const auto& s : cases.find("steps")->array_val) run.step(s);

    // v1 ui_layer.rs checks the current lock before restoring a value from history.
    JsonValue seeded = JsonValue::make_object();
    seeded.set("layer", JsonValue::make_string("{\"settings\":{\"overlay_opacity\":0.8},\"version\":1}\n"));
    seeded.set("history", JsonValue::make_string(
        R"({"after":"blue","ai":"lark","before":"red","key":"dashboards.X.style","n":0,"time":"2026-12-05T12:00:00Z","verb":"set","who":"sam"})"
        "\n"));
    JsonValue arguments = JsonValue::make_object();
    arguments.set("action", JsonValue::make_string("undo"));
    arguments.set("who", JsonValue::make_string("sam"));
    JsonValue expect = JsonValue::make_object();
    expect.set("isError", JsonValue::make_bool(true));
    expect.set("match", JsonValue::make_string("exact"));
    expect.set("text", JsonValue::make_string(
        "nexus_ui refused on {HOST}; the window keeps the last good settings: dashboards.X.style is locked: "
        "dashboard scripts and styles belong to the trusted client profile (docs/ui-configuration.md). "
        "Only the owner changes a locked rule."));
    JsonValue locked_undo = JsonValue::make_object();
    locked_undo.set("id", JsonValue::make_string("E08-undo-locked-dashboard"));
    locked_undo.set("seed", seeded);
    locked_undo.set("arguments", arguments);
    locked_undo.set("expect", expect);
    locked_undo.set("after", seeded);
    run.step(locked_undo);

    const int total = run.pass + run.fail;
    std::printf("v1 parity nexus_ui: %d of %d v1 cases pass\n", run.pass, total);
    parity_line("v1_parity_ui", run.pass, run.fail);
    return run.fail == 0 && total > 0 ? 0 : 1;
}
