// Live OS-walled functional test for the helper bridge (`PinnedHelper` under Linux Landlock+seccomp
// and macOS Seatbelt via `UnifiedServerEngine::handle_rpc_async` as a non-admin walled seat):
//  1. `<HOME>/.config/nova-bus` and `<state_dir>/vault` are denied (`EACCES`/`EPERM`) inside every helper's wall.
//  2. `nexus_cairn` (`nova-cairn`) pipes stdin, writes/reads `<seat_project_dir>/cairns`, receives NO `--as`,
//     and has `0` TCP egress ports (`connect` blocked).
//  3. `nexus_sprint` needs the server's credentials: refused to a walled AI, and nothing is started or connected to.
//  4. `nexus_reserve` is refused without a packaged `nexus-reserve`, and never runs `nova-reserve` in its place.
//  5. Forged `--as` word inside helper arguments is refused before spawning.
#include "app/broker/json.h"
#include "app/engine/engine.h"
#include "core/platform/platform.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
namespace broker = nexus::app::broker;
namespace engine = nexus::app::engine;
namespace cp = nexus::core::platform;

namespace {

#define CHECK_HF(cond)                                                                             \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "CHECK_HF failed at %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            std::abort();                                                                          \
        }                                                                                          \
    } while (0)

#if !defined(_WIN32)

void write_text_file(const fs::path& p, const std::string& data, mode_t mode = 0600) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    {
        std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
        ofs << data;
    }
    CHECK_HF(::chmod(p.c_str(), mode) == 0);
}

void install_probe_copy(const fs::path& src, const fs::path& dst) {
    std::error_code ec;
    fs::create_directories(dst.parent_path(), ec);
    fs::remove(dst, ec);
    CHECK_HF(fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec) && !ec);
    CHECK_HF(::chmod(dst.c_str(), 0755) == 0);
}

void setup_roster(const fs::path& state_dir) {
    (void)cp::remove_tree(state_dir.string());
    CHECK_HF(cp::durable_make_directory(state_dir.string()).ok());
    CHECK_HF(::chmod(state_dir.c_str(), 0700) == 0);
    const fs::path cfg = state_dir / "nexus-config";
    std::error_code ec;
    fs::create_directories(cfg, ec);
    write_text_file(cfg / "accounts.json",
                    R"({"version":3,"owner":"glenn","workspace_org":"robotgamedevelopers",)"
                    R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    write_text_file(cfg / "ais.json",
                    R"({"version":2,"ais":[)"
                    R"({"name":"emma","accounts":["fixture"],"admin":false},)"
                    R"({"name":"rowan","accounts":["fixture"],"admin":true}]})");
}

struct ScopedEnvVar {
    std::string name;
    bool had_old = false;
    std::string old_val;

    ScopedEnvVar(const char* k, const std::string& v) : name(k) {
        if (const char* prev = std::getenv(k); prev != nullptr) {
            had_old = true;
            old_val = prev;
        }
        CHECK_HF(::setenv(name.c_str(), v.c_str(), 1) == 0);
    }
    ~ScopedEnvVar() {
        if (had_old) {
            (void)::setenv(name.c_str(), old_val.c_str(), 1);
        } else {
            (void)::unsetenv(name.c_str());
        }
    }
};

struct LoopbackResponder {
    int listen_fd = -1;
    int port = 0;
    std::string greeting;
    std::atomic<bool> stop{false};
    std::atomic<int> hits{0};
    std::thread worker;

    explicit LoopbackResponder(std::string reply) : greeting(std::move(reply)) {
        listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
        CHECK_HF(listen_fd >= 0);
        int one = 1;
        (void)::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        CHECK_HF(::bind(listen_fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0);
        CHECK_HF(::listen(listen_fd, 8) == 0);
        sockaddr_in bound{};
        socklen_t blen = sizeof(bound);
        CHECK_HF(::getsockname(listen_fd, reinterpret_cast<sockaddr*>(&bound), &blen) == 0);
        port = static_cast<int>(ntohs(bound.sin_port));
        CHECK_HF(port > 0);

        worker = std::thread([this]() {
            while (!stop.load(std::memory_order_relaxed)) {
                pollfd pfd{};
                pfd.fd = listen_fd;
                pfd.events = POLLIN;
                const int pr = ::poll(&pfd, 1, 20);
                if (pr <= 0 || (pfd.revents & POLLIN) == 0) continue;
                const int cfd = ::accept(listen_fd, nullptr, nullptr);
                if (cfd < 0) continue;
                hits.fetch_add(1, std::memory_order_relaxed);
                pollfd cpfd{};
                cpfd.fd = cfd;
                cpfd.events = POLLIN;
                if (::poll(&cpfd, 1, 200) > 0 && (cpfd.revents & POLLIN) != 0) {
                    char rbuf[64]{};
                    (void)::recv(cfd, rbuf, sizeof(rbuf), 0);
                }
                (void)::send(cfd, greeting.data(), greeting.size(), 0);
                ::close(cfd);
            }
        });
    }

    ~LoopbackResponder() {
        stop.store(true, std::memory_order_relaxed);
        if (worker.joinable()) worker.join();
        if (listen_fd >= 0) ::close(listen_fd);
    }
};

template <typename Pred>
bool pump_engine_until(engine::UnifiedServerEngine& eng, Pred&& pred, int max_ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(max_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        (void)eng.check_async_deadlines();
        (void)eng.drain_async_completions();
        if (pred()) return true;
        eng.wait_for_async_wakeup(15);
    }
    (void)eng.check_async_deadlines();
    (void)eng.drain_async_completions();
    return pred();
}

struct McpReply {
    bool is_error = false;
    std::string text;
    std::string raw;
};

McpReply call_mcp_tool(engine::UnifiedServerEngine& eng,
                       const std::string& caller_ai,
                       engine::AsyncConnectionTag conn,
                       int id,
                       const std::string& tool_name,
                       const broker::JsonValue& arguments) {
    broker::JsonValue req = broker::JsonValue::make_object();
    req.set("jsonrpc", broker::JsonValue::make_string("2.0"));
    req.set("id", broker::JsonValue::make_int(id));
    req.set("method", broker::JsonValue::make_string("tools/call"));
    broker::JsonValue params = broker::JsonValue::make_object();
    params.set("name", broker::JsonValue::make_string(tool_name));
    params.set("arguments", arguments);
    req.set("params", std::move(params));

    std::optional<std::string> async_out;
    const std::string imm = eng.handle_rpc_async(
        caller_ai, broker::dump_json(req), conn, [&](std::string reply) { async_out = std::move(reply); });
    std::string raw = imm;
    if (raw.empty()) {
        CHECK_HF(pump_engine_until(eng, [&]() { return async_out.has_value(); }, 15000));
        raw = *async_out;
    }

    McpReply out;
    out.raw = raw;
    broker::JsonValue doc;
    std::string err;
    CHECK_HF(broker::parse_json(raw, doc, err));
    if (const broker::JsonValue* res = doc.find("result"); res != nullptr && res->is_object()) {
        (void)res->get_bool("isError", out.is_error);
        if (const broker::JsonValue* content = res->find("content");
            content != nullptr && content->is_array() && !content->array_val.empty()) {
            (void)content->array_val[0].get_string("text", out.text);
        }
    } else if (const broker::JsonValue* jerr = doc.find("error"); jerr != nullptr && jerr->is_object()) {
        out.is_error = true;
        (void)jerr->get_string("message", out.text);
    } else {
        out.is_error = true;
    }
    return out;
}

void run_helper_bridge_functional_suite() {
    (void)::signal(SIGPIPE, SIG_IGN);

    const fs::path probe_bin(NEXUS_HELPER_PROBE_BIN);
    CHECK_HF(fs::exists(probe_bin));

    const fs::path base = fs::temp_directory_path() /
                          ("nx_hbridge_func_" + std::to_string(cp::current_process_id()));
    (void)cp::remove_tree(base.string());
    std::error_code ec;
    fs::create_directories(base, ec);
    CHECK_HF(::chmod(base.c_str(), 0700) == 0);

    struct BaseCleanup {
        fs::path p;
        ~BaseCleanup() { (void)cp::remove_tree(p.string()); }
    } cleanup{base};

    const fs::path fake_home = base / "home";
    const fs::path state_dir = base / "state";
    const fs::path bin_dir = base / "pinned_helpers";
    fs::create_directories(fake_home, ec);
    fs::create_directories(bin_dir, ec);
    CHECK_HF(::chmod(fake_home.c_str(), 0700) == 0);
    CHECK_HF(::chmod(bin_dir.c_str(), 0755) == 0);

    const fs::path bus_secret = fake_home / ".config" / "nova-bus" / "bus_token.txt";
    write_text_file(bus_secret, "HOST_BUS_TOKEN_SECRET\n", 0600);

    setup_roster(state_dir);
    const fs::path vault_secret = state_dir / "vault" / "master.key";
    write_text_file(vault_secret, "VAULT_MASTER_KEY_SECRET\n", 0600);

    install_probe_copy(probe_bin, bin_dir / "nova-cairn");
    install_probe_copy(probe_bin, bin_dir / "nova-sprint");
    install_probe_copy(probe_bin, bin_dir / "nova-fleet");

    LoopbackResponder sprint_srv("PONG_SPRINT\n");
    LoopbackResponder redis_srv("PONG_REDIS\n");
    LoopbackResponder blocked_srv("UNEXPECTED_CONNECT\n");

    const fs::path emma_work = state_dir / "work" / "emma";
    fs::create_directories(emma_work, ec);
    CHECK_HF(::chmod(emma_work.c_str(), 0700) == 0);
    const std::string probe_context =
        bus_secret.string() + "|" + vault_secret.string() + "|" + std::to_string(blocked_srv.port);
    write_text_file(emma_work / "reserve_probe_paths.txt", probe_context + "\n", 0600);

    const std::string kPgPw = "pg_live_secret_token_98765";
    const std::string kBusPw = "bus_live_secret_token_54321";
    const std::string kPgDsn =
        "postgres://nova:dsn_inline_secret_999@127.0.0.1:" + std::to_string(sprint_srv.port) + "/novadb";

    ScopedEnvVar env_home("HOME", fake_home.string());
    ScopedEnvVar env_sprint("NOVA_SPRINT_ADDR", "127.0.0.1:" + std::to_string(sprint_srv.port));
    ScopedEnvVar env_pg_dsn("NOVA_PG_DSN", kPgDsn);
    ScopedEnvVar env_redis("NOVA_BUS_REDIS", "127.0.0.1:" + std::to_string(redis_srv.port));

    engine::EngineConfig cfg;
    cfg.state_dir = state_dir.string();
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.nova_bin_dir = bin_dir.string();
    cfg.async_jobs_manual_executor = false;

    engine::UnifiedServerEngine eng(cfg);
    cp::Status open_st = eng.open();
    if (!open_st.ok()) {
        std::fprintf(stderr, "UnifiedServerEngine::open failed: %s\n", open_st.what.c_str());
    }
    CHECK_HF(open_st.ok());

    // The server's own credentials live in the server seat's vault, and are read for one call at a time.
    {
        nexus::app::vault::PqIdentity server_id;
        CHECK_HF(eng.vault().load_local_identity("server", server_id).ok());
        for (const auto& [name, value] : {std::pair{"NOVA_SPRINT_PG_PASSWORD", kPgPw}, std::pair{"NOVA_BUS_PASSWORD", kBusPw}}) {
            CHECK_HF(eng.vault().accept_secret("server", name, nexus::app::vault::SecretBytes(value), server_id).ok());
        }
    }

    const engine::AsyncConnectionTag conn = eng.open_async_connection(303);

    // 1. Non-admin walled `nexus_cairn` (`nova-cairn`): stdin piped, `<work>/cairns` writable,
    //    `~/.config/nova-bus` and `<state>/vault` denied, NO `--as`, and TCP connect blocked (`0` ports).
    {
        broker::JsonValue args = broker::JsonValue::make_object();
        args.set("action", broker::JsonValue::make_string("append"));
        args.set("entry", broker::JsonValue::make_string("01"));
        args.set("text", broker::JsonValue::make_string("hello_cairn|" + probe_context));

        const McpReply rep = call_mcp_tool(eng, "emma", conn, 1, "nexus_cairn", args);
        if (rep.is_error) {
            std::fprintf(stderr, "nexus_cairn failed: %s\n", rep.raw.c_str());
        }
        CHECK_HF(!rep.is_error);
        CHECK_HF(rep.text.find("CAIRN_PROBE_OK stored=hello_cairn net_blocked=1") != std::string::npos);
        CHECK_HF(blocked_srv.hits.load() == 0);

        std::ifstream ifs(emma_work / "cairns" / "saved.txt", std::ios::binary);
        std::string saved((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        CHECK_HF(saved == "hello_cairn");
    }

    // 2. `nexus_sprint` needs the server's credentials: it is the server's own run for any AI, as in v1, with that AI's name,
    //    in a directory no seat writes; the values reach the program and never the answer.
    {
        broker::JsonValue args = broker::JsonValue::make_object();
        args.set("action", broker::JsonValue::make_string("take"));
        broker::JsonValue arr = broker::JsonValue::make_array();
        arr.array_val.push_back(broker::JsonValue::make_string("card-1"));
        args.set("args", std::move(arr));
        const McpReply rep = call_mcp_tool(eng, "emma", conn, 2, "nexus_sprint", args);
        if (rep.is_error) std::fprintf(stderr, "nexus_sprint: %s\n", rep.raw.c_str());
        CHECK_HF(!rep.is_error && rep.text.find("SPRINT_PROBE_OK as emma in helper-run") != std::string::npos);
        CHECK_HF(sprint_srv.hits.load() == 1 && blocked_srv.hits.load() == 0);
        CHECK_HF(rep.raw.find(kPgPw) == std::string::npos && rep.raw.find(kBusPw) == std::string::npos);

        // Files that are not the AI's own: the server's, another AI's (which its own wall would not let it read), each named
        // outright, with "..", through a link to the file and through a link to its directory. Nothing starts for any.
        const fs::path rowan_work = state_dir / "work" / "rowan";
        fs::create_directories(rowan_work, ec);
        write_text_file(rowan_work / "brief.md", "ROWANS_OWN_BRIEF\n", 0600);
        CHECK_HF(::symlink(vault_secret.c_str(), (emma_work / "to_vault.md").c_str()) == 0);
        CHECK_HF(::symlink((rowan_work / "brief.md").c_str(), (emma_work / "to_rowans.md").c_str()) == 0);
        CHECK_HF(::symlink(rowan_work.c_str(), (emma_work / "rowans_dir").c_str()) == 0);
        const fs::path not_there = base / "not_there_yet";
        CHECK_HF(::symlink(not_there.c_str(), (emma_work / "escape").c_str()) == 0);
        fs::create_directories(emma_work / "deep", ec);
        CHECK_HF(::symlink(not_there.c_str(), (emma_work / "deep" / "escape").c_str()) == 0);
        write_text_file(emma_work / "mine.md", "EMMAS_OWN_BRIEF\n", 0600);
        int brief_id = 210;  // a call id comes once on a connection
        const auto with_brief = [&](const std::string& flag, const std::string& file) {
            broker::JsonValue call = broker::JsonValue::make_object();
            call.set("action", broker::JsonValue::make_string("take"));
            broker::JsonValue words = broker::JsonValue::make_array();
            words.array_val.push_back(broker::JsonValue::make_string("card-1"));
            if (flag.back() == '=') {
                words.array_val.push_back(broker::JsonValue::make_string(flag + file));
            } else {
                words.array_val.push_back(broker::JsonValue::make_string(flag));
                words.array_val.push_back(broker::JsonValue::make_string(file));
            }
            call.set("args", std::move(words));
            return call_mcp_tool(eng, "emma", conn, brief_id++, "nexus_sprint", call);
        };
        for (const char* flag : {"--brief-file", "--brief-file=", "--out"}) {
            for (const std::string& file :
                 {vault_secret.string(), (rowan_work / "brief.md").string(), std::string("../rowan/brief.md"),
                  (emma_work / ".." / "rowan" / "brief.md").string(), std::string("to_vault.md"), std::string("to_rowans.md"),
                  std::string("rowans_dir/brief.md"), std::string("rowans_dir/new.md"), std::string("escape"),
                  std::string("escape/file"), std::string("escape/a/b"), std::string("deep/escape/file")}) {
                const McpReply no = with_brief(flag, file);
                if (no.text.find("is outside your directory") == std::string::npos) {
                    std::fprintf(stderr, "%s %s: %s\n", flag, file.c_str(), no.raw.c_str());
                }
                CHECK_HF(no.is_error && no.text.find("is outside your directory") != std::string::npos);
            }
        }
        CHECK_HF(sprint_srv.hits.load() == 1);
        CHECK_HF(!with_brief("--brief-file", "mine.md").is_error && sprint_srv.hits.load() == 2);
    }

    // 3. No packaged `nexus-reserve`: refused, and nothing reaches the bus's Redis in its place.
    {
        broker::JsonValue args = broker::JsonValue::make_object();
        args.set("action", broker::JsonValue::make_string("release"));
        args.set("lease", broker::JsonValue::make_string("lease-001"));
        const McpReply rep = call_mcp_tool(eng, "emma", conn, 3, "nexus_reserve", args);
        CHECK_HF(rep.is_error && rep.text.find("not in v2 yet") != std::string::npos);
        CHECK_HF(redis_srv.hits.load() == 0);
    }

    // 3b. nexus_secrets exec is the admin's and its sub-agents' (v1), through the runner and out of the vault; an ordinary
    //     AI's sub-agent has none. And a play's secrets are looked for in the same place.
    {
        const engine::AsyncConnectionTag worker = eng.open_async_connection(304, /*child=*/true);
        const engine::AsyncConnectionTag admin = eng.open_async_connection(305);
        broker::JsonValue args = broker::JsonValue::make_object();
        args.set("action", broker::JsonValue::make_string("exec"));
        broker::JsonValue only = broker::JsonValue::make_array();
        only.array_val.push_back(broker::JsonValue::make_string("NOVA_BUS_PASSWORD"));
        args.set("only", std::move(only));
        broker::JsonValue command = broker::JsonValue::make_array();
        for (const char* word : {"/bin/sh", "-c", "echo handed ${#NOVA_BUS_PASSWORD}"}) {
            command.array_val.push_back(broker::JsonValue::make_string(word));
        }
        args.set("command", std::move(command));
        const std::string handed = "handed " + std::to_string(kBusPw.size());
        const McpReply own = call_mcp_tool(eng, "rowan", worker, 31, "nexus_secrets", args);
        if (own.is_error) std::fprintf(stderr, "a sub-agent's exec: %s\n", own.raw.c_str());
        CHECK_HF(!own.is_error && own.text.find(handed) != std::string::npos);
        const McpReply others = call_mcp_tool(eng, "emma", eng.open_async_connection(306, /*child=*/true), 32, "nexus_secrets", args);
        CHECK_HF(others.is_error && others.text.find(handed) == std::string::npos);

        for (const auto& [name, there] : {std::pair{"NOVA_BUS_PASSWORD", true}, std::pair{"NO_SUCH_SECRET", false}}) {
            broker::JsonValue play = broker::JsonValue::make_object();
            play.set("action", broker::JsonValue::make_string("plays"));
            broker::JsonValue names = broker::JsonValue::make_array();
            names.array_val.push_back(broker::JsonValue::make_string(name));
            play.set("secrets", std::move(names));
            const McpReply rep = call_mcp_tool(eng, "rowan", admin, there ? 33 : 34, "nexus_fleet", play);
            CHECK_HF((rep.text.find("not in the store") == std::string::npos) == there);
            CHECK_HF(rep.raw.find(kBusPw) == std::string::npos);
            // The admin's sub-agent is refused before the store is read: one answer, whether the name is there or not.
            const McpReply sub = call_mcp_tool(eng, "rowan", worker, there ? 35 : 36, "nexus_fleet", play);
            CHECK_HF(sub.is_error && sub.text.find("a sub-agent's play is handed no secrets") != std::string::npos);
        }
        // A name both seats hold: the caller's own value, told from the server's by its length.
        for (const auto& [seat, value] : {std::pair{"server", "made-up-by-server"}, std::pair{"rowan", "made-up-by-rowan-herself"}}) {
            nexus::app::vault::PqIdentity id;
            CHECK_HF(eng.vault().load_local_identity(seat, id).ok());
            CHECK_HF(eng.vault().accept_secret(seat, "SEED_ORDER", nexus::app::vault::SecretBytes(std::string_view(value)), id).ok());
        }
        broker::JsonValue play = broker::JsonValue::make_object();
        play.set("action", broker::JsonValue::make_string("plays"));
        broker::JsonValue names = broker::JsonValue::make_array();
        names.array_val.push_back(broker::JsonValue::make_string("SEED_ORDER"));
        play.set("secrets", std::move(names));
        const McpReply rep = call_mcp_tool(eng, "rowan", admin, 37, "nexus_fleet", play);
        if (rep.is_error) std::fprintf(stderr, "a play with a name of both seats: %s\n", rep.raw.c_str());
        CHECK_HF(rep.text.find("FLEET_PROBE_OK handed=24") != std::string::npos);
    }

    // 3c. A server that was told no helper directory, as an app bundle's is: a helper that is not beside the program is taken
    //     from the login's ~/.local/bin, inside the AI's real wall, and one that is nowhere is said to be missing, by name.
    {
        eng.close();
        const fs::path login_bin = fake_home / ".local" / "bin";
        fs::create_directories(login_bin, ec);
        install_probe_copy(probe_bin, login_bin / "nova-cairn");
        engine::EngineConfig bare = cfg;
        bare.nova_bin_dir.clear();
        bare.login_home = fake_home.string();
        engine::UnifiedServerEngine second(bare);
        CHECK_HF(second.open().ok());
        const engine::AsyncConnectionTag tag = second.open_async_connection(401);
        broker::JsonValue args = broker::JsonValue::make_object();
        args.set("action", broker::JsonValue::make_string("append"));
        args.set("entry", broker::JsonValue::make_string("02"));
        args.set("text", broker::JsonValue::make_string("hello_cairn|" + probe_context));
        const McpReply rep = call_mcp_tool(second, "emma", tag, 41, "nexus_cairn", args);
        if (rep.is_error) std::fprintf(stderr, "cairn from the login's directory: %s\n", rep.raw.c_str());
        CHECK_HF(!rep.is_error && rep.text.find("CAIRN_PROBE_OK") != std::string::npos);
        broker::JsonValue map = broker::JsonValue::make_object();
        map.set("action", broker::JsonValue::make_string("version"));
        const McpReply none = call_mcp_tool(second, "emma", tag, 42, "nexus_roadmap", map);
        CHECK_HF(none.is_error && none.text.find("no nova-roadmap on this machine") != std::string::npos);
        CHECK_HF(none.text.find(login_bin.string()) != std::string::npos);
        second.close();
        CHECK_HF(eng.open().ok());
    }
    const engine::AsyncConnectionTag conn_again = eng.open_async_connection(307);

    // 4. Forged `--as` word inside arguments is refused word-by-word before spawning.
    {
        broker::JsonValue args = broker::JsonValue::make_object();
        args.set("action", broker::JsonValue::make_string("search"));
        args.set("query", broker::JsonValue::make_string("--as=rowan"));

        const McpReply rep = call_mcp_tool(eng, "emma", conn_again, 4, "nexus_cairn", args);
        CHECK_HF(rep.is_error);
    }
}

#endif

}  // namespace

int main() {
#if defined(_WIN32)
    return 0;
#else
    run_helper_bridge_functional_suite();
    std::printf("app_engine_helper_bridge_functional_test: ALL CHECKS PASSED\n");
    return 0;
#endif
}
