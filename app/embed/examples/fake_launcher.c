/* fake_launcher: the smallest launcher that runs a game AI through libnexus.
 *
 * It plays both halves a real launcher bridges:
 *   - the game DLL (faked here as an in-memory world): it steps frames, emits world notifications, and takes
 *     frame-stamped commands queued into it;
 *   - the launcher: it loads libnexus with dlopen, resolves the function table, registers the AI's tools, answers the
 *     observe tools from the notifications it has received (its own published snapshot, never the game's state),
 *     polls the AI's decisions from the outbox, and queues them into the game DLL itself.
 *
 * It builds two ways (nexus_host.h, "Two ways in"): nexus_fake_launcher loads libnexus with dlopen;
 * nexus_fake_launcher_static links nexus::static and takes no --lib.
 *
 *   fake_launcher --lib PATH --self-test
 *       a tools-only session (no CLI): calls the tools as the AI would, through the library's own MCP request path,
 *       and checks the decision reached the world. Exits 0 when it did.
 *   fake_launcher --lib PATH --harness claude|codex --harness-dir DIR --token-file FILE [--unwalled] [--frames N]
 *       a real AI. The token file stands in for the sign-in channel (development only). Without a wall hook the
 *       library refuses to spawn unless --unwalled is given.
 *
 * In a real game the tool data comes from the game's own state and assets (Assets.bin, Config.bin), never from
 * config files. */
#include "nexus_host.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h> /* mkdtemp on macOS */

/* ---- the fake game DLL ---- */

#define ZONES 4
#define UNITS 3
#define MAX_COMMANDS 64

typedef struct { int id; int zone; int hp; } unit;
typedef struct { int64_t due_frame; int unit; int zone; } command;
typedef struct { int kind; int unit; int zone; int64_t frame; } notification; /* kind 1: unit arrived */

typedef struct {
    int64_t frame;
    unit units[UNITS];
    command queued[MAX_COMMANDS];
    int nqueued;
} game_dll;

static const char *const zone_names[ZONES] = {"Harbor", "Ridge", "Delta", "Spire"};

static void game_init(game_dll *g) {
    memset(g, 0, sizeof *g);
    for (int i = 0; i < UNITS; ++i) {
        g->units[i].id = i + 1;
        g->units[i].zone = i % ZONES;
        g->units[i].hp = 40 + 10 * i;
    }
}

/* The sim's input: a frame-stamped command. Refused when the queue is full or the unit or zone does not exist. */
static int game_queue_command(game_dll *g, int64_t due_frame, int unit_id, int zone) {
    if (g->nqueued >= MAX_COMMANDS || unit_id < 1 || unit_id > UNITS || zone < 0 || zone >= ZONES) return 0;
    g->queued[g->nqueued].due_frame = due_frame;
    g->queued[g->nqueued].unit = unit_id;
    g->queued[g->nqueued].zone = zone;
    g->nqueued++;
    return 1;
}

/* Steps one frame; returns the notifications it emitted. */
static int game_step(game_dll *g, notification *out, int cap) {
    int n = 0;
    g->frame++;
    for (int i = 0; i < g->nqueued;) {
        if (g->queued[i].due_frame <= g->frame) {
            unit *u = &g->units[g->queued[i].unit - 1];
            u->zone = g->queued[i].zone;
            if (n < cap) {
                out[n].kind = 1;
                out[n].unit = u->id;
                out[n].zone = u->zone;
                out[n].frame = g->frame;
                n++;
            }
            g->queued[i] = g->queued[--g->nqueued];
        } else {
            ++i;
        }
    }
    return n;
}

/* ---- the launcher's own view, built only from notifications ---- */

typedef struct {
    pthread_mutex_t mu;
    int64_t frame;
    unit units[UNITS];
} snapshot;

static snapshot view;

static void view_apply(const notification *n, int count, int64_t frame) {
    pthread_mutex_lock(&view.mu);
    for (int i = 0; i < count; ++i) {
        if (n[i].kind == 1) view.units[n[i].unit - 1].zone = n[i].zone;
    }
    view.frame = frame;
    pthread_mutex_unlock(&view.mu);
}

/* A tiny reader of {"name": <integer>} for the example's arguments; a real launcher uses its JSON library. */
static int json_int(const char *json, size_t len, const char *name, long *out) {
    char key[64];
    snprintf(key, sizeof key, "\"%s\"", name);
    const char *p = json;
    const char *end = json + len;
    size_t klen = strlen(key);
    for (; p + klen <= end; ++p) {
        if (memcmp(p, key, klen) == 0) {
            p += klen;
            while (p < end && (*p == ' ' || *p == ':')) ++p;
            char *e = NULL;
            *out = strtol(p, &e, 10);
            return e != p;
        }
    }
    return 0;
}

static void reply_str(nxe_reply *r, const char *s) { r->write(r->ctx, s, strlen(s)); }

/* ---- the tools ---- */

static nxe_status tool_list_zones(void *user, const char *args, size_t len, nxe_reply *reply) {
    (void)user; (void)args; (void)len;
    char buf[512];
    size_t off = (size_t)snprintf(buf, sizeof buf, "{\"zones\":[");
    for (int i = 0; i < ZONES; ++i) {
        off += (size_t)snprintf(buf + off, sizeof buf - off, "%s{\"id\":%d,\"name\":\"%s\"}", i ? "," : "", i,
                                zone_names[i]);
    }
    snprintf(buf + off, sizeof buf - off, "]}");
    reply_str(reply, buf);
    return NXE_OK;
}

static nxe_status tool_get_unit(void *user, const char *args, size_t len, nxe_reply *reply) {
    (void)user;
    long id = 0;
    if (!json_int(args, len, "id", &id) || id < 1 || id > UNITS) {
        reply_str(reply, "no unit with that id (ids are 1..3)");
        return NXE_TOOL_ERROR;
    }
    char buf[160];
    pthread_mutex_lock(&view.mu);
    const unit u = view.units[id - 1];
    const long long frame = (long long)view.frame;
    pthread_mutex_unlock(&view.mu);
    snprintf(buf, sizeof buf, "{\"id\":%d,\"zone\":%d,\"hp\":%d,\"as_of_frame\":%lld}", u.id, u.zone, u.hp, frame);
    reply_str(reply, buf);
    return NXE_OK;
}

#define DECISION_MOVE 1u

static nxe_status tool_move_unit(void *user, const char *args, size_t len, nxe_decision *out, nxe_reply *reply) {
    (void)user;
    long unit_id = 0, zone = 0;
    if (!json_int(args, len, "unit", &unit_id) || !json_int(args, len, "zone", &zone) || unit_id < 1 ||
        unit_id > UNITS || zone < 0 || zone >= ZONES) {
        reply_str(reply, "move_unit needs unit (1..3) and zone (0..3)");
        return NXE_TOOL_ERROR;
    }
    out->kind = DECISION_MOVE;
    out->actor = (uint32_t)unit_id;
    out->args[0] = zone;
    strncpy(out->tag, "move", sizeof out->tag - 1);
    reply_str(reply, "the order is queued; the game applies it on a later frame");
    return NXE_OK;
}

static const nxe_tool_def tools[] = {
    {"list_zones", "Lists the map's zones.", "{\"type\":\"object\",\"properties\":{}}", NXE_TOOL_OBSERVE,
     tool_list_zones, NULL, NULL},
    {"get_unit", "Reads one of your units by id (1..3).",
     "{\"type\":\"object\",\"properties\":{\"id\":{\"type\":\"integer\"}},\"required\":[\"id\"]}", NXE_TOOL_OBSERVE,
     tool_get_unit, NULL, NULL},
    {"move_unit", "Orders a unit to a zone.",
     "{\"type\":\"object\",\"properties\":{\"unit\":{\"type\":\"integer\"},\"zone\":{\"type\":\"integer\"}},"
     "\"required\":[\"unit\",\"zone\"]}",
     NXE_TOOL_DECIDE, NULL, tool_move_unit, NULL},
};

static void log_line(void *user, nxe_log_level level, const char *utf8, size_t len) {
    (void)user;
    fprintf(stderr, "[nexus %d] %.*s\n", (int)level, (int)len, utf8);
}

/* The two ways in (nexus_host.h): built with NEXUS_EXAMPLE_STATIC this example links nexus::static and calls
 * nexus_get_api directly; otherwise it loads the shared library by path and resolves the table through dlsym. */
static const nexus_api *load(const char *path, void **lib_out) {
#if defined(NEXUS_EXAMPLE_STATIC)
    (void)path;
    *lib_out = NULL;
    if (nexus_abi_version() != NEXUS_ABI_VERSION) return NULL;
    return nexus_get_api(NEXUS_ABI_VERSION);
#else
    void *lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        fprintf(stderr, "cannot load %s: %s\n", path, dlerror());
        return NULL;
    }
    nexus_abi_version_fn ver;
    nexus_get_api_fn get;
    *(void **)&ver = dlsym(lib, "nexus_abi_version");
    *(void **)&get = dlsym(lib, "nexus_get_api");
    if (!ver || !get || ver() != NEXUS_ABI_VERSION) {
        fprintf(stderr, "%s does not speak ABI %u\n", path, NEXUS_ABI_VERSION);
        dlclose(lib);
        return NULL;
    }
    const nexus_api *api = get(NEXUS_ABI_VERSION);
    if (!api || api->struct_size < sizeof(nexus_api)) {
        dlclose(lib);
        return NULL;
    }
    *lib_out = lib;
    return api;
#endif
}

/* One launcher tick: step the game, publish what it said, take the AI's decisions and queue them into the game. */
static int tick(const nexus_api *nx, nxe_session *s, game_dll *g) {
    notification notes[8];
    const int n = game_step(g, notes, 8);
    view_apply(notes, n, g->frame);
    for (int i = 0; i < n; ++i) printf("frame %lld: unit %d arrived at %s\n", (long long)notes[i].frame, notes[i].unit,
                                       zone_names[notes[i].zone]);
    nx->session_note_frame(s, g->frame);
    nxe_decision d[16];
    uint32_t count = 0;
    int queued = 0;
    if (nx->session_poll_decisions(s, d, 16, &count) == NXE_OK) {
        for (uint32_t i = 0; i < count; ++i) {
            if (d[i].kind == DECISION_MOVE &&
                game_queue_command(g, g->frame + 1, (int)d[i].actor, (int)d[i].args[0])) {
                printf("frame %lld: decision %llu (seen at frame %lld) queued: unit %u to %s\n", (long long)g->frame,
                       (unsigned long long)d[i].seq, (long long)d[i].observed_frame, d[i].actor,
                       zone_names[d[i].args[0]]);
                queued++;
            }
        }
    }
    nxe_event ev;
    while (nx->session_poll_event(s, &ev) == NXE_OK) {
        printf("event %d (%s): %s\n", (int)ev.kind, nx->status_name(ev.status), ev.text);
    }
    return queued;
}

static char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *buf = malloc(65536);
    *len = buf ? fread(buf, 1, 65535, f) : 0;
    fclose(f);
    while (buf && *len > 0 && (buf[*len - 1] == '\n' || buf[*len - 1] == '\r')) (*len)--;
    return buf;
}

int main(int argc, char **argv) {
    const char *lib_path = NULL, *harness = NULL, *harness_dir = "/nonexistent", *token_file = NULL;
    int self_test = 0, unwalled = 0;
    long frames = 600;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--lib") && i + 1 < argc) lib_path = argv[++i];
        else if (!strcmp(argv[i], "--self-test")) self_test = 1;
        else if (!strcmp(argv[i], "--harness") && i + 1 < argc) harness = argv[++i];
        else if (!strcmp(argv[i], "--harness-dir") && i + 1 < argc) harness_dir = argv[++i];
        else if (!strcmp(argv[i], "--token-file") && i + 1 < argc) token_file = argv[++i];
        else if (!strcmp(argv[i], "--unwalled")) unwalled = 1;
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames = strtol(argv[++i], NULL, 10);
        else {
            fprintf(stderr, "usage: %s --lib PATH (--self-test | --harness claude|codex --harness-dir DIR "
                            "--token-file FILE [--unwalled] [--frames N])\n", argv[0]);
            return 2;
        }
    }
#if defined(NEXUS_EXAMPLE_STATIC)
    if (!lib_path) lib_path = "(linked statically)";
#endif
    if (!lib_path || (!self_test && (!harness || !token_file))) {
        fprintf(stderr, "--lib and either --self-test or --harness with --token-file are required\n");
        return 2;
    }

    void *lib = NULL;
    const nexus_api *nx = load(lib_path, &lib);
    if (!nx) return 1;

    game_dll game;
    game_init(&game);
    pthread_mutex_init(&view.mu, NULL);
    memcpy(view.units, game.units, sizeof view.units);

    char state_dir[] = "/tmp/fake-launcher-XXXXXX";
    if (!mkdtemp(state_dir)) return 1;
    nxe_runtime_config cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.abi_version = NEXUS_ABI_VERSION;
    cfg.role = NXE_ROLE_SERVER;
    cfg.state_dir = state_dir;
    cfg.harness_dir = harness_dir;
    cfg.log = log_line;
    /* No wall hook in this example: part B's wall plugs in here as cfg.launch_wrap. */
    cfg.flags = (self_test || unwalled) ? NXE_RUNTIME_ALLOW_UNWALLED : 0;
    nxe_runtime *rt = NULL;
    nxe_status st = nx->runtime_create(&cfg, &rt);
    if (st != NXE_OK) {
        fprintf(stderr, "runtime_create: %s\n", nx->status_name(st));
        return 1;
    }

    nxe_harness h = NXE_HARNESS_NONE;
    if (!self_test) {
        h = !strcmp(harness, "claude") ? NXE_HARNESS_CLAUDE : !strcmp(harness, "codex") ? NXE_HARNESS_CODEX
                                                                                       : NXE_HARNESS_AGY;
        size_t len = 0;
        char *secret = read_file(token_file, &len);
        if (!secret) {
            fprintf(stderr, "cannot read %s\n", token_file);
            return 1;
        }
        nxe_grant g;
        memset(&g, 0, sizeof g);
        g.abi_version = NEXUS_ABI_VERSION;
        g.harness = h;
        g.account = "commander";
        g.secret = (const uint8_t *)secret;
        g.secret_len = len;
        st = nx->signin_load(rt, &g);
        memset(secret, 0, len); /* the library holds its own copy */
        free(secret);
        if (st != NXE_OK) {
            fprintf(stderr, "signin_load: %s\n", nx->status_name(st));
            return 1;
        }
    }

    nxe_session_config sc;
    memset(&sc, 0, sizeof sc);
    sc.abi_version = NEXUS_ABI_VERSION;
    sc.name = "commander";
    sc.harness = h;
    sc.account = "commander";
    sc.system_prompt = "You command three units on a four-zone map. Read with list_zones and get_unit; act with move_unit.";
    sc.opening_prompt = "Move unit 1 to the Spire (zone 3), then say done.";
    sc.outbox_capacity = 64;
    nxe_session *s = NULL;
    st = nx->session_create(rt, &sc, tools, sizeof tools / sizeof tools[0], &s);
    if (st == NXE_OK) st = nx->session_start(s);
    if (st != NXE_OK) {
        char *why = s ? nx->session_last_error(s) : nx->runtime_last_error(rt);
        fprintf(stderr, "session start: %s: %s\n", nx->status_name(st), why ? why : "");
        nx->string_free(why);
        nx->runtime_destroy(rt);
        return 1;
    }

    int ok = 1;
    if (self_test) {
        char *r = NULL;
        nx->session_call_tool(s, "list_zones", "{}", &r);
        printf("list_zones -> %s\n", r ? r : "(null)");
        ok = ok && r && strstr(r, "Spire");
        nx->string_free(r);
        nx->session_call_tool(s, "move_unit", "{\"unit\":1,\"zone\":3}", &r);
        printf("move_unit -> %s\n", r ? r : "(null)");
        ok = ok && r && strstr(r, "queued: decision 1");
        nx->string_free(r);
        nx->session_call_tool(s, "move_unit", "{\"unit\":9,\"zone\":3}", &r);
        ok = ok && r && strstr(r, "\"isError\":true");
        nx->string_free(r);
        for (int f = 0; f < 3; ++f) tick(nx, s, &game);
        nx->session_call_tool(s, "get_unit", "{\"id\":1}", &r);
        printf("get_unit -> %s\n", r ? r : "(null)");
        ok = ok && r && strstr(r, "\\\"zone\\\":3");
        nx->string_free(r);
        ok = ok && game.units[0].zone == 3;
    } else {
        for (long f = 0; f < frames; ++f) {
            tick(nx, s, &game);
            struct timespec ts = {0, 100 * 1000 * 1000}; /* a slow game: ten frames a second */
            nanosleep(&ts, NULL);
        }
        ok = game.units[0].zone == 3;
    }

    nx->session_stop(s);
    nx->session_destroy(s);
    nx->runtime_destroy(rt);
    if (lib) dlclose(lib);
    printf("fake_launcher: %s\n", ok ? "ok" : "FAILED");
    return ok ? 0 : 1;
}
