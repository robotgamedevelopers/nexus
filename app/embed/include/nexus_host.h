/* nexus_host.h: the C ABI of libnexus (libnexus.so, libnexus.dylib, nexus.dll), the embeddable AI library.
 *
 * Hosts. Any program that runs game AIs: a game's launcher, an editor, an admin tool. The library makes no
 * assumption about which; it never links into game DLLs, and sim code includes nothing of ours. The sim's own
 * interface belongs to the game. The host is the bridge: it answers the AI's observe tools from state it has received,
 * and it takes the AI's decisions from the outbox and hands them on to the game however it likes.
 *
 * Two ways in, the same table either way:
 *
 *   Loaded at run time (dlopen / LoadLibrary). Resolve exactly two symbols, then call only through the table:
 *
 *     nexus_abi_version_fn ver = (nexus_abi_version_fn)dlsym(lib, "nexus_abi_version");
 *     nexus_get_api_fn get = (nexus_get_api_fn)dlsym(lib, "nexus_get_api");
 *     if (!ver || !get || ver() != NEXUS_ABI_VERSION) refuse;
 *     const nexus_api *nx = get(NEXUS_ABI_VERSION);   (NULL when this library does not speak that version)
 *
 *   Linked statically (CMake target nexus::static, the library nexus_static). Call nexus_get_api directly:
 *
 *     const nexus_api *nx = nexus_get_api(NEXUS_ABI_VERSION);
 *
 *     The host links a C++17 runtime and threads (CMake carries both, and app/drivers and app/store, which a host
 *     that links those itself then has once). Linking the shared library (nexus::shared) and calling nexus_get_api
 *     also works, with no dlopen.
 *
 * Shared build: every symbol but those two is hidden. No C++ type crosses the boundary. What the library allocates it
 * frees: objects through their destroy calls, strings through nx->string_free. Records the host passes in (configs,
 * tool definitions, grants) are copied before the call returns; the host may free or wipe them at once.
 *
 * State. The library has no global state: the table is constant, and everything else lives in a runtime. A process
 * may create several runtimes (each with its own state_dir), at once or in turn; they share nothing. Load, unload
 * and reload: destroy every runtime before dlclose / FreeLibrary (runtime_destroy stops its sessions, joins every
 * library thread and kills every process they started), and nothing of the library runs after that. Loading it again
 * starts from nothing.
 *
 * Order. runtime_create, signin_load, session_create, session_start; then, from the host's own loop:
 * session_note_frame, session_poll_decisions, session_poll_event, session_send. session_stop ends the CLI and every
 * process it started and wipes its private directory; session_destroy frees it.
 *
 * Threads. Each started session runs library threads: one serves the session's MCP server (the host's tool callbacks
 * run there, one call at a time per session), one drives the harness CLI's pipes. Callbacks must read state the host
 * has published and never block on the host's own loop. Every other call may come from any one host thread at a time
 * per runtime; separate runtimes may be driven from separate threads. session_poll_decisions and session_poll_event
 * never block on the library's threads for longer than a copy, and allocate nothing.
 *
 * Guards. A harness runs in game-only mode: built-in tools off by flags, only the game's MCP server configured, and
 * a start-up check that refuses the session (NXE_TOOLS_UNEXPECTED) when the harness reports any tool, plugin, skill
 * or subagent beyond the game's tools. What each harness lets the check see differs:
 *   claude  reports its whole toolbox (tools, MCP servers, plugins, skills, slash commands, agents): checked whole.
 *   codex   reports its MCP servers' tools and its skills, but has NO list of its built-in tools to check. For codex,
 *           that no built-in tool (shell, patch, browser, ...) is reachable rests on the disabled features and, above
 *           all, on the OS wall the launch hook applies: the wall alone holds that guarantee.
 *   agy     reports no toolbox the library has seen on a live run, so an agy session always refuses to start until
 *           that report is verified.
 * At stop every process the session started is killed, including one that left the CLI's process group (Linux: a
 * subreaper; macOS: a process-tree walk plus an environment mark, which can miss a process that double-forks between
 * two walks and re-execs with its environment wiped, unless the hook's wall denies process-fork), and the private
 * directory is walked until gone.
 * The MCP server listens on 127.0.0.1 only, on an ephemeral port, and refuses any request without the
 * session's random bearer, with a Host other than its own address, or with an Origin header. The provider token goes
 * to claude on a file descriptor, and to codex and agy as a 0600 file in the session's private 0700 directory, wiped
 * at stop: never in argv, the environment or a log. The OS wall and egress proxy are applied through the launch hook
 * (nxe_launch_wrap_fn below).
 *
 * What the host must be, for the guards above to hold (src/proc_tree.h has the threat model):
 *   - Not root, and with no capabilities: the CLI's tree inherits the host's uid, and a tree holding CAP_SYS_PTRACE,
 *     CAP_KILL, CAP_SYS_NICE or CAP_SYS_RESOURCE gets past the kernel checks this library relies on.
 *   - Its memory closed to its descendants (Linux): Yama ptrace_scope 1 or more, or the host non-dumpable
 *     (prctl(PR_SET_DUMPABLE, 0)). The tree cannot call process_vm_readv/writev or ptrace at all, but /proc/<host>/mem
 *     is a path, which only the kernel's ptrace check or the wall (part B) can refuse.
 *   - Linux: memfds executable (vm.memfd_noexec 0 or 1): the reaper runs from one; with 2, no session starts.
 *   - Not a cgroup the tree may write: under a user-delegated cgroup the tree could move or freeze the reaper unless
 *     the wall keeps /sys/fs/cgroup read only (part B).
 */
#ifndef NEXUS_HOST_H
#define NEXUS_HOST_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
#if defined(NEXUS_HOST_BUILD)
#define NEXUS_EXPORT __declspec(dllexport)
#else
#define NEXUS_EXPORT __declspec(dllimport)
#endif
#else
#define NEXUS_EXPORT __attribute__((visibility("default")))
#endif

#define NEXUS_ABI_VERSION 1u

typedef struct nxe_runtime nxe_runtime;
typedef struct nxe_session nxe_session;

typedef enum nxe_status {
    NXE_OK = 0,
    NXE_BAD_ARG = 1,          /* a malformed argument; the error text says which */
    NXE_NO_MEMORY = 2,
    NXE_STATE = 3,            /* not allowed in this state (start twice, poll before create, ...) */
    NXE_SIGNED_OUT = 4,       /* no grant loaded for the session's harness and account */
    NXE_GRANT_INVALID = 5,
    NXE_HARNESS_MISSING = 6,  /* the pinned CLI is not at harness_dir/<name> */
    NXE_WALL_UNAVAILABLE = 7, /* no launch hook and unwalled runs not allowed, or the hook refused */
    NXE_TOOLS_UNEXPECTED = 8, /* the harness reported a tool beyond the game's, or reported none */
    NXE_SPAWN = 9,
    NXE_TIMED_OUT = 10,       /* a start-up wait passed its limit; the limit is named in the error text */
    NXE_TOOL_ERROR = 11,      /* a tool callback's refusal: its reply text goes to the AI as an error */
    NXE_FULL = 12,            /* the outbox is full: the decision was not queued */
    NXE_EMPTY = 13,           /* nothing to poll */
    NXE_CLOSED = 14,          /* the session stopped and everything queued was polled */
    NXE_VERSION = 15,         /* abi_version in a struct is not NEXUS_ABI_VERSION */
    NXE_IO = 16               /* a socket, pipe or file failed; the error text names it and its errno */
} nxe_status;

/* ---- log ---- */
typedef enum nxe_log_level { NXE_LOG_DEBUG = 0, NXE_LOG_INFO = 1, NXE_LOG_WARN = 2, NXE_LOG_ERROR = 3 } nxe_log_level;
/* Lines are redacted (no token or bearer bytes) before the call. Called from any library thread. */
typedef void (*nxe_log_fn)(void *user, nxe_log_level level, const char *utf8, size_t len);

/* ---- harnesses ---- */
typedef enum nxe_harness {
    NXE_HARNESS_NONE = 0,     /* tools only: the MCP server and outbox, no CLI (tests, diagnostics) */
    NXE_HARNESS_CLAUDE = 1,   /* harness_dir/claude */
    NXE_HARNESS_CODEX = 2,    /* harness_dir/codex */
    NXE_HARNESS_AGY = 3       /* harness_dir/agy */
} nxe_harness;

/* ---- the launch hook: where the OS wall and egress proxy are applied ----
 *
 * The library builds the game-only launch (argv, a scrubbed environment, cwd) and hands it to the hook before every
 * spawn. The hook returns the spawn to run instead by calling out->arg (each argv element, in order), out->env (each
 * variable) and out->cwd. A typical hook writes [sandbox-exec, -p, <profile>, <in->argv...>] or
 * [nova-sandbox, --write, <session_dir>, ..., --, <in->argv...>], keeps in->env, and adds HTTPS_PROXY for its proxy.
 *
 *   in->session_dir  the only directory the child may write (and read)
 *   in->harness_dir  the pinned install, read only
 *   in->mcp_port     the one loopback TCP port the child must reach (127.0.0.1)
 *   in->keep_fds     descriptors the child must inherit at the same numbers (claude's token descriptor)
 *
 * On macOS the wall should also deny process-fork to claude and codex: both start and pass the game-only check with it
 * denied, and without it a process that double-forks out of the tree and wipes its environment can outlive the stop
 * (the library has no subreaper there). The library does not deny it itself.
 *
 * Returning anything but NXE_OK refuses the start (reported as NXE_WALL_UNAVAILABLE with the hook's status in the
 * error text). The library then checks the wrapped spawn: argv[0] absolute, no loaded token or bearer bytes in any
 * argv or environment string, no API-key variable. The hook runs on the host thread that called session_start. */
typedef struct nxe_launch {
    nxe_harness harness;
    const char *const *argv;  size_t argc;
    const char *const *env;   size_t envc;   /* "NAME=value" */
    const char *cwd;
    const char *session_dir;
    const char *harness_dir;
    uint16_t mcp_port;
    const int *keep_fds;      size_t keep_fdc;
} nxe_launch;

typedef struct nxe_launch_out {
    void *ctx;
    nxe_status (*arg)(void *ctx, const char *utf8);
    nxe_status (*env)(void *ctx, const char *name, const char *value);
    nxe_status (*cwd)(void *ctx, const char *utf8);
} nxe_launch_out;

typedef nxe_status (*nxe_launch_wrap_fn)(void *user, const nxe_launch *in, nxe_launch_out *out);

/* ---- runtime ---- */
typedef enum nxe_role { NXE_ROLE_SERVER = 1, NXE_ROLE_CLIENT = 2 } nxe_role;

#define NXE_RUNTIME_ALLOW_UNWALLED 1u /* development and tests only: spawn with no launch hook, logging a warning */

typedef struct nxe_runtime_config {
    uint32_t abi_version;          /* NEXUS_ABI_VERSION */
    nxe_role role;
    const char *state_dir;         /* absolute, private (0700); outside every save, recording and snapshot path */
    const char *harness_dir;       /* absolute; the pinned CLIs: claude, codex, agy */
    nxe_log_fn log; void *log_user;
    nxe_launch_wrap_fn launch_wrap; void *launch_user;
    uint32_t flags;                /* NXE_RUNTIME_* */
} nxe_runtime_config;

/* ---- sign-in: the host hands in what its sign-in channel delivered; the library runs no interactive flow ---- */
typedef struct nxe_grant {
    uint32_t abi_version;
    nxe_harness harness;
    const char *account;           /* 1..64 of [A-Za-z0-9._-] */
    const char *subject;           /* non-secret, e.g. the email; may be NULL */
    const uint8_t *secret;         /* claude: the OAuth access token; codex: auth.json; agy: antigravity-oauth-token */
    size_t secret_len;
    int64_t access_expires_unix;   /* 0 if unknown */
} nxe_grant;

typedef struct nxe_grant_info {    /* non-secret facts only */
    nxe_harness harness;
    char account[65];
    char subject[129];
    int64_t access_expires_unix;
    uint32_t loaded;               /* 1 if a grant is held */
} nxe_grant_info;

/* ---- tools the host registers; the library serves them to the CLI over MCP ----
 *
 * A reply is written through reply->write (any number of times; the library keeps the bytes). For an observe tool
 * the reply is the tool's text result (JSON by convention). For a decide tool, NXE_OK queues *out in the outbox (the
 * library sets seq and observed_frame) and the reply, if any, is added to the AI's receipt; NXE_TOOL_ERROR rejects the
 * call and the reply is the reason the AI is shown. Any other status is reported to the AI as an internal error. */
typedef struct nxe_reply {
    void *ctx;
    void (*write)(void *ctx, const char *utf8, size_t len);
} nxe_reply;

#define NXE_DECISION_ARGS 8u
#define NXE_DECISION_TAG 32u

typedef struct nxe_decision {
    uint64_t seq;                  /* strictly increasing per session, from 1, set by the library */
    int64_t observed_frame;        /* the last frame the host noted before the call, set by the library */
    uint32_t kind, actor;          /* game-defined */
    int64_t args[NXE_DECISION_ARGS];
    char tag[NXE_DECISION_TAG];
} nxe_decision;

typedef nxe_status (*nxe_observe_fn)(void *user, const char *args_json, size_t args_len, nxe_reply *reply);
typedef nxe_status (*nxe_decide_fn)(void *user, const char *args_json, size_t args_len, nxe_decision *out,
                                    nxe_reply *reply);

typedef enum nxe_tool_kind { NXE_TOOL_OBSERVE = 1, NXE_TOOL_DECIDE = 2 } nxe_tool_kind;

typedef struct nxe_tool_def {
    const char *name;              /* 1..64 of [A-Za-z0-9_-], unique per session */
    const char *description;
    const char *input_schema;      /* a JSON Schema object with "type":"object" */
    nxe_tool_kind kind;
    nxe_observe_fn observe;        /* kind OBSERVE */
    nxe_decide_fn decide;          /* kind DECIDE */
    void *user;
} nxe_tool_def;

/* ---- sessions ---- */
typedef struct nxe_session_config {
    uint32_t abi_version;
    const char *name;              /* "commander", "tactical", "buddy": 1..64 of [A-Za-z0-9._-] */
    nxe_harness harness;
    const char *account;           /* the grant to use; ignored for NXE_HARNESS_NONE */
    const char *model, *effort;    /* passed to the CLI as-is; may be NULL */
    const char *system_prompt;     /* appended to the harness's own; may be NULL */
    const char *opening_prompt;    /* the first turn; required for a CLI (claude reports its tools only then) */
    uint32_t outbox_capacity;      /* a power of two, 1..65536; 0 means 256 */
    uint32_t start_timeout_ms;     /* how long session_start waits for the harness's tool report; 0 means 60000 */
} nxe_session_config;

typedef enum nxe_event_kind {
    NXE_EV_TEXT = 1,               /* the AI's text, redacted */
    NXE_EV_TOOL_CALL = 2,          /* text: the tool's name */
    NXE_EV_TURN_END = 3,
    NXE_EV_ERROR = 4,              /* text: the cause */
    NXE_EV_USAGE = 5,
    NXE_EV_SIGN_IN_NEEDED = 6,
    NXE_EV_REFUSED_CALL = 7,       /* an MCP request was refused (no bearer, bad Host, unknown tool); text says why */
    NXE_EV_EXITED = 8              /* the CLI ended; status says how */
} nxe_event_kind;

#define NXE_EVENT_TEXT 1024u

typedef struct nxe_event {
    nxe_event_kind kind;
    nxe_status status;
    uint64_t in_tok, out_tok;
    uint32_t text_len;
    char text[NXE_EVENT_TEXT];     /* UTF-8, NUL-terminated, cut at a character boundary */
} nxe_event;

/* ---- the table ---- */
typedef struct nexus_api {
    uint32_t abi_version;
    uint32_t struct_size;          /* sizeof(nexus_api) as built; later versions only append */

    const char *(*status_name)(nxe_status s);           /* static text; never freed */
    void (*string_free)(char *s);                       /* frees every string the library returns */

    nxe_status (*runtime_create)(const nxe_runtime_config *cfg, nxe_runtime **out);
    void (*runtime_destroy)(nxe_runtime *rt);           /* stops and destroys every session first */
    char *(*runtime_last_error)(nxe_runtime *rt);       /* the cause of the last failed runtime call, or NULL */

    nxe_status (*signin_load)(nxe_runtime *rt, const nxe_grant *grant);    /* copies the secret into wiped memory */
    nxe_status (*signin_status)(nxe_runtime *rt, nxe_harness h, const char *account, nxe_grant_info *out);
    nxe_status (*signin_forget)(nxe_runtime *rt, nxe_harness h, const char *account);  /* wipes the copy */

    nxe_status (*session_create)(nxe_runtime *rt, const nxe_session_config *cfg, const nxe_tool_def *tools,
                                 size_t tool_count, nxe_session **out);
    nxe_status (*session_start)(nxe_session *s);       /* MCP server, then the walled CLI and its tool check */
    nxe_status (*session_stop)(nxe_session *s);        /* ends the CLI tree; wipes its directory; closes the outbox */
    void (*session_destroy)(nxe_session *s);
    char *(*session_last_error)(nxe_session *s);

    nxe_status (*session_note_frame)(nxe_session *s, int64_t frame);       /* non-decreasing, else NXE_BAD_ARG */
    nxe_status (*session_send)(nxe_session *s, const char *utf8, size_t len); /* a brief or player line: a turn */
    nxe_status (*session_poll_decisions)(nxe_session *s, nxe_decision *out, uint32_t cap, uint32_t *count);
    nxe_status (*session_poll_event)(nxe_session *s, nxe_event *out);

    /* Runs one tool as the CLI would, through the session's own MCP request path (bearer and all), with no socket:
     * the host's self-test and diagnostics. *result_json is the JSON-RPC result or error; free it. */
    nxe_status (*session_call_tool)(nxe_session *s, const char *name, const char *args_json, char **result_json);
} nexus_api;

typedef uint32_t (*nexus_abi_version_fn)(void);
typedef const nexus_api *(*nexus_get_api_fn)(uint32_t abi_version);

NEXUS_EXPORT uint32_t nexus_abi_version(void);
NEXUS_EXPORT const nexus_api *nexus_get_api(uint32_t abi_version);

#ifdef __cplusplus
}
#endif

#endif /* NEXUS_HOST_H */
