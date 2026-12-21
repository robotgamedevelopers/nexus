// v1 parity, card tab-address: v2's MCP surface for nexus_bus_send addressing (bare name, nexus/<name>,
// nexus-<ai>-<id>, nexus-<ai>-*), reply_to and its refusals, and the receipt lines (QUEUED, DELIVERED, Scheduled),
// driven step by step from tests/fixtures/v1-parity/tab-address/cases.json (v1's behaviour, main 01058c7a; that
// directory's README cites the source of each case).
//
// Each step calls one MCP tool (tools/call) as the AI of one tab and compares the answer's isError and text with
// v1's, exactly but for the placeholders the fixture names (session ids, message ids, wake ids). Steps with an
// "event" change the world between calls (the clock, a turn that takes in what waits, an AI going off duty).
//
// Usage: tab_address_parity_test <cases.json>   (CMake passes the fixture's path)
// No real time, sockets or network: a ManualClock, a temporary state directory, and nova bridging switched off.
#include "app/broker/json.h"
#include "app/bus/traits.h"
#include "app/engine/engine.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <algorithm>
#include <regex>
#include <stdexcept>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace bus = nexus::app::bus;
namespace drivers = nexus::app::drivers;
using nexus::app::broker::JsonValue;

namespace {

struct World {
    std::map<int, std::uint64_t> tabs;          // fixture tab -> v2 session id
    std::map<int, std::string> tab_ai;          // fixture tab -> AI
    std::map<std::string, std::string> saved;   // captured ids
};

struct Answer {
    bool is_error = true;
    std::string text;
};

std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

std::string str(const JsonValue& v, std::string_view key) {
    std::string out;
    (void)v.get_string(key, out);
    return out;
}

// {tab:N} and ${NAME} filled in; used for arguments and for literal expected fragments.
std::string fill(const std::string& text, const World& w) {
    std::string out;
    for (std::size_t i = 0; i < text.size();) {
        if (text.compare(i, 5, "{tab:") == 0) {
            const auto end = text.find('}', i);
            const int n = std::stoi(text.substr(i + 5, end - i - 5));
            const auto it = w.tabs.find(n);
            out += it == w.tabs.end() ? std::string("<no tab ") + std::to_string(n) + ">" : std::to_string(it->second);
            i = end + 1;
        } else if (text.compare(i, 2, "${") == 0) {
            const auto end = text.find('}', i);
            const auto it = w.saved.find(text.substr(i + 2, end - i - 2));
            out += it == w.saved.end() ? std::string("<unsaved>") : it->second;
            i = end + 1;
        } else {
            out += text[i++];
        }
    }
    return out;
}

std::string escape_regex(const std::string& s) {
    static const std::string special = R"(\^$.|?*+()[]{}/)";
    std::string out;
    for (const char c : s) {
        if (special.find(c) != std::string::npos) out += '\\';
        out += c;
    }
    return out;
}

// The expected text as a whole-string regex: literal text, filled placeholders, and {id:NAME}/{wake:NAME} captures.
std::string template_regex(const std::string& text, const World& w, std::vector<std::string>& captures) {
    std::string re, literal;
    const auto flush = [&] {
        re += escape_regex(fill(literal, w));
        literal.clear();
    };
    for (std::size_t i = 0; i < text.size();) {
        // A reply can repeat the very ID it just introduced. Require an exact
        // backreference now, before the successful match is saved to the world.
        if (text.compare(i, 2, "${") == 0) {
            const auto end = text.find('}', i);
            if (end == std::string::npos) throw std::runtime_error("unterminated ID reference");
            const auto key = text.substr(i + 2, end - i - 2);
            const auto prior = std::find(captures.begin(), captures.end(), key);
            if (prior != captures.end()) {
                flush();
                re += "(?:\\" + std::to_string(1 + (prior - captures.begin())) + ")";
                i = end + 1;
                continue;
            }
        }
        const bool id = text.compare(i, 4, "{id:") == 0;
        const bool wake = text.compare(i, 6, "{wake:") == 0;
        if (id || wake) {
            flush();
            const auto start = i + (id ? 4 : 6);
            const auto end = text.find('}', i);
            captures.push_back(text.substr(start, end - start));
            re += id ? "(nx-[1-9][0-9]*-[0-9a-f]{32})" : "(nw-(?:[0-9a-f]{16}-)?[1-9][0-9]*)";
            i = end + 1;
        } else {
            literal += text[i++];
        }
    }
    flush();
    return re;
}

// Supply the caller's tab at the transport boundary, as the driver does.
Answer call_tool(engine::UnifiedServerEngine& eng, const std::string& ai, std::uint64_t session,
                 const std::string& tool, const JsonValue& args) {
    JsonValue params = JsonValue::make_object();
    params.set("name", JsonValue::make_string(tool));
    params.set("arguments", args);
    JsonValue req = JsonValue::make_object();
    req.set("jsonrpc", JsonValue::make_string("2.0"));
    static std::int64_t request_id = 0;
    req.set("id", JsonValue::make_int(++request_id));
    req.set("method", JsonValue::make_string("tools/call"));
    req.set("params", std::move(params));
    const std::string raw = eng.handle_rpc(ai, nexus::app::broker::dump_json(req), session);

    Answer a;
    JsonValue resp;
    std::string why;
    if (!nexus::app::broker::parse_json(raw, resp, why)) {
        a.text = "<unparsable reply: " + raw + ">";
        return a;
    }
    if (const JsonValue* err = resp.find("error")) {
        a.text = "<json-rpc error: " + str(*err, "message") + ">";
        return a;
    }
    const JsonValue* result = resp.find("result");
    if (result == nullptr) {
        a.text = "<no result: " + raw + ">";
        return a;
    }
    bool is_error = false;
    (void)result->get_bool("isError", is_error);
    a.is_error = is_error;
    if (const JsonValue* content = result->find("content"); content != nullptr && content->is_array())
        for (const JsonValue& part : content->array_val) a.text += str(part, "text");
    return a;
}

JsonValue filled_args(const JsonValue& args, const World& w) {
    JsonValue out = JsonValue::make_object();
    for (const auto& [key, value] : args.object_val)
        out.set(key, value.is_string() ? JsonValue::make_string(fill(value.string_val, w)) : value);
    return out;
}

std::string prompts_of(engine::UnifiedServerEngine& eng, std::uint64_t session) {
    std::string all;
    for (const bus::BusMessage& m : eng.bus().messages_for_session(session)) all += m.prompt + "\n\x1e\n";
    return all;
}

bool check_recipient(engine::UnifiedServerEngine& eng, const JsonValue& spec, const World& w, std::string& why) {
    std::int64_t tab = 0;
    (void)spec.get_int("tab", tab);
    const auto it = w.tabs.find(static_cast<int>(tab));
    if (it == w.tabs.end()) {
        why = "no tab " + std::to_string(tab);
        return false;
    }
    const std::string prompts = prompts_of(eng, it->second);
    if (const JsonValue* has = spec.find("prompt_has"))
        for (const JsonValue& part : has->array_val)
            if (prompts.find(fill(part.string_val, w)) == std::string::npos) {
                why = "tab " + std::to_string(tab) + " lacks: " + fill(part.string_val, w);
                return false;
            }
    if (const JsonValue* lacks = spec.find("prompt_lacks"))
        for (const JsonValue& part : lacks->array_val)
            if (prompts.find(fill(part.string_val, w)) != std::string::npos) {
                why = "tab " + std::to_string(tab) + " holds: " + fill(part.string_val, w);
                return false;
            }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <cases.json>\n", argv[0]);
        return 2;
    }
    std::vector<std::string> references;
    const auto repeat = std::regex(template_regex("{wake:w} cancel ${w}", World{}, references));
    if (!std::regex_match("nw-1 cancel nw-1", repeat) || std::regex_match("nw-1 cancel nw-2", repeat)) {
        std::fprintf(stderr, "wake ID backreference check failed\n");
        return 1;
    }
    JsonValue fixture;
    std::string why;
    if (!nexus::app::broker::parse_json(read_file(argv[1]), fixture, why) || !fixture.is_object()) {
        std::fprintf(stderr, "cannot read fixture %s: %s\n", argv[1], why.c_str());
        return 2;
    }
    std::int64_t clock_ms = 0;
    (void)fixture.get_int("clock_ms", clock_ms);
    bus::ManualClock clock(static_cast<std::uint64_t>(clock_ms));

    const fs::path base = fs::temp_directory_path() / "nexus_v1_parity_tab_address";
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base / "nexus-config", ec);
    // A configured roster gives the transport its owner and bound account.
    // Mock drivers require admin seats, all confined to this temporary home.
    const JsonValue* world = fixture.find("world");
    {
        std::ofstream accounts(base / "nexus-config" / "accounts.json");
        accounts << R"({"version":3,"owner":"pat","accounts":[{"name":"pat-work","provider":"claude","billing":"subscription"}]})";
        std::ofstream seats(base / "nexus-config" / "ais.json");
        seats << R"({"version":2,"ais":[)";
        bool first = true;
        for (const auto& ai : world->find("ais")->array_val) {
            if (!first) seats << ',';
            first = false;
            seats << R"({"name":)" << nexus::app::broker::dump_json(ai)
                  << R"(,"accounts":["pat-work"],"admin":true})";
        }
        seats << "]}";
        if (!accounts || !seats) return 2;
    }
    drivers::MockProcessHost host;
    engine::EngineConfig cfg;
    cfg.driver_process_host_override = &host;
    cfg.state_dir = base.string();
    cfg.clock_override = &clock;
    cfg.day1_bridge_nova_clis = false;   // no host nova CLIs: the native bus or nothing
    engine::UnifiedServerEngine eng(cfg);
    if (const auto st = eng.open(); !st.ok()) {
        std::fprintf(stderr, "engine open failed: %s\n", st.what.c_str());
        return 2;
    }

    // The world (fixture "world"): AIs, the message bus roster, and the open tabs in v1's order.
    World w;
    int setup_fails = 0;
    // Replace the engine's automatic primary tabs with precisely the fixture tabs.
    const auto initial = eng.bus().snapshot();
    for (const auto& session : initial.sessions) {
        if (const auto st = eng.bus().archive_session(session.id); !st.ok) {
            std::fprintf(stderr, "SETUP archive %s: %s\n", session.ai_name.c_str(), st.message.c_str());
            ++setup_fails;
        }
    }
    for (const auto& [ai, names] : world->find("roster")->object_val)
        for (const JsonValue& name : names.array_val)
            if (const auto st = eng.bus().add_outside_endpoint(ai, name.string_val); !st.ok) {
                std::fprintf(stderr, "SETUP roster %s -> %s: %s\n", ai.c_str(), name.string_val.c_str(),
                             st.message.c_str());
                ++setup_fails;
            }
    for (const JsonValue& t : world->find("tabs")->array_val) {
        std::int64_t tab = 0;
        (void)t.get_int("tab", tab);
        const std::string ai = str(t, "ai");
        std::uint64_t id = 0;
        if (const auto st = eng.bus().open_session(ai, id, {}, "local", true); !st.ok) {
            std::fprintf(stderr, "SETUP open_session %s: %s\n", ai.c_str(), st.message.c_str());
            ++setup_fails;
            continue;
        }
        drivers::SessionConfig driver;
        driver.session_id = std::to_string(id);
        driver.ai_name = ai;
        driver.harness = drivers::Harness::Mock;
        driver.binary = "/bin/mock";
        driver.project_dir = base.string();
        auto started = eng.drivers().create_or_update_session(driver);
        if (started.is_ok()) started = eng.drivers().start_driver(driver.session_id);
        if (!started.is_ok()) {
            std::fprintf(stderr, "SETUP driver %s: %s\n", driver.session_id.c_str(), started.message().c_str());
            ++setup_fails;
        }
        w.tabs[static_cast<int>(tab)] = id;
        w.tab_ai[static_cast<int>(tab)] = ai;
    }

    if (setup_fails != 0) {
        eng.close();
        fs::remove_all(base, ec);
        return 2;
    }
    int passed = 0, failed = 0;
    for (const JsonValue& step : fixture.find("steps")->array_val) {
        const std::string id = str(step, "id");
        if (const JsonValue* event = step.find("event")) {
            std::int64_t ms = 0;
            if (event->get_int("clock_ms", ms)) clock.set(static_cast<std::uint64_t>(ms));
            if (const JsonValue* turn = event->find("turn_started")) {
                std::int64_t tab = 0;
                (void)turn->get_int("tab", tab);
                const auto report = eng.bus().dispatch_session(w.tabs.at(static_cast<int>(tab)));
                if (!report.status.ok || report.delivered_messages == 0) {
                    std::fprintf(stderr, "EVENT %s: no delivery: %s %s\n", id.c_str(),
                                 report.status.message.c_str(), report.failure_detail.c_str());
                    ++failed;
                }
            }
            if (const JsonValue* duty = event->find("duty")) {
                const std::string state = str(*duty, "state");
                const bus::Duty d = state == "off" ? bus::Duty::Off
                                  : state == "available" ? bus::Duty::Available : bus::Duty::On;
                if (const auto st = eng.bus().set_duty(str(*duty, "ai"), d); !st.ok)
                    std::fprintf(stderr, "EVENT %s: %s\n", id.c_str(), st.message.c_str());
            }
            continue;
        }
        std::int64_t from = 0;
        (void)step.get_int("from_tab", from);
        const JsonValue* expect = step.find("expect");
        bool want_error = false;
        (void)expect->get_bool("isError", want_error);
        std::vector<std::string> captures;
        const std::string pattern = template_regex(str(*expect, "text"), w, captures);

        const Answer got = call_tool(eng, w.tab_ai[static_cast<int>(from)], w.tabs[static_cast<int>(from)],
                                     str(step, "tool"), filled_args(*step.find("args"), w));
        std::smatch m;
        const bool text_ok = std::regex_match(got.text, m, std::regex(pattern));
        if (text_ok)
            for (std::size_t i = 0; i < captures.size(); ++i) w.saved[captures[i]] = m[i + 1].str();
        bool ok = text_ok && got.is_error == want_error;
        std::string detail;
        if (!ok)
            detail = std::string("isError ") + (got.is_error ? "true" : "false") + " (want " +
                     (want_error ? "true" : "false") + ")\n    got:  " + got.text + "\n    want: " + pattern;
        for (const char* key : {"recipient", "also_recipient", "not_recipient"})
            if (const JsonValue* spec = step.find(key); ok && spec != nullptr) {
                std::string problem;
                if (!check_recipient(eng, *spec, w, problem)) {
                    ok = false;
                    detail = std::string(key) + ": " + problem;
                }
            }
        if (ok) {
            ++passed;
            std::printf("PASS %s\n", id.c_str());
        } else {
            ++failed;
            std::printf("FAIL %s\n    %s\n", id.c_str(), detail.c_str());
        }
    }
    eng.close();
    fs::remove_all(base, ec);
    std::printf("tab-address v1 parity: %d passed, %d failed, %d setup problems\n", passed, failed, setup_fails);
    return failed == 0 && setup_fails == 0 ? 0 : 1;
}
