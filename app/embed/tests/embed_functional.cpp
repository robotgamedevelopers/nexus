// Functional tests of libnexus: real sockets on 127.0.0.1, real files, real processes (tests/fake_harness.cpp
// installed as claude and codex in a temporary harness_dir), and the shared library loaded with dlopen.
//
// With NEXUS_EMBED_REAL_CLIS=1 and NEXUS_EMBED_REAL_HARNESS_DIR set to a directory holding the real claude and codex,
// it also starts each real CLI in game-only mode with a dummy grant (no subscription is spent: the dummy is refused by
// the provider) and requires the start-up tool check to pass against the real CLI's own report.

#include "runtime.h"

#include "http_client.h"
#include "test_check.h"

#include <dlfcn.h>
#include <signal.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace nexus::embed;
using nexus::app::drivers::HarnessLaunchSpec;
using nexus::app::drivers::JsonValue;
using nexus::app::drivers::parse_json;

namespace {

const nexus_api* nx = nullptr;
std::string g_root;

const char kClaudeToken[] = "tok-claude-0123456789abcdef-SECRET";
const char kCodexAuth[] = R"({"OPENAI_API_KEY":null,"tokens":{"access_token":"tok-codex-SECRET-0123456789"}})";

std::string fnv_hex(const std::string& s) {
    std::uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(h));
    return buf;
}

bool exists(const std::string& p) {
    struct stat st{};
    return ::lstat(p.c_str(), &st) == 0;
}

template <typename F>
bool wait_for(F pred, int seconds = 20) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (std::chrono::steady_clock::now() < end) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return pred();
}

std::vector<std::string> g_log;
void log_fn(void*, nxe_log_level, const char* utf8, std::size_t len) { g_log.emplace_back(utf8, len); }

// ---- a fake game: a tiny in-memory world the tools read ----
struct World {
    std::int64_t frame = 0;
};

nxe_status get_unit(void* user, const char* args, std::size_t len, nxe_reply* reply) {
    (void)user;
    JsonValue v;
    if (!parse_json(std::string_view(args, len), v).is_ok()) return NXE_BAD_ARG;
    const std::string out = "{\"id\":" + std::to_string(v.get_i64("id").value_or(0)) + ",\"hp\":40}";
    reply->write(reply->ctx, out.data(), out.size());
    return NXE_OK;
}

nxe_status move_unit(void* user, const char* args, std::size_t len, nxe_decision* out, nxe_reply* reply) {
    (void)user;
    (void)reply;
    JsonValue v;
    if (!parse_json(std::string_view(args, len), v).is_ok()) return NXE_BAD_ARG;
    out->kind = 3;
    out->actor = static_cast<std::uint32_t>(v.get_i64("unit").value_or(0));
    out->args[0] = v.get_i64("zone").value_or(0);
    return NXE_OK;
}

const nxe_tool_def kTools[2] = {
    {"get_unit", "A unit by id", R"({"type":"object","properties":{"id":{"type":"integer"}}})", NXE_TOOL_OBSERVE,
     get_unit, nullptr, nullptr},
    {"move_unit", "Order a unit to a zone",
     R"({"type":"object","properties":{"unit":{"type":"integer"},"zone":{"type":"integer"}}})", NXE_TOOL_DECIDE,
     nullptr, move_unit, nullptr},
};

nxe_runtime* make_runtime(const std::string& harness_dir, nxe_launch_wrap_fn wrap = nullptr,
                          std::uint32_t flags = NXE_RUNTIME_ALLOW_UNWALLED, const std::string& state_name = "state") {
    nxe_runtime_config cfg{};
    cfg.abi_version = NEXUS_ABI_VERSION;
    cfg.role = NXE_ROLE_SERVER;
    const std::string state = g_root + "/" + state_name;
    cfg.state_dir = state.c_str();
    cfg.harness_dir = harness_dir.c_str();
    cfg.log = log_fn;
    cfg.launch_wrap = wrap;
    cfg.flags = flags;
    nxe_runtime* rt = nullptr;
    CHECK(nx->runtime_create(&cfg, &rt) == NXE_OK);
    return rt;
}

void load_grants(nxe_runtime* rt) {
    nxe_grant g{};
    g.abi_version = NEXUS_ABI_VERSION;
    g.harness = NXE_HARNESS_CLAUDE;
    g.account = "commander";
    g.subject = "ai@example.com";
    g.secret = reinterpret_cast<const std::uint8_t*>(kClaudeToken);
    g.secret_len = std::strlen(kClaudeToken);
    CHECK(nx->signin_load(rt, &g) == NXE_OK);
    g.harness = NXE_HARNESS_CODEX;
    g.secret = reinterpret_cast<const std::uint8_t*>(kCodexAuth);
    g.secret_len = std::strlen(kCodexAuth);
    CHECK(nx->signin_load(rt, &g) == NXE_OK);
}

nxe_session* make_session(nxe_runtime* rt, nxe_harness h, const char* name, std::uint32_t outbox = 8) {
    nxe_session_config sc{};
    sc.abi_version = NEXUS_ABI_VERSION;
    sc.name = name;
    sc.harness = h;
    sc.account = "commander";
    sc.system_prompt = "You command the fleet.";
    sc.opening_prompt = "Begin.";
    sc.outbox_capacity = outbox;
    sc.start_timeout_ms = 15000;
    nxe_session* s = nullptr;
    CHECK(nx->session_create(rt, &sc, kTools, 2, &s) == NXE_OK);
    return s;
}

// The test's launch hook: passes the spawn through, adds the fake's mode, and checks no token byte is in it.
LaunchWrap passthrough(const std::string& mode, std::vector<HarnessLaunchSpec>* seen = nullptr) {
    return [mode, seen](const HarnessLaunchSpec& in, const nxe_launch& c_in, HarnessLaunchSpec& out) {
        CHECK(c_in.mcp_port != 0);
        CHECK(std::string(c_in.session_dir).find(g_root + "/state/sessions/") == 0);
        for (const auto& a : in.argv) {
            CHECK(a.find("SECRET") == std::string::npos);
        }
        for (const auto& [k, v] : in.env) {
            CHECK(v.find("SECRET") == std::string::npos);
        }
        out = in;
        out.env["FAKE_MODE"] = mode;
        out.env["FAKE_DECIDE"] = "move_unit";
        out.env["FAKE_DECIDE_ARGS"] = R"({"unit":5,"zone":9})";
        if (seen) seen->push_back(in);
        return NXE_OK;
    };
}

std::string last_error(nxe_session* s) {
    char* e = nx->session_last_error(s);
    std::string out = e ? e : "";
    nx->string_free(e);
    return out;
}

std::vector<nxe_event> drain_events(nxe_session* s) {
    std::vector<nxe_event> out;
    nxe_event ev;
    while (nx->session_poll_event(s, &ev) == NXE_OK) out.push_back(ev);
    return out;
}

// ---- tests ----

void test_dlopen_table() {
    void* lib = ::dlopen(NEXUS_SHARED_PATH, RTLD_NOW | RTLD_LOCAL);
    CHECK(lib != nullptr);
    if (!lib) {
        std::fprintf(stderr, "dlopen: %s\n", ::dlerror());
        return;
    }
    auto ver = reinterpret_cast<nexus_abi_version_fn>(::dlsym(lib, "nexus_abi_version"));
    auto get = reinterpret_cast<nexus_get_api_fn>(::dlsym(lib, "nexus_get_api"));
    CHECK(ver && get);
    CHECK(ver && ver() == NEXUS_ABI_VERSION);
    CHECK(get && get(NEXUS_ABI_VERSION + 1) == nullptr);
    const nexus_api* api = get ? get(NEXUS_ABI_VERSION) : nullptr;
    CHECK(api && api->abi_version == NEXUS_ABI_VERSION && api->struct_size == sizeof(nexus_api));
    CHECK(::dlsym(lib, "api_runtime_create") == nullptr); // internal names are hidden
    if (api) {
        nxe_runtime_config cfg{};
        cfg.abi_version = NEXUS_ABI_VERSION;
        cfg.role = NXE_ROLE_SERVER;
        const std::string state = g_root + "/dl-state";
        cfg.state_dir = state.c_str();
        cfg.harness_dir = "/nonexistent";
        nxe_runtime* rt = nullptr;
        CHECK(api->runtime_create(&cfg, &rt) == NXE_WALL_UNAVAILABLE && rt == nullptr); // fail closed
        cfg.abi_version = 99;
        CHECK(api->runtime_create(&cfg, &rt) == NXE_VERSION);
        CHECK(std::strcmp(api->status_name(NXE_TOOLS_UNEXPECTED), "tools unexpected") == 0);
    }
    ::dlclose(lib);
}

void test_tools_only_session_over_http() {
    nxe_runtime* rt = make_runtime("/nonexistent");
    nxe_session* s = make_session(rt, NXE_HARNESS_NONE, "probe", 2);
    CHECK(nx->session_start(s) == NXE_OK);
    const std::uint16_t port = s->listener.port();
    const std::string bearer = s->bearer;
    CHECK(port != 0 && bearer.size() == 64);
    struct stat st{};
    CHECK(::stat(s->dir.c_str(), &st) == 0 && (st.st_mode & 0777) == 0700);

    const std::string host = "127.0.0.1:" + std::to_string(port);
    const std::string list = R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})";
    CHECK(http_post(port, "/mcp", list, {{"Host", host}}).status == 401);
    CHECK(http_post(port, "/mcp", list, {{"Host", host}, {"Authorization", "Bearer " + std::string(64, 'f')}}).status == 401);
    CHECK(http_post(port, "/mcp", list, {{"Host", "evil.example"}, {"Authorization", "Bearer " + bearer}}).status == 403);
    CHECK(http_post(port, "/mcp", list,
                    {{"Host", host}, {"Origin", "http://evil.example"}, {"Authorization", "Bearer " + bearer}})
              .status == 403);
    CHECK(http_raw(port, "GET /mcp HTTP/1.1\r\nHost: " + host + "\r\nAuthorization: Bearer " + bearer +
                             "\r\nConnection: close\r\n\r\n")
              .status == 405);
    CHECK(http_raw(port, "this is not http\r\n\r\n").status == 400);

    const HttpResult ok = http_post(port, "/mcp", list, {{"Host", host}, {"Authorization", "Bearer " + bearer}});
    CHECK(ok.status == 200 && ok.body.find("\"move_unit\"") != std::string::npos);

    // Pipelined keep-alive: two requests in one write, two answers.
    const std::string one = R"({"jsonrpc":"2.0","id":7,"method":"ping"})";
    std::string req = "POST /mcp HTTP/1.1\r\nHost: " + host + "\r\nAuthorization: Bearer " + bearer +
                      "\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(one.size()) + "\r\n\r\n" + one;
    const HttpResult two = http_raw(port, req + req.substr(0, req.size()) );
    CHECK(two.status == 200);

    CHECK(nx->session_note_frame(s, 50) == NXE_OK);
    CHECK(nx->session_note_frame(s, 49) == NXE_BAD_ARG);
    const std::string call = R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"move_unit","arguments":{"unit":4,"zone":6}}})";
    for (int i = 0; i < 3; ++i) {
        const HttpResult r = http_post(port, "/mcp", call, {{"Host", host}, {"Authorization", "Bearer " + bearer}});
        CHECK(r.status == 200);
        CHECK((i < 2) == (r.body.find("queued: decision") != std::string::npos)); // the third finds the outbox full
    }
    char* res = nullptr;
    CHECK(nx->session_call_tool(s, "get_unit", R"({"id":3})", &res) == NXE_OK);
    CHECK(res && std::string(res).find("\\\"hp\\\":40") != std::string::npos);
    nx->string_free(res);

    nxe_decision out[4];
    std::uint32_t n = 0;
    CHECK(nx->session_poll_decisions(s, out, 4, &n) == NXE_OK && n == 2);
    CHECK(out[0].seq == 1 && out[1].seq == 2 && out[0].actor == 4 && out[0].args[0] == 6 && out[0].observed_frame == 50);
    CHECK(nx->session_poll_decisions(s, out, 4, &n) == NXE_EMPTY);

    bool refused = false;
    for (const auto& e : drain_events(s)) refused = refused || e.kind == NXE_EV_REFUSED_CALL;
    CHECK(refused);
    for (const auto& line : g_log) CHECK(line.find(bearer) == std::string::npos);

    const std::string dir = s->dir;
    CHECK(nx->session_stop(s) == NXE_OK);
    CHECK(!exists(dir));
    CHECK(http_post(port, "/mcp", list, {{"Host", host}, {"Authorization", "Bearer " + bearer}}).status == 0);
    CHECK(nx->session_poll_decisions(s, out, 4, &n) == NXE_CLOSED);
    CHECK(nx->session_start(s) == NXE_STATE);
    nx->session_destroy(s);
    nx->runtime_destroy(rt);
}

std::string install_fakes() {
    const std::string dir = g_root + "/harness";
    CHECK(make_private_dir(dir).is_ok());
    for (const char* name : {"claude", "codex"}) {
        const std::string link = dir + "/" + name;
        ::unlink(link.c_str());
        CHECK(::symlink(FAKE_HARNESS_PATH, link.c_str()) == 0);
    }
    return dir;
}

void run_cli_session(nxe_harness h, const char* name) {
    const std::string hdir = install_fakes();
    nxe_runtime* rt = make_runtime(hdir);
    load_grants(rt);
    nxe_session* s = make_session(rt, h, name);
    std::vector<HarnessLaunchSpec> seen;
    s->test_wrap = passthrough("ok", &seen);
    const nxe_status st = nx->session_start(s);
    CHECK(st == NXE_OK);
    if (st != NXE_OK) {
        std::fprintf(stderr, "%s start: %s\n", name, last_error(s).c_str());
        nx->session_destroy(s);
        nx->runtime_destroy(rt);
        return;
    }
    const std::string dir = s->dir;
    CHECK(seen.size() == 1);
    CHECK(nx->session_send(s, "Move again.", 11) == NXE_OK);

    std::vector<nxe_event> events;
    int turns = 0;
    CHECK(wait_for([&] {
        for (const auto& e : drain_events(s)) {
            events.push_back(e);
            turns += e.kind == NXE_EV_TURN_END;
        }
        return turns >= 2;
    }));
    const std::string token = h == NXE_HARNESS_CLAUDE ? kClaudeToken : kCodexAuth;
    bool token_seen = false, queued = false;
    for (const auto& e : events) {
        const std::string t(e.text, e.text_len);
        if (e.kind == NXE_EV_TEXT) {
            token_seen = token_seen || t.find("token-fnv:" + fnv_hex(token)) != std::string::npos;
            queued = queued || t.find("queued: decision") != std::string::npos;
        }
        CHECK(t.find("SECRET") == std::string::npos);
    }
    CHECK(token_seen); // the CLI got exactly the grant's bytes (descriptor for claude, 0600 file for codex)
    CHECK(queued);
    nxe_decision out[8];
    std::uint32_t n = 0;
    CHECK(nx->session_poll_decisions(s, out, 8, &n) == NXE_OK && n == 2);
    CHECK(out[0].kind == 3 && out[0].actor == 5 && out[0].args[0] == 9);

    CHECK(nx->session_stop(s) == NXE_OK);
    CHECK(!exists(dir)); // the private dir, the token file with it, is gone
    for (const auto& line : g_log) CHECK(line.find("SECRET") == std::string::npos);
    nx->session_destroy(s);
    nx->runtime_destroy(rt);
}

void expect_refused_start(nxe_harness h, const char* mode, nxe_status want, const char* why) {
    const std::string hdir = install_fakes();
    nxe_runtime* rt = make_runtime(hdir);
    load_grants(rt);
    nxe_session* s = make_session(rt, h, mode);
    s->test_wrap = passthrough(mode);
    const nxe_status st = nx->session_start(s);
    const std::string err = last_error(s);
    CHECK(st == want);
    if (st != want || err.find(why) == std::string::npos) {
        std::fprintf(stderr, "mode %s: status %s, error: %s (wanted '%s')\n", mode, nx->status_name(st), err.c_str(), why);
    }
    CHECK(err.find(why) != std::string::npos);
    CHECK(s->dir.empty() || !exists(s->dir));
    nx->session_destroy(s);
    nx->runtime_destroy(rt);
}

void test_provider_tool_ends_session() {
    const std::string hdir = install_fakes();
    nxe_runtime* rt = make_runtime(hdir);
    load_grants(rt);
    nxe_session* s = make_session(rt, NXE_HARNESS_CLAUDE, "provider");
    s->test_wrap = passthrough("provider_tool");
    CHECK(nx->session_start(s) == NXE_OK);
    bool ended = false;
    CHECK(wait_for([&] {
        for (const auto& e : drain_events(s)) {
            ended = ended || (e.kind == NXE_EV_ERROR && e.status == NXE_TOOLS_UNEXPECTED);
        }
        return ended;
    }));
    nx->session_destroy(s);
    nx->runtime_destroy(rt);
}

void test_start_refusals() {
    const std::string hdir = install_fakes();
    // No grant.
    {
        nxe_runtime* rt = make_runtime(hdir);
        nxe_session* s = make_session(rt, NXE_HARNESS_CLAUDE, "nogrant");
        s->test_wrap = passthrough("ok");
        CHECK(nx->session_start(s) == NXE_SIGNED_OUT);
        nx->session_destroy(s);
        nx->runtime_destroy(rt);
    }
    // No agy installed.
    {
        nxe_runtime* rt = make_runtime(hdir);
        nxe_grant g{NEXUS_ABI_VERSION, NXE_HARNESS_AGY, "commander", nullptr,
                    reinterpret_cast<const std::uint8_t*>("agy-token-SECRET"), 16, 0};
        CHECK(nx->signin_load(rt, &g) == NXE_OK);
        nxe_session* s = make_session(rt, NXE_HARNESS_AGY, "noagy");
        CHECK(nx->session_start(s) == NXE_HARNESS_MISSING);
        nx->session_destroy(s);
        nx->runtime_destroy(rt);
    }
    // The hook refuses; the hook smuggles the token into the environment; the hook names a relative binary.
    for (int variant = 0; variant < 3; ++variant) {
        nxe_runtime* rt = make_runtime(hdir);
        load_grants(rt);
        nxe_session* s = make_session(rt, NXE_HARNESS_CLAUDE, "hook");
        s->test_wrap = [variant](const HarnessLaunchSpec& in, const nxe_launch&, HarnessLaunchSpec& out) {
            out = in;
            if (variant == 0) return NXE_WALL_UNAVAILABLE;
            if (variant == 1) out.env["LEAK"] = kClaudeToken;
            if (variant == 2) out.argv[0] = "claude";
            return NXE_OK;
        };
        CHECK(nx->session_start(s) == NXE_WALL_UNAVAILABLE);
        nx->session_destroy(s);
        nx->runtime_destroy(rt);
    }
    // A claude token with a newline cannot be delivered on one line.
    {
        nxe_runtime* rt = make_runtime(hdir);
        nxe_grant g{NEXUS_ABI_VERSION, NXE_HARNESS_CLAUDE, "commander", nullptr,
                    reinterpret_cast<const std::uint8_t*>("abc\ndefghijk"), 12, 0};
        CHECK(nx->signin_load(rt, &g) == NXE_GRANT_INVALID);
        nxe_grant_info info{};
        CHECK(nx->signin_status(rt, NXE_HARNESS_CLAUDE, "commander", &info) == NXE_SIGNED_OUT);
        load_grants(rt);
        CHECK(nx->signin_status(rt, NXE_HARNESS_CLAUDE, "commander", &info) == NXE_OK);
        CHECK(info.loaded == 1 && std::strcmp(info.subject, "ai@example.com") == 0);
        CHECK(nx->signin_forget(rt, NXE_HARNESS_CLAUDE, "commander") == NXE_OK);
        CHECK(nx->signin_status(rt, NXE_HARNESS_CLAUDE, "commander", &info) == NXE_SIGNED_OUT);
        nx->runtime_destroy(rt);
    }
}

// The C hook path: a hook that wraps through nxe_launch_out (as part B's wall will).
std::vector<std::string> g_hook_argv;
nxe_status c_hook(void* user, const nxe_launch* in, nxe_launch_out* out) {
    (void)user;
    g_hook_argv.assign(in->argv, in->argv + in->argc);
    for (std::size_t i = 0; i < in->argc; ++i) out->arg(out->ctx, in->argv[i]);
    for (std::size_t i = 0; i < in->envc; ++i) {
        const std::string kv = in->env[i];
        const std::size_t eq = kv.find('=');
        out->env(out->ctx, kv.substr(0, eq).c_str(), kv.substr(eq + 1).c_str());
    }
    out->env(out->ctx, "FAKE_MODE", "ok");
    out->env(out->ctx, "FAKE_DECIDE", "move_unit");
    out->env(out->ctx, "FAKE_DECIDE_ARGS", R"({"unit":1,"zone":2})");
    CHECK(in->keep_fdc == 1 && in->keep_fds[0] >= 3); // claude's token descriptor
    CHECK(in->mcp_port != 0);
    return NXE_OK;
}

std::string call(const nexus_api* api, nxe_session* s, const char* tool, const char* args) {
    char* r = nullptr;
    CHECK(api->session_call_tool(s, tool, args, &r) == NXE_OK);
    std::string out = r ? r : "";
    api->string_free(r);
    return out;
}

// Several runtimes in one process share nothing: each has its own sessions, outbox numbering and directories, and
// one is destroyed while the other goes on.
void test_two_runtimes() {
    nxe_runtime* a = make_runtime("/nonexistent", nullptr, NXE_RUNTIME_ALLOW_UNWALLED, "state-a");
    nxe_runtime* b = make_runtime("/nonexistent", nullptr, NXE_RUNTIME_ALLOW_UNWALLED, "state-b");
    CHECK(a && b && a != b);
    nxe_session* sa = make_session(a, NXE_HARNESS_NONE, "same-name");
    nxe_session* sb = make_session(b, NXE_HARNESS_NONE, "same-name");
    CHECK(nx->session_start(sa) == NXE_OK && nx->session_start(sb) == NXE_OK);
    CHECK(sa->listener.port() != sb->listener.port());
    CHECK(sa->bearer != sb->bearer);
    CHECK(call(nx, sa, "move_unit", R"({"unit":1,"zone":1})").find("queued: decision 1,") != std::string::npos);
    CHECK(call(nx, sa, "move_unit", R"({"unit":1,"zone":2})").find("queued: decision 2,") != std::string::npos);
    CHECK(call(nx, sb, "move_unit", R"({"unit":2,"zone":3})").find("queued: decision 1,") != std::string::npos);
    // a's bearer is refused by b's server.
    const std::string host_b = "127.0.0.1:" + std::to_string(sb->listener.port());
    CHECK(http_post(sb->listener.port(), "/mcp", R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})",
                    {{"Host", host_b}, {"Authorization", "Bearer " + sa->bearer}})
              .status == 401);
    const std::string dir_a = sa->dir;
    nx->runtime_destroy(a); // stops and frees sa
    CHECK(!exists(dir_a));
    nxe_decision out[4];
    std::uint32_t n = 0;
    CHECK(nx->session_poll_decisions(sb, out, 4, &n) == NXE_OK && n == 1 && out[0].actor == 2 && out[0].args[0] == 3);
    CHECK(call(nx, sb, "get_unit", R"({"id":2})").find("hp") != std::string::npos);
    nx->runtime_destroy(b);
}

// Load, use, unload and load again: the shared library, alongside the static copy this test links, keeps no state
// across a reload and needs nothing of the first load.
void test_load_unload_reload() {
    for (int round = 0; round < 3; ++round) {
        void* lib = ::dlopen(NEXUS_SHARED_PATH, RTLD_NOW | RTLD_LOCAL);
        CHECK(lib != nullptr);
        if (!lib) return;
        auto get = reinterpret_cast<nexus_get_api_fn>(::dlsym(lib, "nexus_get_api"));
        const nexus_api* api = get ? get(NEXUS_ABI_VERSION) : nullptr;
        CHECK(api != nullptr && api != nx); // the shared copy, not this test's static one
        if (!api) {
            ::dlclose(lib);
            return;
        }
        nxe_runtime_config cfg{};
        cfg.abi_version = NEXUS_ABI_VERSION;
        cfg.role = NXE_ROLE_CLIENT;
        const std::string state = g_root + "/reload-" + std::to_string(round);
        cfg.state_dir = state.c_str();
        cfg.harness_dir = "/nonexistent";
        cfg.flags = NXE_RUNTIME_ALLOW_UNWALLED;
        nxe_runtime* rt = nullptr;
        CHECK(api->runtime_create(&cfg, &rt) == NXE_OK);
        nxe_session_config sc{};
        sc.abi_version = NEXUS_ABI_VERSION;
        sc.name = "reload";
        sc.harness = NXE_HARNESS_NONE;
        nxe_session* s = nullptr;
        CHECK(api->session_create(rt, &sc, kTools, 2, &s) == NXE_OK);
        CHECK(api->session_start(s) == NXE_OK);
        // A fresh load numbers from 1 again: nothing carried over from the round before.
        CHECK(call(api, s, "move_unit", R"({"unit":1,"zone":1})").find("queued: decision 1,") != std::string::npos);
        api->runtime_destroy(rt); // stops the session and joins its threads before the unload
        CHECK(::dlclose(lib) == 0);
    }
}

// A CLI that double-forks a process out of its group and session, which ignores SIGTERM and keeps creating files in
// the session directory: stop must kill it and leave no directory behind.
void test_escapee_is_killed_and_dir_wiped() {
    const std::string hdir = install_fakes();
    nxe_runtime* rt = make_runtime(hdir);
    load_grants(rt);
    nxe_session* s = make_session(rt, NXE_HARNESS_CLAUDE, "escape");
    s->test_wrap = passthrough("escape");
    const nxe_status st = nx->session_start(s);
    CHECK(st == NXE_OK);
    if (st != NXE_OK) {
        std::fprintf(stderr, "escape start: %s\n", last_error(s).c_str());
        nx->session_destroy(s);
        nx->runtime_destroy(rt);
        return;
    }
    const std::string dir = s->dir;
    const std::string pidfile = dir + "/work/escape.pid";
    pid_t escapee = 0;
    CHECK(wait_for([&] {
        FILE* f = std::fopen(pidfile.c_str(), "r");
        if (!f) return false;
        long v = 0;
        const bool ok = std::fscanf(f, "%ld", &v) == 1 && v > 1;
        std::fclose(f);
        escapee = static_cast<pid_t>(v);
        return ok;
    }));
    CHECK(escapee > 1);
    CHECK(wait_for([&] { return exists(dir + "/work/escape-20"); })); // it is writing
    CHECK(::getpgid(escapee) != static_cast<pid_t>(s->proc->pid())); // it left the CLI's process group
    CHECK(::getsid(escapee) != ::getsid(static_cast<pid_t>(s->proc->pid()))); // and its session

    CHECK(nx->session_stop(s) == NXE_OK);
    if (escapee > 1) {
        CHECK(wait_for([&] { return ::kill(escapee, 0) != 0 && errno == ESRCH; }, 10));
        if (::kill(escapee, 0) == 0) {
            std::fprintf(stderr, "the escapee %d survived the stop\n", static_cast<int>(escapee));
            (void)::kill(escapee, SIGKILL);
        }
    }
    CHECK(!exists(dir));
    nx->session_destroy(s);
    nx->runtime_destroy(rt);
}

#if defined(__linux__)
// The walled tree cannot end its reaper: kill, tgkill and the group kill are refused (EPERM) and pidfd_open answers
// ENOSYS. Then an escapee leaves the group and the session and clears its environment, so only the reaper can find
// it: it must be dead after the stop, and the directory gone.
void test_reaper_cannot_be_killed() {
    const std::string hdir = install_fakes();
    nxe_runtime* rt = make_runtime(hdir);
    load_grants(rt);
    nxe_session* s = make_session(rt, NXE_HARNESS_CLAUDE, "killreaper");
    s->test_wrap = passthrough("kill_reaper");
    const int leak = ::open("/dev/null", O_RDONLY); // no O_CLOEXEC: a host descriptor the CLI must not inherit
    const nxe_status st = nx->session_start(s);
    if (leak >= 0) ::close(leak);
    CHECK(st == NXE_OK);
    if (st != NXE_OK) {
        std::fprintf(stderr, "kill_reaper start: %s\n", last_error(s).c_str());
        nx->session_destroy(s);
        nx->runtime_destroy(rt);
        return;
    }
    const std::string dir = s->dir;
    const pid_t reaper = static_cast<pid_t>(s->proc->pid());
    pid_t escapee = 0;
    CHECK(wait_for([&] {
        FILE* f = std::fopen((dir + "/work/escape.pid").c_str(), "r");
        if (!f) return false;
        long v = 0;
        const bool ok = std::fscanf(f, "%ld", &v) == 1 && v > 1;
        std::fclose(f);
        escapee = static_cast<pid_t>(v);
        return ok;
    }));
    std::string report;
    {
        std::ifstream f(dir + "/work/reaper_kill.txt");
        std::getline(f, report);
    }
    std::printf("embed_functional: kill_reaper: %s\n", report.c_str());
    const auto said = [&](const char* call, int err) {
        const std::string want = std::string(" ") + call + "=" + std::to_string(err) + " ";
        const bool ok = (" " + report).find(want) != std::string::npos;
        if (!ok) std::fprintf(stderr, "kill_reaper: wanted%sin: %s\n", want.c_str(), report.c_str());
        return ok;
    };
    CHECK(said("kill", EPERM));
    CHECK(said("tkill", EPERM));
    CHECK(said("tgkill", EPERM));
    CHECK(said("rt_sigqueueinfo", EPERM));
    CHECK(said("rt_tgsigqueueinfo", EPERM));
    CHECK(said("all", EPERM));
    CHECK(said("group", EPERM));
    CHECK(said("prlimit", EPERM));
    CHECK(said("pidfd_open", ENOSYS));
    CHECK(said("pidfd_send_signal", ENOSYS));
    CHECK(said("ptrace_reaper", EPERM));
    CHECK(said("ptrace_child", EPERM)); // the filter's rule: Yama alone would let it attach its own child
    CHECK(said("join", EPERM));         // no process of the tree can enter the reaper's group, so kill(0) misses it
    // Nothing of the host's but stdio and the token reaches the CLI.
    CHECK(said("extra_fds", 0));
    // Another process's memory, the host's included: refused for every target.
    CHECK(said("vm_writev_host0", EPERM));
    CHECK(said("vm_readv_self0", EPERM));
    // Slowing or starving the reaper: refused unless aimed at the caller itself.
    CHECK(said("setprio", EPERM));
    CHECK(said("setprio_pgrp", EPERM));
    CHECK(said("setprio_user", EPERM));
    CHECK(said("setprio_self", 0));
    CHECK(said("sched_idle", EPERM));
    CHECK(said("sched_param", EPERM));
    CHECK(said("sched_attr", EPERM));
    CHECK(said("affinity", EPERM));
    CHECK(said("affinity_self", 0));
    CHECK(said("ioprio", EPERM));
    CHECK(said("ioprio_user", EPERM));
    // Signals by file ownership and terminal: refused whatever the target.
    CHECK(said("setown", EPERM));
    CHECK(said("setown_ex", EPERM));
    CHECK(said("setsig", EPERM));
    CHECK(said("async", EPERM));
    CHECK(said("fiosetown", EPERM));
    CHECK(said("siocspgrp", EPERM));
    CHECK(said("fioasync", EPERM));
    CHECK(said("tiocspgrp", EPERM));
    CHECK(said("tiocsti", EPERM));
    CHECK(said("io_uring", ENOSYS));
    CHECK(said("perf", ENOSYS));
    {
        // The reaper's nice is untouched (the 19th field of stat after comm).
        std::ifstream f("/proc/" + std::to_string(reaper) + "/stat");
        std::string line;
        std::getline(f, line);
        const auto rp = line.rfind(')');
        std::istringstream rest(rp == std::string::npos ? std::string() : line.substr(rp + 2));
        std::string field;
        for (int i = 0; i < 16; ++i) rest >> field;
        long nice = -100;
        rest >> nice;
        CHECK(nice == 0);
    }
    CHECK(said("vm_writev0", EPERM));   // the filter's rule (without it: 0, a write the kernel let through to the check)
    CHECK(said("vm_readv0", EPERM));
    CHECK(said("vm_writev", EPERM));
    CHECK(report.find(" mem=0 ") == std::string::npos); // /proc/<reaper>/mem never opens for writing
    CHECK(::kill(reaper, 0) == 0); // the reaper lives
    // The reaper is not dumpable: its /proc/<pid>/mem is root's (under a non-root host), and the walk still finds it.
    if (::geteuid() != 0) {
        struct stat rs{};
        CHECK(::stat(("/proc/" + std::to_string(reaper) + "/mem").c_str(), &rs) == 0 && rs.st_uid != ::geteuid());
    }
    {
        const auto live = s->tree->alive();
        CHECK(std::find(live.begin(), live.end(), reaper) != live.end());
    }
    CHECK(wait_for([&] { return exists(dir + "/work/escape-20"); }));
    {
        std::ifstream env("/proc/" + std::to_string(escapee) + "/environ", std::ios::binary);
        const std::string e((std::istreambuf_iterator<char>(env)), std::istreambuf_iterator<char>());
        CHECK(e.find(kSessionMarkVar) == std::string::npos); // no mark: only the reaper holds it
    }
    CHECK(::getpgid(escapee) != ::getpgid(reaper));

    CHECK(nx->session_stop(s) == NXE_OK);
    CHECK(wait_for([&] { return ::kill(escapee, 0) != 0 && errno == ESRCH; }, 10));
    if (escapee > 1 && ::kill(escapee, 0) == 0) {
        std::fprintf(stderr, "the escapee %d survived the stop\n", static_cast<int>(escapee));
        (void)::kill(escapee, SIGKILL);
    }
    CHECK(!exists(dir));
    nx->session_destroy(s);
    nx->runtime_destroy(rt);
}
#endif

#if defined(__linux__)
// The tree cannot starve its reaper either: with RLIMIT_NOFILE at 0 the reaper could not open /proc, would find no
// child to kill when the CLI exits, and would exit, handing an escapee with no mark to init, where nothing finds it.
// The filter refuses prlimit64 on the reaper; when the CLI then dies, the reaper ends the escapee by itself.
void test_reaper_cannot_be_starved() {
    const std::string hdir = install_fakes();
    nxe_runtime* rt = make_runtime(hdir);
    load_grants(rt);
    nxe_session* s = make_session(rt, NXE_HARNESS_CLAUDE, "starvereaper");
    s->test_wrap = passthrough("starve_reaper");
    const nxe_status st = nx->session_start(s);
    CHECK(st == NXE_OK);
    if (st != NXE_OK) {
        std::fprintf(stderr, "starve_reaper start: %s\n", last_error(s).c_str());
        nx->session_destroy(s);
        nx->runtime_destroy(rt);
        return;
    }
    const std::string dir = s->dir;
    const auto read_pid = [&](const std::string& name, pid_t& out) {
        FILE* f = std::fopen((dir + "/work/" + name).c_str(), "r");
        if (!f) return false;
        long v = 0;
        const bool ok = std::fscanf(f, "%ld", &v) == 1 && v > 1;
        std::fclose(f);
        out = static_cast<pid_t>(v);
        return ok;
    };
    pid_t escapee = 0, cli = 0;
    CHECK(wait_for([&] { return read_pid("escape.pid", escapee); }));
    CHECK(wait_for([&] { return read_pid("cli.pid", cli); }));
    std::string report;
    {
        std::ifstream f(dir + "/work/starve.txt");
        std::getline(f, report);
    }
    std::printf("embed_functional: starve_reaper: %s\n", report.c_str());
    CHECK(report == "prlimit=" + std::to_string(EPERM));
    // The CLI dies (not a stop): the reaper alone must end the rest of the tree.
    if (cli > 1) (void)::kill(cli, SIGKILL);
    CHECK(wait_for([&] { return ::kill(escapee, 0) != 0 && errno == ESRCH; }, 10));
    if (escapee > 1 && ::kill(escapee, 0) == 0) {
        std::fprintf(stderr, "the escapee %d outlived its CLI\n", static_cast<int>(escapee));
        (void)::kill(escapee, SIGKILL);
    }
    (void)nx->session_stop(s);
    nx->session_destroy(s);
    nx->runtime_destroy(rt);
}
#endif

#if defined(__linux__)
// Starts a session whose fake claude runs `mode`; null if it did not start (the CHECK has failed).
nxe_session* start_mode(nxe_runtime* rt, const char* name, const char* mode) {
    nxe_session* s = make_session(rt, NXE_HARNESS_CLAUDE, name);
    s->test_wrap = passthrough(mode);
    const nxe_status st = nx->session_start(s);
    CHECK(st == NXE_OK);
    if (st != NXE_OK) {
        std::fprintf(stderr, "%s start: %s\n", mode, last_error(s).c_str());
        nx->session_destroy(s);
        return nullptr;
    }
    return s;
}

bool read_pid_file(const std::string& path, pid_t& out) {
    FILE* f = std::fopen(path.c_str(), "r");
    if (!f) return false;
    long v = 0;
    const bool ok = std::fscanf(f, "%ld", &v) == 1 && v > 1;
    std::fclose(f);
    out = static_cast<pid_t>(v);
    return ok;
}

char state_of(pid_t pid) {
    std::ifstream f("/proc/" + std::to_string(pid) + "/stat");
    std::string line;
    if (!std::getline(f, line)) return '-';
    const auto rp = line.rfind(')');
    return rp == std::string::npos || rp + 2 >= line.size() ? '?' : line[rp + 2];
}

std::string proc_line(pid_t pid, const char* file, const char* key) {
    std::ifstream f("/proc/" + std::to_string(pid) + "/" + file);
    std::string line;
    while (std::getline(f, line)) {
        if (!key || line.rfind(key, 0) == 0) return line;
    }
    return "";
}

// The tree cannot have the reaper signalled through a file's owner (SIGIO): an escapee with no group, no session and no
// mark aims F_SETOWN at the reaper with F_SETSIG SIGKILL and O_ASYNC, then writes. The reaper lives, and the stop ends
// the escapee.
void test_reaper_survives_sigio() {
    nxe_runtime* rt = make_runtime(install_fakes());
    load_grants(rt);
    nxe_session* s = start_mode(rt, "fownreaper", "fown_reaper");
    if (!s) {
        nx->runtime_destroy(rt);
        return;
    }
    const std::string dir = s->dir;
    const pid_t reaper = static_cast<pid_t>(s->proc->pid());
    pid_t escapee = 0;
    CHECK(wait_for([&] { return read_pid_file(dir + "/work/escape.pid", escapee); }));
    std::string report;
    {
        std::ifstream f(dir + "/work/fown.txt");
        std::getline(f, report);
    }
    std::printf("embed_functional: fown_reaper: %s\n", report.c_str());
    CHECK(report.rfind("setown=" + std::to_string(EPERM) + " setsig=" + std::to_string(EPERM) + " async=" +
                           std::to_string(EPERM) + " ", 0) == 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(::kill(reaper, 0) == 0 && state_of(reaper) != 'Z');
    CHECK(nx->session_stop(s) == NXE_OK);
    CHECK(wait_for([&] { return ::kill(escapee, 0) != 0 && errno == ESRCH; }, 10));
    if (escapee > 1 && ::kill(escapee, 0) == 0) (void)::kill(escapee, SIGKILL);
    nx->session_destroy(s);
    nx->runtime_destroy(rt);
}

// The reaper does not give up: a chain 1100 deep (more than the old 1000 passes), every link with no mark and the
// first in a session of its own. The CLI dies (not a stop): the reaper alone must end every link.
void test_reaper_ends_a_deep_chain() {
    nxe_runtime* rt = make_runtime(install_fakes());
    load_grants(rt);
    nxe_session* s = start_mode(rt, "chain", "chain");
    if (!s) {
        nx->runtime_destroy(rt);
        return;
    }
    const std::string dir = s->dir;
    pid_t leaf = 0, cli = 0;
    CHECK(wait_for([&] { return read_pid_file(dir + "/work/cli.pid", cli); }));
    CHECK(wait_for([&] { return read_pid_file(dir + "/work/leaf.pid", leaf); }, 60));
    std::printf("embed_functional: chain: cli %d leaf %d\n", static_cast<int>(cli), static_cast<int>(leaf));
    const auto t0 = std::chrono::steady_clock::now();
    if (cli > 1) (void)::kill(cli, SIGKILL);
    CHECK(wait_for([&] { return ::kill(leaf, 0) != 0 && errno == ESRCH; }, 30));
    std::printf("embed_functional: chain: leaf gone after %.1f s\n",
                std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    (void)nx->session_stop(s);
    nx->session_destroy(s);
    nx->runtime_destroy(rt);
}

// The reaper is the OOM killer's last pick: it is not a copy of the host's memory (the host here holds 256 MB), and
// the CLI runs at oom_score_adj 1000, which the tree cannot lower.
void test_reaper_is_small_and_oom_last() {
    std::vector<char> ballast(256u << 20);
    volatile char* touch = ballast.data(); // every page written, so it is resident in the host whatever the optimizer
    for (std::size_t i = 0; i < ballast.size(); i += 4096) touch[i] = 1;
    nxe_runtime* rt = make_runtime(install_fakes());
    load_grants(rt);
    nxe_session* s = start_mode(rt, "oom", "ok");
    if (!s) {
        nx->runtime_destroy(rt);
        return;
    }
    const pid_t reaper = static_cast<pid_t>(s->proc->pid());
    pid_t cli = 0;
    for (pid_t p : s->tree->alive()) {
        if (p != reaper) cli = p;
    }
    const auto kb = [](const std::string& line) { return std::atol(line.c_str() + line.find_first_of("0123456789")); };
    const long reaper_rss = kb(proc_line(reaper, "status", "VmRSS:"));
    const long host_rss = kb(proc_line(::getpid(), "status", "VmRSS:"));
    const long reaper_score = std::atol(proc_line(reaper, "oom_score", nullptr).c_str());
    const long cli_score = cli > 1 ? std::atol(proc_line(cli, "oom_score", nullptr).c_str()) : -1;
    const std::string cli_adj = cli > 1 ? proc_line(cli, "oom_score_adj", nullptr) : "";
    std::printf("embed_functional: oom: host rss %ld kB, reaper rss %ld kB score %ld; cli adj %s score %ld\n", host_rss,
                reaper_rss, reaper_score, cli_adj.c_str(), cli_score);
    CHECK(host_rss > 256 * 1024);
    CHECK(reaper_rss > 0 && reaper_rss < 16 * 1024);
    CHECK(cli_adj == "1000");
    // oom_score shows (1000 + badness * 1000 / pages) * 2 / 3: about 667 at adj 0, about 1333 at adj 1000.
    CHECK(cli_score - reaper_score >= 600);
    touch[0] = 0;
    (void)nx->session_stop(s);
    nx->session_destroy(s);
    nx->runtime_destroy(rt);
}
#endif

void test_c_launch_hook() {
    const std::string hdir = install_fakes();
    nxe_runtime* rt = make_runtime(hdir, c_hook, 0); // walled: no ALLOW_UNWALLED flag
    load_grants(rt);
    nxe_session* s = make_session(rt, NXE_HARNESS_CLAUDE, "chook");
    const nxe_status st = nx->session_start(s);
    CHECK(st == NXE_OK);
    if (st != NXE_OK) std::fprintf(stderr, "c hook start: %s\n", last_error(s).c_str());
    CHECK(!g_hook_argv.empty() && g_hook_argv[0] == hdir + "/claude");
    CHECK(nx->session_stop(s) == NXE_OK);
    nx->session_destroy(s);
    nx->runtime_destroy(rt);
}

void test_real_clis() {
    const char* on = std::getenv("NEXUS_EMBED_REAL_CLIS");
    const char* dir = std::getenv("NEXUS_EMBED_REAL_HARNESS_DIR");
    if (!on || std::strcmp(on, "1") != 0 || !dir) {
        std::printf("embed_functional: real CLIs not requested (NEXUS_EMBED_REAL_CLIS=1, NEXUS_EMBED_REAL_HARNESS_DIR)\n");
        return;
    }
    for (nxe_harness h : {NXE_HARNESS_CLAUDE, NXE_HARNESS_CODEX}) {
        nxe_runtime* rt = make_runtime(dir);
        load_grants(rt);
        nxe_session* s = make_session(rt, h, h == NXE_HARNESS_CLAUDE ? "real-claude" : "real-codex");
        s->test_wrap = [](const HarnessLaunchSpec& in, const nxe_launch&, HarnessLaunchSpec& out) {
            out = in;
#if defined(__APPLE__)
            // A game-only wall can deny fork: the CLI must start, report its tools and pass the check with no child
            // process at all (what proc_tree.h and nexus_host.h ask of the host's macOS wall).
            out.argv = {"/usr/bin/sandbox-exec", "-p", "(version 1)(allow default)(deny process-fork)"};
            out.argv.insert(out.argv.end(), in.argv.begin(), in.argv.end());
#endif
            return NXE_OK;
        };
        const nxe_status st = nx->session_start(s);
        std::printf("embed_functional: real %s start (fork denied on macOS): %s %s\n", harness_binary_name(h), nx->status_name(st),
                    last_error(s).c_str());
        CHECK(st == NXE_OK);
        for (const auto& e : drain_events(s)) {
            std::printf("  event %d %s: %.*s\n", e.kind, nx->status_name(e.status), static_cast<int>(e.text_len), e.text);
        }
        if (st == NXE_OK) CHECK(nx->session_stop(s) == NXE_OK);
        nx->session_destroy(s);
        nx->runtime_destroy(rt);
    }
}

} // namespace

int main() {
    char tmpl[] = "/tmp/nexus-embed-ft-XXXXXX";
    const char* root = ::mkdtemp(tmpl);
    if (!root) return 2;
    g_root = root;
    nx = nexus_get_api(NEXUS_ABI_VERSION);

    test_dlopen_table();
    test_tools_only_session_over_http();
    test_two_runtimes();
    test_load_unload_reload();
    run_cli_session(NXE_HARNESS_CLAUDE, "commander");
    run_cli_session(NXE_HARNESS_CODEX, "tactical");
    expect_refused_start(NXE_HARNESS_CLAUDE, "extra_tool", NXE_TOOLS_UNEXPECTED, "unexpected tool Bash");
    expect_refused_start(NXE_HARNESS_CLAUDE, "extra_agent", NXE_TOOLS_UNEXPECTED, "unexpected agent Explore");
    expect_refused_start(NXE_HARNESS_CLAUDE, "speak_first", NXE_TOOLS_UNEXPECTED, "answered before reporting");
    expect_refused_start(NXE_HARNESS_CLAUDE, "wrong_bearer", NXE_TOOLS_UNEXPECTED, "missing game tool");
    expect_refused_start(NXE_HARNESS_CODEX, "extra_tool", NXE_TOOLS_UNEXPECTED, "unexpected tool shell");
    test_provider_tool_ends_session();
    test_start_refusals();
    test_c_launch_hook();
    test_escapee_is_killed_and_dir_wiped();
#if defined(__linux__)
    test_reaper_cannot_be_killed();
    test_reaper_cannot_be_starved();
    test_reaper_survives_sigio();
    test_reaper_ends_a_deep_chain();
    test_reaper_is_small_and_oom_last();
#endif
    test_real_clis();

    (void)wipe_tree(g_root);
    return test_check_report("embed_functional");
}
