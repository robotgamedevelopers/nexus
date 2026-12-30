// v1 parity, PORTS row 12 (v1.0.21, PR #1010 "Johnny's walls"): drives v2's driver layer (app/drivers) with the
// fixtures in tests/fixtures/v1-parity/row-12/, made by calling main 01058c7a's own functions (see that README).
//
//   1. Grok's MCP result cut: v1 sets GROK_MAX_MCP_OUTPUT_BYTES = 2 x nexus's tool answer limit (NEXUS_TOOL_ANSWER,
//      default 65536) for Grok only, so a 30 KB nexus answer reaches Grok whole instead of Grok's own 20,000-byte cut.
//      v2 home: build_launch_spec (app/drivers/wall_spec.cpp, Harness::Grok).
//   2. A refused harness call is named in the server log, tool name only (format_grok_permission_refusal, adapters.cpp).
//   3. Grok's startup line tells the AI to call no other tool (compose_startup_context, memory_loader.cpp).
//   4. Status text punctuation and cut, landed notes: no v2 home in app/ yet; each case is reported as a failure.
//
// Usage: row12_parity_test [fixture_dir]. Prints PASS/FAIL per case; exits 1 when any case fails.
// Expected on v2 at 2542e007f: parts 1, 3 and 4 fail; part 2 fails only its 160-character cut case.

#include "adapters.h"
#include "json.h"
#include "memory_loader.h"
#include "wall_spec.h"
#include "../common/v1_check.h"

#include <cstdio>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>

#ifndef ROW12_FIXTURE_DIR
#define ROW12_FIXTURE_DIR "tests/fixtures/v1-parity/row-12"
#endif

using namespace nexus::app::drivers;

namespace {

void report(bool ok, const std::string& part, const std::string& name, const std::string& detail = {}) {
    v1p::Case c(part);
    if (CHECK_V1(ok, name + (detail.empty() ? "" : ": ") + detail))
        std::printf("PASS  [%s] %s%s%s\n", part.c_str(), name.c_str(), detail.empty() ? "" : ": ", detail.c_str());
}

bool load(const std::string& path, JsonValue& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::stringstream ss;
    ss << in.rdbuf();
    return parse_json(ss.str(), out).is_ok();
}

std::optional<std::string> env_of(Harness h, const std::string& home, const std::optional<std::string>& answer) {
    HarnessLaunchOptions opts;
    opts.harness = h;
    opts.binary = "/usr/bin/" + std::string(harness_name(h));
    opts.account_home = home;
    if (answer) opts.base_env["NEXUS_TOOL_ANSWER"] = *answer;
    HarnessLaunchSpec spec;
    if (!build_launch_spec(opts, spec).is_ok()) return std::string("<launch refused>");
    const auto it = spec.env.find("GROK_MAX_MCP_OUTPUT_BYTES");
    if (it == spec.env.end()) return std::nullopt;
    return it->second;
}

void grok_mcp_output(const std::string& dir) {
    JsonValue doc;
    SETUP(load(dir + "/grok_mcp_output.json", doc), "fixture grok_mcp_output.json unreadable");
    for (const auto& c : *doc.get("cases")->as_array()) {
        const std::string name = c.get_str("name").value_or("?");
        const std::optional<std::string> answer = c.get_str("NEXUS_TOOL_ANSWER");
        const std::string want = c.get_str("GROK_MAX_MCP_OUTPUT_BYTES").value_or("");
        const auto got = env_of(Harness::Grok, "/srv/row12/grok", answer);
        report(got && *got == want, "cap", name, "want " + want + ", got " + (got ? *got : std::string("<unset>")));
    }
    for (const auto& [prov, h] : {std::pair{"codex", Harness::Codex}, std::pair{"antigravity", Harness::Antigravity},
                                  std::pair{"muse", Harness::Muse}}) {
        const auto got = env_of(h, std::string("/srv/row12/") + prov, std::nullopt);
        report(!got.has_value(), "cap", std::string("not set for ") + prov, got ? "got " + *got : "");
    }
    // A 30 KB tool result (the PORTS done check's own size): nexus gives it whole (<= 65536), and Grok passes it
    // whole only when its limit is at least that; Grok's built-in 20,000 would cut it.
    const auto limit = env_of(Harness::Grok, "/srv/row12/grok", std::nullopt);
    const long grok_limit = limit && *limit != "<launch refused>" ? std::stol(*limit) : 20000;
    for (const auto& p : *doc.get("payloads")->as_array()) {
        const auto bytes = static_cast<long>(p.get_i64("result_bytes").value_or(0));
        const bool want = p.get_bool("grok_passes_whole_what_nexus_gives").value_or(false);
        const bool got = (bytes < 65536 ? bytes : 65536) <= grok_limit;
        report(got == want, "cap", "a " + std::to_string(bytes) + "-byte result passes Grok whole",
               "Grok limit " + std::to_string(grok_limit));
    }
}

void refused_calls(const std::string& dir) {
    JsonValue doc;
    SETUP(load(dir + "/refused_calls.json", doc), "fixture refused_calls.json unreadable");
    for (const auto& c : *doc.get("cases")->as_array()) {
        const std::string name = c.get_str("name").value_or("?");
        const std::optional<std::string> want = c.get_str("log_line");  // null: an allowed call says nothing
        const auto got = format_grok_permission_refusal(*c.get("params"), *c.get("outcome"));
        report(got == want, "refused", name,
               "want " + want.value_or("<none>") + " | got " + got.value_or("<none>"));
    }
}

void tools_line(const std::string& dir) {
    JsonValue doc;
    SETUP(load(dir + "/grok_tools_line.json", doc), "fixture grok_tools_line.json unreadable");
    const std::string ctx = compose_startup_context(Harness::Grok, "", "", "", true, false, true);
    for (const auto& m : *doc.get("must_contain")->as_array()) {
        const std::string want = m.as_string() ? *m.as_string() : "";
        report(ctx.find(want) != std::string::npos, "line", "Grok startup says: " + want);
    }
}

void status_and_landed(const std::string& dir) {
    JsonValue doc;
    SETUP(load(dir + "/status_and_landed.json", doc), "fixture status_and_landed.json unreadable");
    // No v2 home in app/ for nexus_bus_status status text or friend delivery notes at 2542e007f: every case is owed.
    // When one lands, replace each report below with a call to it.
    const std::string owed = "no v2 home (nexus_bus_status status / friend delivery notes)";
    for (const auto& c : *doc.get("driver_status_query")->as_array())
        report(false, "status", "driver query for " + c.get("args")->dump().substr(0, 80), owed);
    for (const auto& c : *doc.get("hub_status_answer")->as_array())
        report(false, "status", "answer: " + c.get_str("answer").value_or("?").substr(0, 80), owed);
    for (const auto& s : *doc.get("landed_notes")->get("sequence")->as_array())
        report(false, "landed", "observe " + s.get("observe")->dump().substr(0, 80), owed);
}

}  // namespace

int main(int argc, char** argv) {
    v1p::card("v1_parity_row12");
    // Johnny's walls are not v1's Linux wall; no configurable answer limit (rows 2.1, 2.2).
    v1p::expected_fail({
        {"cap", "Johnny walls are not v1s Linux wall; no configurable answer limit"},
        {"refused", "Johnny walls are not v1s Linux wall; no configurable answer limit"},
        {"status", "Johnny walls are not v1s Linux wall; no configurable answer limit"},
        {"landed", "Johnny walls are not v1s Linux wall; no configurable answer limit"},
    });
    const std::string dir = argc > 1 ? argv[1] : ROW12_FIXTURE_DIR;
    grok_mcp_output(dir);
    refused_calls(dir);
    tools_line(dir);
    status_and_landed(dir);
    return v1p::finish();
}
