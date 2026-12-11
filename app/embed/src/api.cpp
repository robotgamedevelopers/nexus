// The C ABI: nexus_abi_version and nexus_get_api are the only exported symbols (everything else is hidden). Every
// entry checks its arguments, turns C++ failures into nxe_status, and never lets an exception cross the boundary.

#include "runtime.h"

#include <cstdlib>
#include <cstring>
#include <new>

using namespace nexus::embed;

namespace {

bool valid_name(const char* s) {
    if (!s) return false;
    const std::size_t n = std::strlen(s);
    if (n == 0 || n > 64) return false;
    for (std::size_t i = 0; i < n; ++i) {
        const char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
              c == '-')) {
            return false;
        }
    }
    return s[0] != '.';
}

bool valid_harness(nxe_harness h, bool allow_none) {
    return h == NXE_HARNESS_CLAUDE || h == NXE_HARNESS_CODEX || h == NXE_HARNESS_AGY ||
           (allow_none && h == NXE_HARNESS_NONE);
}

char* dup_string(const std::string& s) {
    char* p = static_cast<char*>(std::malloc(s.size() + 1));
    if (!p) return nullptr;
    std::memcpy(p, s.data(), s.size());
    p[s.size()] = '\0';
    return p;
}

nxe_status rt_fail(nxe_runtime* rt, nxe_status st, const std::string& why) {
    if (rt) {
        const std::string clean = rt->redact(why);
        {
            std::lock_guard<std::mutex> lock(rt->mu);
            rt->last_error = clean;
        }
        rt->log(NXE_LOG_ERROR, std::string(status_name(st)) + ": " + clean);
    }
    return st;
}

const char* api_status_name(nxe_status s) { return status_name(s); }

void api_string_free(char* s) { std::free(s); }

nxe_status api_runtime_create(const nxe_runtime_config* cfg, nxe_runtime** out) {
    if (!out) return NXE_BAD_ARG;
    *out = nullptr;
    if (!cfg) return NXE_BAD_ARG;
    if (cfg->abi_version != NEXUS_ABI_VERSION) return NXE_VERSION;
    if (cfg->role != NXE_ROLE_SERVER && cfg->role != NXE_ROLE_CLIENT) return NXE_BAD_ARG;
    if (!cfg->state_dir || cfg->state_dir[0] != '/' || !cfg->harness_dir || cfg->harness_dir[0] != '/') {
        return NXE_BAD_ARG;
    }
    if (cfg->flags & ~NXE_RUNTIME_ALLOW_UNWALLED) return NXE_BAD_ARG;
    // Fail closed: with no launch hook there is no wall, and that is allowed only when the host says so.
    if (!cfg->launch_wrap && !(cfg->flags & NXE_RUNTIME_ALLOW_UNWALLED)) return NXE_WALL_UNAVAILABLE;
    try {
        auto* rt = new nxe_runtime();
        rt->role = cfg->role;
        rt->state_dir = cfg->state_dir;
        rt->harness_dir = cfg->harness_dir;
        rt->log_fn = cfg->log;
        rt->log_user = cfg->log_user;
        rt->wrap = cfg->launch_wrap;
        rt->wrap_user = cfg->launch_user;
        rt->flags = cfg->flags;
        if (auto st = make_private_dir(rt->state_dir); !st.is_ok()) {
            delete rt;
            return NXE_IO;
        }
        if (auto st = make_private_dir(rt->state_dir + "/sessions"); !st.is_ok()) {
            delete rt;
            return NXE_IO;
        }
        if (!cfg->launch_wrap) rt->log(NXE_LOG_WARN, "no launch hook: CLIs will run without an OS wall (development only)");
        *out = rt;
        return NXE_OK;
    } catch (const std::bad_alloc&) {
        return NXE_NO_MEMORY;
    }
}

void api_session_destroy(nxe_session* s);

void api_runtime_destroy(nxe_runtime* rt) {
    if (!rt) return;
    std::set<nxe_session*> sessions;
    {
        std::lock_guard<std::mutex> lock(rt->mu);
        sessions = rt->sessions;
    }
    for (nxe_session* s : sessions) api_session_destroy(s);
    {
        std::lock_guard<std::mutex> lock(rt->mu);
        rt->grants.clear();
        rt->redactor.clear();
    }
    delete rt;
}

char* api_runtime_last_error(nxe_runtime* rt) {
    if (!rt) return nullptr;
    std::lock_guard<std::mutex> lock(rt->mu);
    return rt->last_error.empty() ? nullptr : dup_string(rt->last_error);
}

nxe_status api_signin_load(nxe_runtime* rt, const nxe_grant* g) {
    if (!rt || !g) return NXE_BAD_ARG;
    if (g->abi_version != NEXUS_ABI_VERSION) return rt_fail(rt, NXE_VERSION, "nxe_grant.abi_version");
    if (!valid_harness(g->harness, false)) return rt_fail(rt, NXE_BAD_ARG, "grant: harness must be claude, codex or agy");
    if (!valid_name(g->account)) return rt_fail(rt, NXE_BAD_ARG, "grant: account must be 1..64 of [A-Za-z0-9._-]");
    if (!g->secret || g->secret_len == 0 || g->secret_len > 64 * 1024) {
        return rt_fail(rt, NXE_GRANT_INVALID, "grant: the secret must be 1 byte to 64 KiB");
    }
    if (g->harness == NXE_HARNESS_CLAUDE) {
        // claude reads one line from its descriptor: a token with a newline or NUL in it cannot be delivered whole.
        for (std::size_t i = 0; i < g->secret_len; ++i) {
            if (g->secret[i] == '\n' || g->secret[i] == '\r' || g->secret[i] == 0) {
                return rt_fail(rt, NXE_GRANT_INVALID, "grant: a claude token is one line");
            }
        }
    }
    try {
        Grant grant;
        grant.secret = SecretBytes(g->secret, g->secret_len);
        if (grant.secret.size() != g->secret_len) return rt_fail(rt, NXE_NO_MEMORY, "grant: no memory for the secret");
        grant.info.harness = g->harness;
        std::strncpy(grant.info.account, g->account, sizeof grant.info.account - 1);
        if (g->subject) std::strncpy(grant.info.subject, g->subject, sizeof grant.info.subject - 1);
        grant.info.access_expires_unix = g->access_expires_unix;
        grant.info.loaded = 1;
        std::lock_guard<std::mutex> lock(rt->mu);
        rt->grants[{static_cast<int>(g->harness), g->account}] = std::move(grant);
        rt->rebuild_redactor();
    } catch (const std::bad_alloc&) {
        return NXE_NO_MEMORY;
    }
    rt->log(NXE_LOG_INFO, std::string("grant loaded for ") + harness_binary_name(g->harness) + "/" + g->account);
    return NXE_OK;
}

nxe_status api_signin_status(nxe_runtime* rt, nxe_harness h, const char* account, nxe_grant_info* out) {
    if (!rt || !out || !valid_harness(h, false) || !valid_name(account)) return NXE_BAD_ARG;
    std::memset(out, 0, sizeof *out);
    std::lock_guard<std::mutex> lock(rt->mu);
    const auto it = rt->grants.find({static_cast<int>(h), account});
    if (it == rt->grants.end()) {
        out->harness = h;
        std::strncpy(out->account, account, sizeof out->account - 1);
        return NXE_SIGNED_OUT;
    }
    *out = it->second.info;
    return NXE_OK;
}

nxe_status api_signin_forget(nxe_runtime* rt, nxe_harness h, const char* account) {
    if (!rt || !valid_harness(h, false) || !valid_name(account)) return NXE_BAD_ARG;
    std::lock_guard<std::mutex> lock(rt->mu);
    const auto erased = rt->grants.erase({static_cast<int>(h), account});
    rt->rebuild_redactor();
    return erased ? NXE_OK : NXE_SIGNED_OUT;
}

nxe_status api_session_create(nxe_runtime* rt, const nxe_session_config* cfg, const nxe_tool_def* tools,
                              std::size_t n, nxe_session** out) {
    if (!out) return NXE_BAD_ARG;
    *out = nullptr;
    if (!rt || !cfg) return NXE_BAD_ARG;
    if (cfg->abi_version != NEXUS_ABI_VERSION) return rt_fail(rt, NXE_VERSION, "nxe_session_config.abi_version");
    if (!valid_name(cfg->name)) return rt_fail(rt, NXE_BAD_ARG, "session: name must be 1..64 of [A-Za-z0-9._-]");
    if (!valid_harness(cfg->harness, true)) return rt_fail(rt, NXE_BAD_ARG, "session: unknown harness");
    if (cfg->harness != NXE_HARNESS_NONE) {
        if (!valid_name(cfg->account)) return rt_fail(rt, NXE_BAD_ARG, "session: account must be 1..64 of [A-Za-z0-9._-]");
        if (!cfg->opening_prompt || !*cfg->opening_prompt) {
            return rt_fail(rt, NXE_BAD_ARG, "session: a CLI session needs an opening_prompt (its first turn)");
        }
    }
    const std::uint32_t cap = cfg->outbox_capacity ? cfg->outbox_capacity : 256u;
    if (!Outbox::valid_capacity(cap)) return rt_fail(rt, NXE_BAD_ARG, "session: outbox_capacity must be a power of two, 1..65536");
    try {
        std::vector<ToolEntry> entries;
        if (auto st = copy_tools(tools, n, entries); !st.is_ok()) return rt_fail(rt, NXE_BAD_ARG, st.message());
        auto* s = new nxe_session();
        s->rt = rt;
        s->name = cfg->name;
        s->harness = cfg->harness;
        s->account = cfg->account ? cfg->account : "";
        s->model = cfg->model ? cfg->model : "";
        s->effort = cfg->effort ? cfg->effort : "";
        s->system_prompt = cfg->system_prompt ? cfg->system_prompt : "";
        s->opening_prompt = cfg->opening_prompt ? cfg->opening_prompt : "";
        s->start_timeout_ms = cfg->start_timeout_ms ? cfg->start_timeout_ms : 60000u;
        s->tools = std::move(entries);
        s->outbox = std::make_unique<Outbox>(cap);
        {
            std::lock_guard<std::mutex> lock(rt->mu);
            rt->sessions.insert(s);
        }
        *out = s;
        return NXE_OK;
    } catch (const std::bad_alloc&) {
        return NXE_NO_MEMORY;
    }
}

nxe_status api_session_start(nxe_session* s) {
    if (!s) return NXE_BAD_ARG;
    try {
        return nexus::embed::session_start(s);
    } catch (const std::bad_alloc&) {
        return NXE_NO_MEMORY;
    } catch (const std::exception& e) {
        return s->fail(NXE_SPAWN, e.what());
    }
}

nxe_status api_session_stop(nxe_session* s) {
    if (!s) return NXE_BAD_ARG;
    try {
        return nexus::embed::session_stop(s);
    } catch (const std::exception& e) {
        return s->fail(NXE_IO, e.what());
    }
}

void api_session_destroy(nxe_session* s) {
    if (!s) return;
    if (s->state == nxe_session::State::Started) (void)api_session_stop(s);
    {
        std::lock_guard<std::mutex> lock(s->rt->mu);
        s->rt->sessions.erase(s);
    }
    delete s;
}

char* api_session_last_error(nxe_session* s) {
    if (!s) return nullptr;
    std::lock_guard<std::mutex> lock(s->err_mu);
    return s->last_error.empty() ? nullptr : dup_string(s->last_error);
}

nxe_status api_session_note_frame(nxe_session* s, std::int64_t frame) {
    if (!s || frame < 0) return NXE_BAD_ARG;
    return s->outbox->note_frame(frame) == Outbox::Result::Ok ? NXE_OK
                                                               : s->fail(NXE_BAD_ARG, "frames noted must not go back");
}

nxe_status api_session_send(nxe_session* s, const char* utf8, std::size_t len) {
    if (!s || !utf8 || len == 0 || len > 1024 * 1024) return NXE_BAD_ARG;
    if (s->state != nxe_session::State::Started || s->harness == NXE_HARNESS_NONE) {
        return s->fail(NXE_STATE, "send needs a started session with a CLI");
    }
    try {
        std::lock_guard<std::mutex> lock(s->send_mu);
        s->sends.emplace_back(utf8, len);
    } catch (const std::bad_alloc&) {
        return NXE_NO_MEMORY;
    }
    return NXE_OK;
}

nxe_status api_session_poll_decisions(nxe_session* s, nxe_decision* out, std::uint32_t cap, std::uint32_t* count) {
    if (count) *count = 0;
    if (!s || !out || cap == 0 || !count) return NXE_BAD_ARG;
    switch (s->outbox->poll(out, cap, count)) {
        case Outbox::Result::Ok: return NXE_OK;
        case Outbox::Result::Empty: return NXE_EMPTY;
        case Outbox::Result::Closed: return NXE_CLOSED;
        case Outbox::Result::Full:
        case Outbox::Result::BadArg: break;
    }
    return NXE_BAD_ARG;
}

nxe_status api_session_poll_event(nxe_session* s, nxe_event* out) {
    if (!s || !out) return NXE_BAD_ARG;
    std::lock_guard<std::mutex> lock(s->ev_mu);
    if (s->events.empty()) return NXE_EMPTY;
    *out = s->events.front();
    s->events.pop_front();
    return NXE_OK;
}

nxe_status api_session_call_tool(nxe_session* s, const char* name, const char* args_json, char** result_json) {
    if (result_json) *result_json = nullptr;
    if (!s || !name || !result_json) return NXE_BAD_ARG;
    if (s->state != nxe_session::State::Started || !s->core) return s->fail(NXE_STATE, "call_tool needs a started session");
    try {
        const std::string r = s->core->call_in_process(name, args_json ? args_json : "");
        *result_json = dup_string(r);
        return *result_json ? NXE_OK : NXE_NO_MEMORY;
    } catch (const std::bad_alloc&) {
        return NXE_NO_MEMORY;
    }
}

const nexus_api kApi = {
    NEXUS_ABI_VERSION,
    sizeof(nexus_api),
    api_status_name,
    api_string_free,
    api_runtime_create,
    api_runtime_destroy,
    api_runtime_last_error,
    api_signin_load,
    api_signin_status,
    api_signin_forget,
    api_session_create,
    api_session_start,
    api_session_stop,
    api_session_destroy,
    api_session_last_error,
    api_session_note_frame,
    api_session_send,
    api_session_poll_decisions,
    api_session_poll_event,
    api_session_call_tool,
};

} // namespace

void nxe_runtime::rebuild_redactor() {
    redactor.clear();
    for (const auto& [key, g] : grants) redactor.add(g.secret.view());
    for (const auto& b : bearers) redactor.add(b);
}

std::string nxe_runtime::redact(const std::string& text) {
    std::lock_guard<std::mutex> lock(mu);
    return redactor.redact(text);
}

void nxe_runtime::log(nxe_log_level level, const std::string& text) {
    if (!log_fn) return;
    const std::string clean = redact(text);
    log_fn(log_user, level, clean.c_str(), clean.size());
}

extern "C" NEXUS_EXPORT uint32_t nexus_abi_version(void) { return NEXUS_ABI_VERSION; }

extern "C" NEXUS_EXPORT const nexus_api* nexus_get_api(uint32_t abi_version) {
    return abi_version == NEXUS_ABI_VERSION ? &kApi : nullptr;
}
