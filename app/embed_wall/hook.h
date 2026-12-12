// nexus embed, part B: the wall as libnexus's launch hook (app/embed/include/nexus_host.h, nxe_launch_wrap_fn).
//
// The launcher that loads libnexus creates one hook context and passes it as launch_wrap / launch_user:
//
//     embed_wall_hook_ctx *ctx = embed_wall_hook_create("/opt/stella/bin/nexus-embed-wall-exec", err, sizeof err);
//     cfg.launch_wrap = embed_wall_hook; cfg.launch_user = ctx;
//     ...
//     nx->runtime_destroy(rt); embed_wall_hook_destroy(ctx);
//
// create probes the OS wall and refuses (NULL, the reason in err) when this host cannot build all of it, so the
// launcher never starts AIs unwalled. Each call then: starts (once per harness, kept until destroy) the egress proxy
// with that harness's provider hosts; points the CLI at it (HTTPS_PROXY, with 127.0.0.1 exempt so the MCP server is
// reached directly); and returns the walled line (macOS sandbox-exec, Linux the exec helper) with the library's argv,
// env, cwd and kept descriptors. The CLI's install is harness_dir: a binary that resolves outside it is refused.
#pragma once

#include "nexus_host.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct embed_wall_hook_ctx embed_wall_hook_ctx;

embed_wall_hook_ctx *embed_wall_hook_create(const char *exec_helper_path, char *err, size_t err_cap);
void embed_wall_hook_destroy(embed_wall_hook_ctx *ctx);
nxe_status embed_wall_hook(void *user, const nxe_launch *in, nxe_launch_out *out);

/* What the hook refused last, for the launcher's log (never holds a secret). */
const char *embed_wall_hook_last_error(embed_wall_hook_ctx *ctx);

#ifdef __cplusplus
}
#endif
