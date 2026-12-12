// End to end through the seam: part A's libnexus (app/embed), with this wall as its launch hook (hook.h), runs part
// A's fake harness (app/embed/tests/fake_harness.cpp, copied into a real harness_dir as claude and codex) inside the
// real OS wall. The fake speaks the native protocol, reads its token (claude: the descriptor, through the exec helper
// on Linux; codex: auth.json in the session), passes the start-up tool check, and calls the game's tools over HTTP on
// the MCP port, which the wall must let through; a decision reaches the outbox. Then the session stops, its directory
// must be gone, and the leak scan finds no form of either token in the log lines or the state directory.
#include "check.h"
#include "support.h"

#include "hook.h"
#include "leak_scan.h"

#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <filesystem>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

using namespace embed_test;
namespace leak = nexus::app::embed_wall::leak;

namespace {

const nexus_api* nx = nullptr;
std::vector<std::string> g_log;
std::string g_last_wrapped;

const char kClaudeToken[] = "tok-claude-e2e-0123456789abcdef-WALLSECRET";
const char kCodexAuth[] = R"({"OPENAI_API_KEY":null,"tokens":{"access_token":"tok-codex-e2e-WALLSECRET-0123456789"}})";

void log_fn(void*, nxe_log_level, const char* utf8, std::size_t len) { g_log.emplace_back(utf8, len); }

nxe_status get_unit(void*, const char*, std::size_t, nxe_reply* reply) {
    const char out[] = "{\"id\":1,\"hp\":40}";
    reply->write(reply->ctx, out, sizeof(out) - 1);
    return NXE_OK;
}

nxe_status move_unit(void*, const char* args, std::size_t len, nxe_decision* out, nxe_reply*) {
    const std::string a(args, len);
    out->kind = 3;
    out->actor = a.find("\"unit\":5") != std::string::npos ? 5u : 0u;
    out->args[0] = a.find("\"zone\":9") != std::string::npos ? 9 : 0;
    return NXE_OK;
}

const nxe_tool_def kTools[2] = {
    {"get_unit", "A unit by id", R"({"type":"object","properties":{"id":{"type":"integer"}}})", NXE_TOOL_OBSERVE,
     get_unit, nullptr, nullptr},
    {"move_unit", "Order a unit to a zone",
     R"({"type":"object","properties":{"unit":{"type":"integer"},"zone":{"type":"integer"}}})", NXE_TOOL_DECIDE,
     nullptr, move_unit, nullptr},
};

// The launcher's hook: the wall, with the fake's mode added to the environment first (as part A's tests do).
struct TestCtx {
    embed_wall_hook_ctx* wall;
};

struct Capture {
    nxe_launch_out* real;
    std::string line;
};

nxe_status cap_arg(void* c, const char* a) {
    auto* cap = static_cast<Capture*>(c);
    cap->line += std::string(a).substr(0, 60) + " ";
    return cap->real->arg(cap->real->ctx, a);
}
nxe_status cap_env(void* c, const char* k, const char* v) {
    auto* cap = static_cast<Capture*>(c);
    return cap->real->env(cap->real->ctx, k, v);
}
nxe_status cap_cwd(void* c, const char* d) {
    auto* cap = static_cast<Capture*>(c);
    return cap->real->cwd(cap->real->ctx, d);
}

nxe_status test_hook(void* user, const nxe_launch* in, nxe_launch_out* out) {
    auto* t = static_cast<TestCtx*>(user);
    std::vector<const char*> env(in->env, in->env + in->envc);
    env.push_back("FAKE_MODE=ok");
    env.push_back("FAKE_DECIDE=move_unit");
    env.push_back("FAKE_DECIDE_ARGS={\"unit\":5,\"zone\":9}");
    nxe_launch copy = *in;
    copy.env = env.data();
    copy.envc = env.size();
    Capture cap{out, {}};
    nxe_launch_out wrapped{&cap, cap_arg, cap_env, cap_cwd};
    const nxe_status st = embed_wall_hook(t->wall, &copy, &wrapped);
    g_last_wrapped = cap.line;
    if (st != NXE_OK) std::fprintf(stderr, "hook refused: %s\n", embed_wall_hook_last_error(t->wall));
    return st;
}

template <typename F>
bool wait_for(F pred, int seconds) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (std::chrono::steady_clock::now() < end) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return pred();
}

std::string session_error(nxe_session* s) {
    char* e = nx->session_last_error(s);
    std::string r = e ? e : "";
    if (e) nx->string_free(e);
    return r;
}

void run(const std::string& root, const std::string& hdir, const std::string& helper, nxe_harness h, const char* name) {
    char err[512] = {};
    TestCtx t{embed_wall_hook_create(helper.c_str(), err, sizeof(err))};
    CHECK_DETAIL(t.wall != nullptr, err);
    if (t.wall == nullptr) return;
    const std::string state = root + "/state-" + name;
    ::mkdir(state.c_str(), 0700);
    nxe_runtime_config cfg{};
    cfg.abi_version = NEXUS_ABI_VERSION;
    cfg.role = NXE_ROLE_SERVER;
    cfg.state_dir = state.c_str();
    cfg.harness_dir = hdir.c_str();
    cfg.log = log_fn;
    cfg.launch_wrap = test_hook;
    cfg.launch_user = &t;
    cfg.flags = 0;  // walled: no unwalled fallback
    nxe_runtime* rt = nullptr;
    CHECK(nx->runtime_create(&cfg, &rt) == NXE_OK);
    nxe_grant g{};
    g.abi_version = NEXUS_ABI_VERSION;
    g.harness = h;
    g.account = "commander";
    g.subject = "ai@example.com";
    const char* secret = h == NXE_HARNESS_CLAUDE ? kClaudeToken : kCodexAuth;
    g.secret = reinterpret_cast<const std::uint8_t*>(secret);
    g.secret_len = std::strlen(secret);
    CHECK(nx->signin_load(rt, &g) == NXE_OK);
    nxe_session_config sc{};
    sc.abi_version = NEXUS_ABI_VERSION;
    sc.name = name;
    sc.harness = h;
    sc.account = "commander";
    sc.system_prompt = "You command the fleet.";
    sc.opening_prompt = "Begin.";
    sc.outbox_capacity = 8;
    sc.start_timeout_ms = 30000;
    nxe_session* s = nullptr;
    CHECK(nx->session_create(rt, &sc, kTools, 2, &s) == NXE_OK);
    const nxe_status st = nx->session_start(s);
    std::printf("%s: wrapped line: %s\n", name, g_last_wrapped.c_str());
    CHECK_DETAIL(st == NXE_OK, std::string(name) + " start: " + nx->status_name(st) + " " + session_error(s));
    if (st == NXE_OK) {
        CHECK(nx->session_send(s, "Move again.", 11) == NXE_OK);
        nxe_decision out[8];
        std::uint32_t got = 0, n = 0;
        CHECK_DETAIL(wait_for([&] {
                         if (nx->session_poll_decisions(s, out + got, 8 - got, &n) == NXE_OK) got += n;
                         return got >= 2;
                     }, 60),
                     std::string(name) + ": decisions through the wall: " + std::to_string(got));
        if (got > 0) CHECK(out[0].kind == 3 && out[0].actor == 5 && out[0].args[0] == 9);
        CHECK(nx->session_stop(s) == NXE_OK);
    }
    nx->session_destroy(s);
    nx->runtime_destroy(rt);
    embed_wall_hook_destroy(t.wall);

    // The leak scan: every form of the token, in the log and anywhere left under the state directory.
    std::vector<leak::Form> forms = leak::forms_of(kClaudeToken);
    for (auto& f : leak::forms_of("tok-codex-e2e-WALLSECRET-0123456789")) forms.push_back(f);
    std::string log;
    for (const auto& l : g_log) log += l + "\n";
    for (const auto& f : leak::scan_text(log, forms, "log")) CHECK_DETAIL(false, "token form " + f.form + " in " + f.where);
    for (const auto& f : leak::scan_paths({state}, forms)) CHECK_DETAIL(false, "token form " + f.form + " in " + f.where);
    // Every session directory is wiped at stop.
    std::size_t left = 0;
    std::error_code ec;
    for (auto it = std::filesystem::directory_iterator(state + "/sessions", ec);
         !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
        ++left;
    }
    CHECK_DETAIL(left == 0, std::to_string(left) + " session directories left");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: embed_wall_hook_e2e <fake_harness> <nexus-embed-wall-exec>\n");
        return 2;
    }
    nx = nexus_get_api(NEXUS_ABI_VERSION);
    if (nx == nullptr) return 2;
    const std::string root = make_root("hook");
    // A real harness_dir: the fake copied in as each CLI (the wall's install; a symlink out of it is refused).
    const std::string hdir = root + "/harness";
    ::mkdir(hdir.c_str(), 0755);
    CHECK(copy_file(argv[1], hdir + "/claude", 0755));
    CHECK(copy_file(argv[1], hdir + "/codex", 0755));
    char helper[4096];
    if (::realpath(argv[2], helper) == nullptr) return 2;
    run(root, hdir, helper, NXE_HARNESS_CLAUDE, "claude");
    run(root, hdir, helper, NXE_HARNESS_CODEX, "codex");
    for (const auto& l : g_log) {
        if (l.find("WALL") != std::string::npos || l.find("wall") != std::string::npos) std::printf("log: %s\n", l.c_str());
    }
    remove_tree(root);
    return wall_check::finish("embed_wall_hook_e2e");
}
