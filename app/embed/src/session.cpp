// Session start and stop: the MCP server, the game-only launch through the wall hook, the start-up tool check, and
// the thread that drives the CLI's native protocol (through app/drivers' HarnessAdapter) into nxe_events.

#include "runtime.h"

#include <chrono>
#include <cstring>
#include <cerrno>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace nexus::embed {

using app::drivers::build_game_launch_plan;
using app::drivers::check_game_tools;
using app::drivers::GameLaunchOptions;
using app::drivers::GameLaunchPlan;
using app::drivers::GameToolReport;
using app::drivers::Harness;
using app::drivers::HarnessAdapter;
using app::drivers::HarnessLaunchSpec;
using app::drivers::JsonValue;
using app::drivers::parse_json;
namespace proto = app::drivers::proto;

namespace {

constexpr std::uint64_t kCodexMcpStatusId = 900001;
constexpr std::uint64_t kCodexSkillsId = 900002;

std::uint64_t now_ms() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

Harness to_harness(nxe_harness h) {
    switch (h) {
        case NXE_HARNESS_CLAUDE: return Harness::Claude;
        case NXE_HARNESS_CODEX: return Harness::Codex;
        case NXE_HARNESS_AGY: return Harness::Antigravity;
        case NXE_HARNESS_NONE: break;
    }
    return Harness::Mock;
}

// Variables that would hand a CLI a credential other than the one this library delivers.
bool forbidden_env_name(const std::string& k) {
    static const char* kNames[] = {"ANTHROPIC_API_KEY", "ANTHROPIC_AUTH_TOKEN", "CLAUDE_CODE_OAUTH_TOKEN",
                                   "OPENAI_API_KEY", "CODEX_API_KEY", "GEMINI_API_KEY", "GOOGLE_API_KEY",
                                   "GOOGLE_APPLICATION_CREDENTIALS", "SSH_AUTH_SOCK"};
    for (const char* n : kNames) {
        if (k == n) return true;
    }
    return false;
}

std::string jsonrpc(std::uint64_t id, const char* method, JsonValue params) {
    JsonValue::Object o;
    o["jsonrpc"] = "2.0";
    o["id"] = JsonValue(id);
    o["method"] = method;
    o["params"] = std::move(params);
    return JsonValue(std::move(o)).dump();
}

struct LaunchOutCtx {
    HarnessLaunchSpec* out;
    bool cwd_set = false;
};

nxe_status out_arg(void* ctx, const char* s) {
    if (!s) return NXE_BAD_ARG;
    static_cast<LaunchOutCtx*>(ctx)->out->argv.emplace_back(s);
    return NXE_OK;
}
nxe_status out_env(void* ctx, const char* name, const char* value) {
    if (!name || !*name || !value || std::strchr(name, '=')) return NXE_BAD_ARG;
    static_cast<LaunchOutCtx*>(ctx)->out->env[name] = value;
    return NXE_OK;
}
nxe_status out_cwd(void* ctx, const char* s) {
    if (!s) return NXE_BAD_ARG;
    auto* c = static_cast<LaunchOutCtx*>(ctx);
    c->out->cwd = s;
    c->cwd_set = true;
    return NXE_OK;
}

} // namespace

const char* harness_binary_name(nxe_harness h) {
    switch (h) {
        case NXE_HARNESS_CLAUDE: return "claude";
        case NXE_HARNESS_CODEX: return "codex";
        case NXE_HARNESS_AGY: return "agy";
        case NXE_HARNESS_NONE: break;
    }
    return "";
}

namespace {

// Applies the launch hook (or, when unwalled runs are allowed, none) and checks the result.
nxe_status wrap_launch(nxe_session* s, const HarnessLaunchSpec& in, std::uint16_t port, const std::vector<int>& keep,
                       HarnessLaunchSpec& out) {
    nxe_runtime* rt = s->rt;
    std::vector<const char*> argv;
    for (const auto& a : in.argv) argv.push_back(a.c_str());
    std::vector<std::string> env_strs;
    for (const auto& [k, v] : in.env) env_strs.push_back(k + "=" + v);
    std::vector<const char*> envp;
    for (const auto& e : env_strs) envp.push_back(e.c_str());
    nxe_launch c_in{};
    c_in.harness = s->harness;
    c_in.argv = argv.data();
    c_in.argc = argv.size();
    c_in.env = envp.data();
    c_in.envc = envp.size();
    c_in.cwd = in.cwd.c_str();
    c_in.session_dir = s->dir.c_str();
    c_in.harness_dir = rt->harness_dir.c_str();
    c_in.mcp_port = port;
    c_in.keep_fds = keep.data();
    c_in.keep_fdc = keep.size();

    out = HarnessLaunchSpec{};
    out.harness = in.harness;
    nxe_status st = NXE_OK;
    if (s->test_wrap) {
        st = s->test_wrap(in, c_in, out);
    } else if (rt->wrap) {
        LaunchOutCtx ctx{&out};
        nxe_launch_out o{&ctx, out_arg, out_env, out_cwd};
        st = rt->wrap(rt->wrap_user, &c_in, &o);
        if (!ctx.cwd_set) out.cwd = in.cwd;
    } else if (rt->flags & NXE_RUNTIME_ALLOW_UNWALLED) {
        rt->log(NXE_LOG_WARN, "session " + s->name + ": no launch hook; the CLI runs without an OS wall (development only)");
        out = in;
    } else {
        return s->fail(NXE_WALL_UNAVAILABLE, "no launch hook is set, so no OS wall can be applied; refusing to spawn");
    }
    if (st != NXE_OK) {
        return s->fail(NXE_WALL_UNAVAILABLE, std::string("the launch hook refused: ") + status_name(st));
    }
    if (out.argv.empty() || out.argv[0].empty() || out.argv[0][0] != '/') {
        return s->fail(NXE_WALL_UNAVAILABLE, "the wrapped spawn's argv[0] is not an absolute path");
    }
    std::string why;
    {
        std::lock_guard<std::mutex> lock(rt->mu);
        for (const auto& a : out.argv) {
            if (rt->redactor.contains_secret(a)) why = "the wrapped spawn carries a secret in argv; refusing";
        }
        for (const auto& [k, v] : out.env) {
            if (forbidden_env_name(k)) why = "the wrapped spawn sets " + k + "; refusing";
            if (rt->redactor.contains_secret(k) || rt->redactor.contains_secret(v)) {
                why = "the wrapped spawn carries a secret in its environment; refusing";
            }
        }
    }
    return why.empty() ? NXE_OK : s->fail(NXE_WALL_UNAVAILABLE, why);
}

void cleanup_failed_start(nxe_session* s) {
    if (s->proc) {
        (void)s->proc->terminate(true);
        s->proc.reset();
    }
    if (s->tree) (void)s->tree->kill_all();
    s->listener.stop();
    if (!s->dir.empty()) (void)wipe_until_gone(s->dir);
    {
        std::lock_guard<std::mutex> lock(s->rt->mu);
        s->rt->bearers.erase(s->bearer);
        s->rt->rebuild_redactor();
    }
}

// Reads native lines until `want` says it has what it needs, or the deadline passes. Lines it does not consume are
// kept for the steady loop. Returns NXE_OK, NXE_TIMED_OUT or NXE_SPAWN (the CLI ended).
template <typename Want>
nxe_status read_until(nxe_session* s, std::uint64_t deadline, Want want) {
    for (;;) {
        for (std::size_t i = 0; i < s->pending_lines.size(); ++i) {
            const int r = want(s->pending_lines[i]); // 1: consumed and done; 0: keep looking; -1: consumed
            if (r != 0 && r != 2) {
                s->pending_lines.erase(s->pending_lines.begin() + static_cast<std::ptrdiff_t>(i));
                --i;
            }
            if (r == 1 || r == 2) return NXE_OK;
        }
        const std::uint64_t now = now_ms();
        if (now >= deadline) return NXE_TIMED_OUT;
        std::vector<std::string> lines;
        bool eof = false;
        const auto st = s->proc->read_lines(static_cast<int>(std::min<std::uint64_t>(deadline - now, 200)), lines, eof);
        if (!st.is_ok()) return NXE_IO;
        for (auto& l : lines) s->pending_lines.push_back(std::move(l));
        if (eof && lines.empty()) return NXE_SPAWN;
    }
}

bool response_to(const std::string& line, std::uint64_t id, JsonValue& out) {
    if (line.find("\"id\"") == std::string::npos) return false;
    JsonValue v;
    if (!parse_json(line, v).is_ok()) return false;
    const auto got = v.get_u64("id");
    if (!got || *got != id || v.get("method")) return false;
    out = std::move(v);
    return true;
}

nxe_status handshake(nxe_session* s, const GameLaunchPlan& plan) {
    const std::uint64_t deadline = now_ms() + s->start_timeout_ms;
    const std::string limit = std::to_string(s->start_timeout_ms) + " ms";
    GameToolReport report;
    Harness h = to_harness(s->harness);
    HarnessAdapter& ad = *s->adapter;
    auto timed = [&](nxe_status st, const char* what) {
        if (st == NXE_TIMED_OUT) return s->fail(st, std::string("timed out (limit ") + limit + ") waiting for " + what);
        if (st == NXE_SPAWN) return s->fail(st, std::string("the CLI ended while waiting for ") + what);
        return s->fail(st, std::string("reading the CLI failed while waiting for ") + what);
    };

    if (h == Harness::Claude) {
        (void)s->proc->write_line(ad.encode_initialize(1));
        s->turn = 1;
        s->turn_open = true;
        (void)s->proc->write_line(ad.encode_turn_start(2, s->turn, "", s->opening_prompt));
        bool spoke_first = false;
        const nxe_status st = read_until(s, deadline, [&](const std::string& line) {
            JsonValue v;
            if (!parse_json(line, v).is_ok()) return -1;
            const auto type = v.get_str("type");
            if (type == std::optional<std::string>("control_response")) return -1;
            if (app::drivers::parse_claude_init_tools(v, report)) return 2; // done; kept for the adapter
            if (type == std::optional<std::string>("assistant") || type == std::optional<std::string>("result") ||
                type == std::optional<std::string>("stream_event")) {
                spoke_first = true;
                return 1;
            }
            return 0;
        });
        if (spoke_first) return s->fail(NXE_TOOLS_UNEXPECTED, "claude answered before reporting its tools; refusing");
        if (st != NXE_OK) return timed(st, "claude's system/init");
    } else if (h == Harness::Codex) {
        JsonValue resp;
        (void)s->proc->write_line(ad.encode_initialize(1));
        nxe_status st = read_until(s, deadline, [&](const std::string& l) { return response_to(l, 1, resp) ? 1 : 0; });
        if (st != NXE_OK) return timed(st, "codex's initialize answer");
        if (resp.get("error")) return s->fail(NXE_SPAWN, "codex refused initialize: " + resp.get("error")->dump());
        (void)s->proc->write_line("{\"method\":\"initialized\"}");
        (void)s->proc->write_line(ad.encode_session_open(2, plan.spec.cwd, "", false, s->model, s->effort));
        std::string open_line;
        st = read_until(s, deadline, [&](const std::string& l) {
            if (!response_to(l, 2, resp)) return 0;
            open_line = l;
            return 1;
        });
        if (st != NXE_OK) return timed(st, "codex's thread/start answer");
        if (resp.get("error")) return s->fail(NXE_SPAWN, "codex refused thread/start: " + resp.get("error")->dump());
        std::vector<proto::DriverMessage> evs;
        (void)ad.feed_vendor_line(open_line, 0, evs, now_ms());
        const std::string thread_id = ad.vendor_session_id();
        // MCP servers start with the thread: ask until the game server is past starting.
        for (;;) {
            JsonValue::Object p;
            p["threadId"] = thread_id;
            (void)s->proc->write_line(jsonrpc(kCodexMcpStatusId, "mcpServerStatus/list", JsonValue(std::move(p))));
            st = read_until(s, deadline,
                            [&](const std::string& l) { return response_to(l, kCodexMcpStatusId, resp) ? 1 : 0; });
            if (st != NXE_OK) return timed(st, "codex's mcpServerStatus/list answer");
            if (resp.get("error")) {
                return s->fail(NXE_TOOLS_UNEXPECTED, "codex refused mcpServerStatus/list: " + resp.get("error")->dump());
            }
            bool starting = false;
            if (const auto* data = resp.get("result") ? resp.get("result")->get("data") : nullptr;
                data && data->as_array()) {
                for (const auto& srv : *data->as_array()) {
                    const auto rs = srv.get_str("runtimeStatus");
                    if (rs && (*rs == "starting" || *rs == "notStarted")) starting = true;
                }
            }
            if (!starting) break;
            if (now_ms() + 250 >= deadline) return timed(NXE_TIMED_OUT, "codex's game MCP server to start");
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
        if (!resp.get("result") || !app::drivers::parse_codex_mcp_status(*resp.get("result"), report)) {
            return s->fail(NXE_TOOLS_UNEXPECTED, "codex's mcpServerStatus/list answer has no data list");
        }
        JsonValue::Object sp;
        sp["cwds"] = JsonValue(JsonValue::Array{JsonValue(plan.spec.cwd)});
        (void)s->proc->write_line(jsonrpc(kCodexSkillsId, "skills/list", JsonValue(std::move(sp))));
        st = read_until(s, deadline, [&](const std::string& l) { return response_to(l, kCodexSkillsId, resp) ? 1 : 0; });
        if (st != NXE_OK) return timed(st, "codex's skills/list answer");
        if (!resp.get("result") || !app::drivers::parse_codex_skills(*resp.get("result"), report)) {
            return s->fail(NXE_TOOLS_UNEXPECTED, "codex's skills/list answer has no data list");
        }
    } else if (h == Harness::Antigravity) {
        JsonValue resp;
        (void)s->proc->write_line(ad.encode_initialize(1));
        nxe_status st = read_until(s, deadline, [&](const std::string& l) { return response_to(l, 1, resp) ? 1 : 0; });
        if (st != NXE_OK) return timed(st, "agy's initialize answer");
        // agy 1.5.27 reports no toolbox over ACP that this library has seen on a live run, so the check below fails
        // closed: report.seen stays false until the field is verified and parsed here.
    }

    const app::drivers::Status chk = check_game_tools(h, report, plan.expected_tools);
    if (!chk.is_ok()) return s->fail(NXE_TOOLS_UNEXPECTED, chk.message());

    if (h == Harness::Codex) {
        s->turn = 1;
        s->turn_open = true;
        (void)s->proc->write_line(ad.encode_turn_start(3, s->turn, ad.vendor_session_id(), s->opening_prompt,
                                                       s->model, s->effort));
    }
    return NXE_OK;
}

void map_events(nxe_session* s, std::vector<proto::DriverMessage>& evs) {
    for (auto& m : evs) {
        if (auto* t = std::get_if<proto::Text>(&m)) {
            s->push_event(NXE_EV_TEXT, NXE_OK, t->delta);
        } else if (auto* tool = std::get_if<proto::Tool>(&m)) {
            s->push_event(NXE_EV_TOOL_CALL, NXE_OK, tool->name);
        } else if (auto* d = std::get_if<proto::Done>(&m)) {
            std::uint64_t in = 0, out = 0;
            if (d->usage) {
                in = d->usage->input.value_or(0);
                out = d->usage->output.value_or(0);
            }
            s->turn_open = false;
            s->push_event(NXE_EV_TURN_END, d->outcome == proto::Outcome::Ok ? NXE_OK : NXE_TOOL_ERROR, "", in, out);
        } else if (auto* e = std::get_if<proto::Error>(&m)) {
            if (e->code == proto::ErrorCode::NoCredential) {
                s->push_event(NXE_EV_SIGN_IN_NEEDED, NXE_SIGNED_OUT, e->cause);
            } else {
                s->push_event(NXE_EV_ERROR, NXE_TOOL_ERROR, e->cause);
            }
        } else if (auto* u = std::get_if<proto::Usage>(&m)) {
            s->push_event(NXE_EV_USAGE, NXE_OK, "", u->input.value_or(0), u->output.value_or(0));
        }
    }
}

// A provider-side tool (web search or fetch run on the vendor's servers) is invisible to any local wall: seeing one
// in the stream ends the session.
bool provider_tool_seen(Harness h, const std::string& line) {
    if (h == Harness::Claude) {
        return line.find("\"server_tool_use\"") != std::string::npos ||
               line.find("\"web_search_tool_result\"") != std::string::npos;
    }
    if (h == Harness::Codex) return line.find("\"webSearch\"") != std::string::npos;
    return false;
}

void cli_loop(nxe_session* s) {
    const Harness h = to_harness(s->harness);
    unsigned ticks = 0;
    while (!s->stop_flag.load()) {
        if (s->tree && (ticks++ % 10) == 0) s->tree->track(); // about once a second: note new descendants
        std::vector<std::string> lines;
        lines.swap(s->pending_lines);
        bool eof = false;
        if (lines.empty()) {
            const auto st = s->proc->read_lines(100, lines, eof);
            if (!st.is_ok()) {
                s->push_event(NXE_EV_ERROR, NXE_IO, st.message());
                break;
            }
        }
        for (const auto& line : lines) {
            if (provider_tool_seen(h, line)) {
                s->push_event(NXE_EV_ERROR, NXE_TOOLS_UNEXPECTED,
                              "the harness used a provider-side tool; the session was ended");
                (void)s->proc->terminate(true);
                s->stop_flag = true;
                break;
            }
            std::vector<proto::DriverMessage> evs;
            (void)s->adapter->feed_vendor_line(line, s->turn_open ? s->turn : 0, evs, now_ms());
            map_events(s, evs);
        }
        if (eof) {
            const auto ex = s->proc->poll_exit();
            s->push_event(NXE_EV_EXITED, NXE_SPAWN,
                          "the CLI ended" + (ex.status ? " with status " + std::to_string(*ex.status) : std::string()) +
                              (ex.signal ? " by signal " + std::to_string(*ex.signal) : std::string()));
            break;
        }
        if (!s->turn_open) {
            std::string next;
            {
                std::lock_guard<std::mutex> lock(s->send_mu);
                if (!s->sends.empty()) {
                    next = std::move(s->sends.front());
                    s->sends.pop_front();
                }
            }
            if (!next.empty()) {
                ++s->turn;
                s->turn_open = true;
                (void)s->proc->write_line(s->adapter->encode_turn_start(s->next_req++, s->turn,
                                                                        s->adapter->vendor_session_id(), next,
                                                                        s->model, s->effort));
            }
        }
    }
}

} // namespace

nxe_status session_start(nxe_session* s) {
    if (s->state != nxe_session::State::Created) return s->fail(NXE_STATE, "a session starts once");
    nxe_runtime* rt = s->rt;

    std::string tag;
    if (!random_hex(6, tag).is_ok()) return s->fail(NXE_IO, "no randomness for the session directory");
    s->dir = rt->state_dir + "/sessions/" + s->name + "-" + tag;
    if (auto st = make_private_dir(s->dir); !st.is_ok()) return s->fail(NXE_IO, st.message());

    std::string sid;
    if (!random_hex(32, s->bearer).is_ok() || !random_hex(16, sid).is_ok()) {
        (void)wipe_tree(s->dir);
        return s->fail(NXE_IO, "no randomness for the MCP bearer");
    }
    {
        std::lock_guard<std::mutex> lock(rt->mu);
        rt->bearers.insert(s->bearer);
        rt->rebuild_redactor();
    }
    s->core = std::make_unique<McpCore>(s->tools, s->bearer, sid, s->outbox.get(),
                                        [s](nxe_event_kind k, nxe_status st, std::string text) {
                                            s->push_event(k, st, text);
                                        });
    if (auto st = s->listener.start(s->core.get()); !st.is_ok()) {
        cleanup_failed_start(s);
        return s->fail(NXE_IO, st.message());
    }
    if (s->harness == NXE_HARNESS_NONE) {
        s->state = nxe_session::State::Started;
        return NXE_OK;
    }

    // The grant, held under the runtime's lock only while its bytes are handed on.
    const Harness h = to_harness(s->harness);
    const std::string binary = rt->harness_dir + "/" + harness_binary_name(s->harness);
    if (::access(binary.c_str(), X_OK) != 0) {
        cleanup_failed_start(s);
        return s->fail(NXE_HARNESS_MISSING, "no executable harness at " + binary);
    }
    if (!rt->wrap && !s->test_wrap && !(rt->flags & NXE_RUNTIME_ALLOW_UNWALLED)) {
        cleanup_failed_start(s);
        return s->fail(NXE_WALL_UNAVAILABLE, "no launch hook is set, so no OS wall can be applied; refusing to spawn");
    }

    int token_pair[2] = {-1, -1};
    GameLaunchOptions o;
    o.harness = h;
    o.binary = binary;
    o.session_dir = s->dir;
    o.mcp_url = "http://127.0.0.1:" + std::to_string(s->listener.port()) + "/mcp";
    o.mcp_bearer = s->bearer;
    for (const auto& t : s->tools) o.tools.push_back(t.name);
    o.model = s->model;
    o.effort = s->effort;
    o.system_prompt = s->system_prompt;
    o.base_env = {{"PATH", "/usr/bin:/bin:/usr/sbin:/sbin"}};

    GameLaunchPlan plan;
    nxe_status grant_st = NXE_OK;
    std::string grant_why;
    {
        std::lock_guard<std::mutex> lock(rt->mu);
        const auto it = rt->grants.find({static_cast<int>(s->harness), s->account});
        if (it == rt->grants.end() || it->second.secret.size() == 0) {
            grant_st = NXE_SIGNED_OUT;
            grant_why = std::string("no grant loaded for ") + harness_binary_name(s->harness) + "/" + s->account;
        } else {
            const SecretBytes& secret = it->second.secret;
            if (h == Harness::Claude) {
                if (::socketpair(AF_UNIX, SOCK_STREAM, 0, token_pair) != 0) {
                    grant_st = NXE_IO;
                    grant_why = "socketpair for the token descriptor failed";
                } else {
                    for (int fd : token_pair) (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
                    // The token waits in the socket's buffer; claude reads it, closes the descriptor and unsets the
                    // name, so no child of claude inherits it.
                    std::string framed(secret.view());
                    framed.push_back('\n');
                    const ssize_t w = ::write(token_pair[0], framed.data(), framed.size());
                    secure_zero(framed.data(), framed.size());
                    ::close(token_pair[0]);
                    token_pair[0] = -1;
                    if (w < 0 || static_cast<std::size_t>(w) != secret.size() + 1) {
                        grant_st = NXE_IO;
                        grant_why = "writing the token descriptor failed";
                    } else {
                        o.claude_token_fd = token_pair[1];
                    }
                }
            }
            if (grant_st == NXE_OK) {
                const auto ps = build_game_launch_plan(o, plan);
                if (!ps.is_ok()) {
                    grant_st = NXE_SPAWN;
                    grant_why = ps.message();
                }
            }
            if (grant_st == NXE_OK) {
                auto ws = app::drivers::write_game_files(s->dir, plan);
                if (ws.is_ok() && !plan.token_file.empty()) {
                    ws = write_private_file(s->dir, plan.token_file, secret.data(), secret.size());
                }
                if (!ws.is_ok()) {
                    grant_st = NXE_IO;
                    grant_why = ws.message();
                }
            }
        }
    }
    if (grant_st != NXE_OK) {
        if (token_pair[1] >= 0) ::close(token_pair[1]);
        cleanup_failed_start(s);
        return s->fail(grant_st, grant_why);
    }

    std::vector<int> keep;
    if (token_pair[1] >= 0) keep.push_back(token_pair[1]);
    HarnessLaunchSpec spec;
    if (const nxe_status ws = wrap_launch(s, plan.spec, s->listener.port(), keep, spec); ws != NXE_OK) {
        if (token_pair[1] >= 0) ::close(token_pair[1]);
        cleanup_failed_start(s);
        return ws;
    }

    {
        std::string mark;
        if (!random_hex(8, mark).is_ok()) mark = s->name;
        auto tree = std::make_unique<TreeProcessHost>(mark);
        s->tree = tree.get();
        s->host = std::move(tree);
    }
    const auto sp = s->host->spawn(spec, keep, s->proc);
    if (token_pair[1] >= 0) ::close(token_pair[1]);
    if (!sp.is_ok()) {
        cleanup_failed_start(s);
        return s->fail(NXE_SPAWN, sp.message());
    }
    s->adapter = std::make_unique<HarnessAdapter>(h);
    rt->log(NXE_LOG_INFO, "session " + s->name + ": " + harness_binary_name(s->harness) + " started, pid " +
                              std::to_string(s->proc->pid()) + ", MCP on 127.0.0.1:" +
                              std::to_string(s->listener.port()));

    if (const nxe_status hs = handshake(s, plan); hs != NXE_OK) {
        cleanup_failed_start(s);
        return hs;
    }
    s->state = nxe_session::State::Started;
    s->cli = std::thread([s] { cli_loop(s); });
    return NXE_OK;
}

nxe_status session_stop(nxe_session* s) {
    if (s->state != nxe_session::State::Started) return s->fail(NXE_STATE, "only a started session stops");
    s->stop_flag = true;
    if (s->cli.joinable()) s->cli.join();
    if (s->proc) {
        (void)s->proc->close_stdin();
        (void)s->proc->terminate(false);
        for (int i = 0; i < 20 && !s->proc->poll_exit().exited; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        (void)s->proc->terminate(true);
        s->proc.reset(); // kills every process of the session (proc_tree.h) and reaps the root
    }
    s->listener.stop();
    s->outbox->close();
    nxe_status result = NXE_OK;
    if (s->tree) {
        if (const std::size_t left = s->tree->kill_all(); left != 0) {
            result = s->fail(NXE_IO, std::to_string(left) + " process(es) of the session survived every kill pass");
        }
    }
    // A process killed in the last pass may have created names after a walk read the directory: walk again until the
    // directory is gone, a bounded number of times.
    const Status wiped = wipe_until_gone(s->dir);
    if (!wiped.is_ok()) result = s->fail(NXE_IO, "wiping the session directory: " + wiped.message());
    {
        std::lock_guard<std::mutex> lock(s->rt->mu);
        s->rt->bearers.erase(s->bearer);
        s->rt->rebuild_redactor();
    }
    secure_zero(s->bearer.data(), s->bearer.size());
    s->state = nxe_session::State::Stopped;
    s->push_event(NXE_EV_EXITED, NXE_CLOSED, "the session stopped");
    return result;
}

} // namespace nexus::embed

void nxe_session::push_event(nxe_event_kind kind, nxe_status status, const std::string& text, std::uint64_t in_tok,
                             std::uint64_t out_tok) {
    const std::string clean = rt->redact(text);
    nxe_event ev{};
    ev.kind = kind;
    ev.status = status;
    ev.in_tok = in_tok;
    ev.out_tok = out_tok;
    std::size_t n = clean.size() < NXE_EVENT_TEXT - 1 ? clean.size() : NXE_EVENT_TEXT - 1;
    while (n > 0 && n < clean.size() && (static_cast<unsigned char>(clean[n]) & 0xC0u) == 0x80u) --n; // UTF-8 boundary
    std::memcpy(ev.text, clean.data(), n);
    ev.text[n] = '\0';
    ev.text_len = static_cast<std::uint32_t>(n);
    std::lock_guard<std::mutex> lock(ev_mu);
    if (events.size() >= nexus::embed::kMaxEventsPerSession) {
        events.pop_front();
        ++events_dropped;
    }
    events.push_back(ev);
}

nxe_status nxe_session::fail(nxe_status st, const std::string& why) {
    const std::string clean = rt->redact(why);
    {
        std::lock_guard<std::mutex> lock(err_mu);
        last_error = clean;
    }
    rt->log(NXE_LOG_ERROR, "session " + name + ": " + nexus::embed::status_name(st) + ": " + clean);
    return st;
}
