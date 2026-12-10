// nexus embed, part B: the wall as libnexus's launch hook (hook.h).
#include "hook.h"

#include "egress_proxy.h"
#include "embed_wall.h"

#include <limits.h>
#include <stdlib.h>
#include <sys/stat.h>

#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

using namespace nexus::app::embed_wall;

struct embed_wall_hook_ctx {
    std::string helper;
    WallHost host;
    std::mutex mu;
    std::map<int, std::unique_ptr<EgressProxy>> proxies;  // by harness
    std::string last_error;
};

namespace {

bool to_harness(nxe_harness h, Harness& out) {
    switch (h) {
        case NXE_HARNESS_CLAUDE: out = Harness::claude; return true;
        case NXE_HARNESS_CODEX: out = Harness::codex; return true;
        case NXE_HARNESS_AGY: out = Harness::agy; return true;
        case NXE_HARNESS_NONE: break;
    }
    return false;
}

std::string real(const char* p) {
    char buf[PATH_MAX];
    if (p == nullptr || ::realpath(p, buf) == nullptr) return {};
    return buf;
}

nxe_status refuse(embed_wall_hook_ctx* ctx, const std::string& why) {
    ctx->last_error = why;
    return NXE_WALL_UNAVAILABLE;
}

}  // namespace

extern "C" embed_wall_hook_ctx* embed_wall_hook_create(const char* exec_helper_path, char* err, size_t err_cap) {
    auto ctx = std::make_unique<embed_wall_hook_ctx>();
    ctx->host = probe_wall();
    const Status st = wall_available(ctx->host);
    std::string why = st.ok ? std::string() : st.message;
    if (why.empty() && ctx->host.os == WallHost::Os::linux_os) {
        ctx->helper = real(exec_helper_path);
        struct stat sb{};
        if (ctx->helper.empty() || ::stat(ctx->helper.c_str(), &sb) != 0 || (sb.st_mode & 0111) == 0) {
            why = std::string("the wall's exec helper is missing: ") + (exec_helper_path ? exec_helper_path : "(none)");
        }
    }
    if (!why.empty()) {
        if (err != nullptr && err_cap > 0) std::snprintf(err, err_cap, "%s", why.c_str());
        return nullptr;
    }
    return ctx.release();
}

extern "C" void embed_wall_hook_destroy(embed_wall_hook_ctx* ctx) { delete ctx; }

extern "C" const char* embed_wall_hook_last_error(embed_wall_hook_ctx* ctx) {
    return ctx == nullptr ? "" : ctx->last_error.c_str();
}

extern "C" nxe_status embed_wall_hook(void* user, const nxe_launch* in, nxe_launch_out* out) {
    auto* ctx = static_cast<embed_wall_hook_ctx*>(user);
    if (ctx == nullptr || in == nullptr || out == nullptr || in->argc == 0) return NXE_BAD_ARG;
    std::lock_guard<std::mutex> lk(ctx->mu);
    Harness h;
    if (!to_harness(in->harness, h)) return refuse(ctx, "no harness to wall");

    // One proxy per harness, its provider hosts only.
    auto& proxy = ctx->proxies[static_cast<int>(h)];
    if (!proxy) {
        EgressProxy::Options po;
        po.allow = provider_hosts(h);
        const Status ps = EgressProxy::start(po, 0, proxy);
        if (!ps.ok) return refuse(ctx, ps.message);
    }

    WallConfig cfg;
    cfg.harness = h;
    cfg.binary = in->argv[0];
    cfg.install_dir = in->harness_dir ? in->harness_dir : "";
    cfg.session_dir = in->session_dir ? in->session_dir : "";
    cfg.mcp_port = in->mcp_port;
    cfg.proxy_port = proxy->port();
    cfg.netns = WallConfig::Netns::prefer;

    WrapRequest req;
    req.argv.assign(in->argv, in->argv + in->argc);
    req.cwd = in->cwd ? in->cwd : "";
    req.keep_fds.assign(in->keep_fds, in->keep_fds + in->keep_fdc);
    std::map<std::string, std::string> env;
    for (std::size_t i = 0; i < in->envc; ++i) {
        const std::string kv = in->env[i];
        const std::size_t eq = kv.find('=');
        if (eq != std::string::npos) env[kv.substr(0, eq)] = kv.substr(eq + 1);
    }
    const std::string url = "http://127.0.0.1:" + std::to_string(proxy->port());
    for (const char* k : {"HTTPS_PROXY", "https_proxy", "HTTP_PROXY", "http_proxy"}) env[k] = url;
    for (const char* k : {"NO_PROXY", "no_proxy"}) env[k] = "127.0.0.1,localhost";  // the MCP server, directly
    env.erase("ALL_PROXY");
    env.erase("all_proxy");
    if (h == Harness::claude && env.count("CLAUDE_CODE_TMPDIR") == 0) {
        // Claude keeps a per-uid directory under /tmp unless told otherwise; /tmp is outside the wall.
        const std::string tmp = cfg.session_dir + "/tmp";
        ::mkdir(tmp.c_str(), 0700);
        env["CLAUDE_CODE_TMPDIR"] = tmp;
    }
    for (const auto& kv : env) req.env.push_back(kv.first + "=" + kv.second);

    std::vector<std::string> line;
    const Status ws = wrap_argv(cfg, ctx->host, ctx->helper, req, line);
    if (!ws.ok) return refuse(ctx, ws.code + ": " + ws.message);
    for (const std::string& a : line) {
        if (out->arg(out->ctx, a.c_str()) != NXE_OK) return refuse(ctx, "the library refused an argument");
    }
    for (const auto& kv : env) {
        if (out->env(out->ctx, kv.first.c_str(), kv.second.c_str()) != NXE_OK) {
            return refuse(ctx, "the library refused an environment variable");
        }
    }
    if (in->cwd != nullptr && out->cwd(out->ctx, in->cwd) != NXE_OK) return refuse(ctx, "the library refused the cwd");
    ctx->last_error.clear();
    return NXE_OK;
}
