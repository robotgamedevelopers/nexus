// v1-parity acceptance, PORTS row 16 (v1.0.21, PRs #948 and #951): Grok and Antigravity run walled whole by
// nexus-sandbox on Linux, and setup fetches and verifies the vendors' Linux programs.
//
// Drives v2's homes for the row (app/drivers/wall_spec.h build_launch_spec, render_antigravity_mcp_config_json,
// app/drivers/adapters.h HarnessAdapter::encode_session_open) with the fixture
// tests/fixtures/v1-parity/row-16/cases.json, which holds v1's outputs (main 01058c7a5; the README cites the lines).
// Fixture groups with no v2 surface yet (the Linux check before sign-in, the vendor fetch) are each reported as
// MISSING and fail. Expected to fail on v2 today: the summary line names every case that differs.
//
// Usage: row16_linux_wall_test <path to cases.json>. Pure: no process is started, no file is written, no network.

#include "adapters.h"
#include "json.h"
#include "wall_spec.h"
#include "../common/v1_check.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace d = nexus::app::drivers;

namespace {

// Each fixture case is a case of its own (its id, "<group>/<id>"), with one counted check.
void pass(const std::string& id) {
    v1p::Case c(id);
    CHECK_V1(true, id);
}

void fail(const std::string& id, const std::string& why) {
    v1p::Case c(id);
    CHECK_V1(false, why);
}

std::string str(const d::JsonValue* v) {
    const std::string* s = v ? v->as_string() : nullptr;
    return s ? *s : std::string();
}

bool flag(const d::JsonValue& o, const char* key) {
    const d::JsonValue* v = o.get(key);
    return v && v->as_bool().value_or(false);
}

std::vector<std::string> strings(const d::JsonValue* v) {
    std::vector<std::string> out;
    if (const auto* a = v ? v->as_array() : nullptr) {
        for (const auto& e : *a) out.push_back(str(&e));
    }
    return out;
}

std::string join(const std::vector<std::string>& v) {
    std::string s = "[";
    for (std::size_t i = 0; i < v.size(); ++i) s += (i ? " " : "") + v[i];
    return s + "]";
}

// v1's account_runtime.walled: one --env NAME per name of the spawn's environment that nexus-sandbox does not pass
// by itself (PATH HOME LANG TERM), sorted. The fixture marks the place with "{ENV}"; it is filled from the env v2's
// launch spec would spawn with, so the case checks v1's rule (every name reaches the harness) on v2's own env.
std::vector<std::string> expand_env(const std::vector<std::string>& expect, const std::map<std::string, std::string>& env) {
    static const std::set<std::string> keeps = {"PATH", "HOME", "LANG", "TERM"};
    std::vector<std::string> out;
    for (const auto& part : expect) {
        if (part != "{ENV}") {
            out.push_back(part);
            continue;
        }
        for (const auto& [name, value] : env) {  // std::map: sorted by name, as v1's sorted(env)
            (void)value;
            if (keeps.count(name)) continue;
            out.push_back("--env");
            out.push_back(name);
        }
    }
    return out;
}

void launch_case(const d::JsonValue& c, const std::string& wall_bin) {
    const std::string id = "launch/" + str(c.get("id"));
    d::HarnessLaunchOptions o;
    o.harness = str(c.get("harness")) == "grok" ? d::Harness::Grok : d::Harness::Antigravity;
    o.binary = str(c.get("binary"));
    o.account_home = str(c.get("home"));
    o.login = flag(c, "login");
    o.check = flag(c, "check");
    o.include_project_tools = flag(c, "project");
    // What the engine knows at a Linux start: the wall is wanted, where this build's nexus-sandbox is (empty when the
    // build has none), the turn's cwd, the seat, and the driver's dial descriptor. The grant itself (what the harness
    // reads, writes and reaches) is the harness's own in v1, so no read or write is handed in here; the ports are
    // WallOptions' own default.
    o.wall.use_linux_wall = true;
    o.wall.linux_sandbox_bin = flag(c, "no_wall") ? std::string() : wall_bin;
    o.wall.cwd = str(c.get("cwd"));
    o.wall.admin = flag(c, "admin");
    o.wall.limited = !o.wall.admin;
    if (const auto* fd = c.get("dial_fd"); fd && fd->is_int()) o.wall.dial_fd = static_cast<int>(*fd->as_i64());

    d::HarnessLaunchSpec spec;
    const d::Status st = d::build_launch_spec(o, spec);
    if (const auto* refusal = c.get("expect_refusal")) {
        if (st.is_ok()) return fail(id, "v1 refuses (\"" + str(refusal) + "\"); v2 started " + join(spec.argv));
        if (st.message() != str(refusal)) {
            return fail(id, "refused, but v2 says \"" + st.message() + "\", v1 \"" + str(refusal) + "\"");
        }
        return pass(id);
    }
    if (!st.is_ok()) return fail(id, "v2 refused: " + st.message());
    const auto want = expand_env(strings(c.get("expect_argv")), spec.env);
    if (spec.argv != want) return fail(id, "argv\n  v1 " + join(want) + "\n  v2 " + join(spec.argv));
    pass(id);
}

void mcp_cases(const d::JsonValue& cases) {
    for (const auto& c : *cases.as_array()) {
        const std::string id = "mcp/" + str(c.get("id"));
        const d::JsonValue* expect = c.get("expect");
        if (c.get("cwd")) {
            // session/new for an ACP harness with project tools: v1 names nexus_project's command in mcpServers.
            d::HarnessAdapter grok(d::Harness::Grok);
            d::JsonValue req;
            if (!d::parse_json(grok.encode_session_open(1, str(c.get("cwd")), "", true, "", ""), req).is_ok()) {
                fail(id, "v2's session/new is not JSON");
                continue;
            }
            const d::JsonValue* params = req.get("params");
            if (!params || *params != *expect) {
                fail(id, "session/new params\n  v1 " + expect->dump() + "\n  v2 " + (params ? params->dump() : "none"));
            } else {
                pass(id);
            }
            continue;
        }
        std::optional<int> fd;
        if (const auto* f = c.get("dial_fd"); f && f->is_int()) fd = static_cast<int>(*f->as_i64());
        d::JsonValue cfg;
        if (!d::parse_json(d::render_antigravity_mcp_config_json(str(c.get("socket")), fd), cfg).is_ok()) {
            fail(id, "v2's mcp_config.json is not JSON");
            continue;
        }
        const d::JsonValue* servers = cfg.get("mcpServers");
        const d::JsonValue* server = servers ? servers->get("nexus_project") : nullptr;
        const std::string got_cmd = server ? str(server->get("command")) : std::string();
        const auto got_args = server ? strings(server->get("args")) : std::vector<std::string>{};
        if (got_cmd != str(expect->get("command")) || got_args != strings(expect->get("args"))) {
            fail(id, "MCP command\n  v1 " + str(expect->get("command")) + " " + join(strings(expect->get("args"))) +
                         "\n  v2 " + got_cmd + " " + join(got_args));
        } else {
            pass(id);
        }
    }
}

// Groups v2 has no surface for yet: each case fails as MISSING, naming what v1 does.
void missing(const char* group, const d::JsonValue* cases, const char* v1_does) {
    if (!cases) return;
    auto one = [&](const d::JsonValue& c, std::size_t i) {
        std::string name = str(c.get("id"));
        if (name.empty()) name = std::to_string(i);
        fail(std::string(group) + "/" + name, std::string("MISSING in v2: ") + v1_does);
    };
    if (const auto* a = cases->as_array()) {
        for (std::size_t i = 0; i < a->size(); ++i) one((*a)[i], i);
    } else if (const auto* o = cases->as_object()) {
        for (const auto& [k, v] : *o) {
            if (k == "source" || k == "cli") continue;
            if (const auto* a = v.as_array()) {
                for (std::size_t i = 0; i < a->size(); ++i) one((*a)[i], i);
            }
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    v1p::card("v1_parity_row16");
    // Grok and Antigravity are not walled on Linux as v1 walls them (rows 2.1, 2.2).
    v1p::expected_fail({
        {"launch/grok-chat-dialogue", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"launch/grok-chat-project-tools", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"launch/grok-admin-still-walled", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"launch/grok-login", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"launch/grok-version-probe-has-no-dial", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"launch/grok-project-without-dial-refused", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"launch/grok-no-wall-in-build-refused", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"launch/agy-chat-dialogue", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"launch/agy-chat-project-outside-home", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"launch/agy-chat-project-inside-home", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"launch/agy-admin-still-walled", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"launch/agy-login", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"launch/agy-project-without-dial-refused", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"launch/agy-no-wall-in-build-refused", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"mcp/mcp-in-linux-wall-is-dial", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"mcp/acp-session-params-four-fields", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"walled/env-names-sorted-keeps-dropped", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"walled/not-the-wall-unchanged", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"walled/wall-without-separator-unchanged", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"walled/only-keeps-no-env-flags", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"check/linux-grok-no-wall-in-build", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"check/linux-agy-no-variable", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"check/linux-grok-kernel-cannot-hold", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"check/linux-grok-check-silent-nonzero", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"check/linux-grok-check-timeout", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"check/linux-grok-wall-holds", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"check/other-os-grok-neither", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"check/no-sandbox-flag-skips", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"fetch/0", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"fetch/1", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"fetch/2", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"fetch/3", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"fetch/4", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"fetch/5", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"fetch/grok-hash-mismatch", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"fetch/not-https", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"fetch/unknown-harness", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"fetch/agy-manifest-incomplete", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"fetch/agy-archive-no-program", "Grok and Antigravity are not walled on Linux as v1 walls them"},
        {"fetch/bad-version", "Grok and Antigravity are not walled on Linux as v1 walls them"},
    });
    SETUP(argc == 2, std::string("usage: ") + argv[0] + " <tests/fixtures/v1-parity/row-16/cases.json>");
    std::ifstream in(argv[1], std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    d::JsonValue doc;
    SETUP(in && d::parse_json(text, doc, 1u << 22).is_ok() && doc.is_object(),
          std::string("cannot read fixture ") + argv[1]);
    SETUP(doc.get("launch") && doc.get("launch")->as_array() && doc.get("mcp") && doc.get("mcp")->as_array(),
          "fixture has no launch or mcp array");
    const std::string wall_bin = str(doc.get("wall"));
    for (const auto& c : *doc.get("launch")->as_array()) launch_case(c, wall_bin);
    mcp_cases(*doc.get("mcp"));
    missing("walled", doc.get("walled"),
            "account_runtime.walled: --env NAME for each spawn env name except PATH HOME LANG TERM, sorted, after "
            "argv[0], only when argv[0] is nexus-sandbox and has --");
    missing("check", doc.get("check"),
            "driver.check_sandbox: before sign-in, a Linux Grok/Antigravity check runs `nexus-sandbox check` and "
            "says why the wall cannot be held (cause, fix, fields as in the fixture)");
    missing("fetch", doc.get("fetch"),
            "harness_fetch: setup fetches Grok 1.0.88 pinned by SHA-256 and Antigravity by its updater manifest's "
            "SHA-512 into harness-binaries/<harness>-<version>-<os>-<arch>/<program>");

    return v1p::finish();
}
