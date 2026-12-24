// v1 parity, nexus_asked: v2's MCP surface (app/broker, McpServer::handle_json) driven with v1's expected behaviour,
// tests/fixtures/v1-parity/asked/cases.json (each case cites the main source it comes from; that directory's README).
// Each step is one tools/call by the named AI at the step's clock; the reply's isError and content[0].text must equal
// v1's word for word. tools/list must offer nexus_asked with v1's description and inputSchema.
//
// The one seam the port fills: give_house() hands the broker the house directory, laid out as v1's
// <server dir>/house (asked/<round> files, "nexus-house-asked 1"), which the scenario's seed is copied into. v1's
// rounds must read unchanged after cutover, so the port reads this layout (or migrates it) and this seam says where.
//
//   asked_parity_test <cases.json>      (the seeds are read from seeds/ beside it)
#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "tests/behaviour/v1-parity/common/overrides.h"

#include <cstdint>
#include <exception>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <system_error>

namespace {

using namespace nexus::app::broker;
namespace fs = std::filesystem;

int g_fail = 0, g_pass = 0;

void fail(const std::string& where, const std::string& what) {
    ++g_fail;
    std::fprintf(stderr, "FAIL %s: %s\n", where.c_str(), what.c_str());
}

// The house directory (v1: <server dir>/house). The broker reads this layout unchanged.
void give_house(BrokerConfig& cfg, const std::string& house_dir) {
    cfg.house_dir = house_dir;
}

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

// {"$repeat": [s, n]} is s repeated n times, anywhere in a step's arguments.
JsonValue expand(const JsonValue& v) {
    if (v.is_object() && v.object_val.size() == 1 && v.object_val[0].first == "$repeat") {
        const JsonValue& a = v.object_val[0].second;
        std::string out;
        for (std::int64_t i = 0; i < a.array_val[1].int_val; ++i) out += a.array_val[0].string_val;
        return JsonValue::make_string(out);
    }
    if (v.is_object()) {
        JsonValue o = JsonValue::make_object();
        for (const auto& [k, x] : v.object_val) o.set(k, expand(x));
        return o;
    }
    return v;
}

// Structural equality: object keys in any order.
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
        for (const auto& [k, x] : a.object_val) {
            const JsonValue* y = b.find(k);
            if (!y || !same(x, *y)) return false;
        }
        return true;
    default: return false;
    }
}

CallerContext caller_for(const std::string& ai) {
    CallerContext c;
    c.ai_name = ai;
    c.owner = "owner-a";
    c.workspace_org = "example-org";
    c.session_id = "tab-" + ai + "-1";
    return c;
}

struct Broker {
    std::uint64_t now = 0;
    std::unique_ptr<McpServer> srv;
    void start(const std::string& house_dir) {
        BrokerConfig cfg;
        cfg.directory.owner = "owner-a";
        cfg.directory.enable_host_nova_bridge = false;
        cfg.clock_ms = [this] { return now; };
        give_house(cfg, house_dir);
        srv = std::make_unique<McpServer>(std::move(cfg));
    }
};

void check_listing(const JsonValue& want_tool) {
    Broker b;
    const fs::path listing = fs::current_path() / "v1-parity-asked-work" / "listing";
    std::error_code listing_ec;
    fs::remove_all(listing, listing_ec);
    fs::create_directories(listing);
    b.start(listing.string());
    JsonValue doc;
    std::string why;
    const std::string reply = b.srv->handle_json(caller_for("wren"), R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})");
    const JsonValue* tools = parse_json(reply, doc, why) && doc.find("result") ? doc.find("result")->find("tools") : nullptr;
    if (!tools || !tools->is_array()) return fail("tools/list", "no tools in " + reply.substr(0, 200));
    for (const JsonValue& t : tools->array_val) {
        std::string name;
        if (!t.get_string("name", name) || name != "nexus_asked") continue;
        std::string desc, want_desc;
        t.get_string("description", desc);
        want_tool.get_string("description", want_desc);
        if (desc != want_desc) fail("tools/list nexus_asked", "description\n  want: " + want_desc + "\n  got:  " + desc);
        else ++g_pass;
        const JsonValue* schema = t.find("inputSchema");
        if (!schema || !same(*schema, *want_tool.find("inputSchema")))
            fail("tools/list nexus_asked", "inputSchema\n  want: " + dump_json(*want_tool.find("inputSchema")) +
                 "\n  got:  " + (schema ? dump_json(*schema) : std::string("(none)")));
        else ++g_pass;
        return;
    }
    fail("tools/list", "nexus_asked is not offered");
}

void run_scenario(const JsonValue& sc, const fs::path& seeds, int* id) {
    std::string name, seed;
    sc.get_string("name", name);
    std::error_code ec;
    const fs::path tmp = fs::current_path() / "v1-parity-asked-work" / name;
    fs::remove_all(tmp, ec);
    const fs::path house = tmp / "house";
    fs::create_directories(house);
    if (sc.get_string("seed", seed)) fs::copy(seeds / seed, house, fs::copy_options::recursive);

    const JsonValue* overlay = sc.find("v2_steps");
    if (overlay != nullptr) {
        const JsonValue* step_list = sc.find("steps");
        const std::size_t nsteps = step_list != nullptr && step_list->is_array() ? step_list->array_val.size() : 0;
        if (!overlay->is_object()) {
            fail(name, "v2_steps is not an object");
        } else {
            for (const auto& kv : overlay->object_val) {
                bool digits = !kv.first.empty();
                for (char ch : kv.first) {
                    const unsigned char c = static_cast<unsigned char>(ch);
                    digits = digits && c >= '0' && c <= '9';
                }
                unsigned long idx = 0;
                if (digits) {
                    try {
                        idx = std::stoul(kv.first);
                    } catch (const std::exception&) {
                        digits = false;
                    }
                }
                if (!digits || idx >= nsteps)
                    fail(name, "v2_steps key " + kv.first + " is outside the steps");
            }
        }
    }

    Broker b;
    b.start(house.string());
    const JsonValue* steps = sc.find("steps");
    for (std::size_t i = 0; steps && i < steps->array_val.size(); ++i) {
        const JsonValue& st = steps->array_val[i];
        const std::string where = name + "[" + std::to_string(i) + "]";
        bool restart = false;
        if (st.get_bool("restart", restart) && restart) {
            b.start(house.string());
            continue;
        }
        std::string ai, want_text;
        bool want_err = false;
        std::int64_t now = 0;
        st.get_string("ai", ai);
        st.get_string("text", want_text);
        st.get_bool("isError", want_err);
        if (overlay != nullptr && overlay->is_object()) {
            if (const JsonValue* one = overlay->find(std::to_string(i))) {
                one->get_bool("isError", want_err);
                std::string over_text;
                if (one->get_string("text", over_text)) want_text = over_text;
            }
        }
        if (st.get_int("now_ms", now)) b.now = static_cast<std::uint64_t>(now);

        JsonValue params = JsonValue::make_object();
        params.set("name", JsonValue::make_string("nexus_asked"));
        params.set("arguments", expand(*st.find("arguments")));
        JsonValue rpc = JsonValue::make_object();
        rpc.set("jsonrpc", JsonValue::make_string("2.0"));
        rpc.set("id", JsonValue::make_int(++*id));
        rpc.set("method", JsonValue::make_string("tools/call"));
        rpc.set("params", std::move(params));
        const std::string reply = b.srv->handle_json(caller_for(ai), dump_json(rpc));

        JsonValue doc;
        std::string why;
        const JsonValue* result = parse_json(reply, doc, why) ? doc.find("result") : nullptr;
        if (!result) {
            fail(where, "no result (want " + std::string(want_err ? "error" : "receipt") + " \"" + want_text.substr(0, 80) +
                 "\"): " + reply.substr(0, 200));
            continue;
        }
        bool got_err = false;
        std::string got_text;
        result->get_bool("isError", got_err);
        const JsonValue* content = result->find("content");
        if (content && content->is_array() && !content->array_val.empty()) content->array_val[0].get_string("text", got_text);
        if (got_err != want_err || got_text != want_text)
            fail(where, std::string("\n  want ") + (want_err ? "error: " : "ok: ") + want_text + "\n  got  " +
                 (got_err ? "error: " : "ok: ") + got_text);
        else
            ++g_pass;
    }
    fs::remove_all(tmp, ec);
}

}  // namespace

#include "../common/parity_line.h"
int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: asked_parity_test <tests/fixtures/v1-parity/asked/cases.json>\n");
        return 2;
    }
    const fs::path cases = argv[1];
    JsonValue doc;
    std::string why;
    if (!parse_json(read_file(cases), doc, why, false, 4u * 1024u * 1024u)) {
        std::fprintf(stderr, "cases.json: %s\n", why.c_str());
        return 2;
    }
    check_listing(*doc.find("tool"));
    JsonValue* scenarios = doc.mutable_find("scenarios");
    if (scenarios == nullptr || !scenarios->is_array()) {
        std::fprintf(stderr, "cases.json: scenarios is not an array\n");
        return 2;
    }
    std::string ov_err;
    int named = 0;
    if (!nexus::v1_parity::apply_case_overrides(*scenarios, cases.parent_path() / "overrides.json", "asked", ov_err,
                                                named)) {
        std::fprintf(stderr, "%s\n", ov_err.c_str());
        return 2;
    }
    (void)named;
    int id = 1;
    for (std::size_t i = 0; i < scenarios->array_val.size(); ++i)
        run_scenario(scenarios->array_val[i], cases.parent_path() / "seeds", &id);
    std::int64_t count = 0;
    doc.get_int("case_count", count);
    std::printf("nexus_asked v1 parity: %d passed, %d failed (%lld calls + 2 listing checks)\n", g_pass, g_fail,
                static_cast<long long>(count));
    parity_line("v1_parity_asked", g_pass, g_fail);
    return (g_fail == 0 && g_pass > 0) ? 0 : 1;
}
