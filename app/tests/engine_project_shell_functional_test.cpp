// project_shell as the AIs that need it have it: a stand-in for Muse's, Grok's and Antigravity's harness (this program
// itself, started by the driver manager in the AI's real wall) takes its MCP server from its session's opening, as
// each harness is given it, and calls the tool over that connection. Real walls, real processes, the engine's own loop.
//   For each of the three: what it is listed as; files, git and the environment; what the wall refuses; the refusals;
//   a deadline; several at once; 64 MB of output; a secret in the output; the harness's cancel; /stop and the driver's
//   end with everything the command started; and the person's message.
#include "app/common/testing/plain_words.h"
#include "app/broker/json.h"
#include "app/bus/bus.h"
#include "app/engine/engine.h"
#include "app/sync/prompt_outbox.h"
#include "app/tests/claude_token_fixture.h"
#include "core/platform/platform.h"
#include "core/tests/check.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if defined(__linux__) || defined(__APPLE__)
#include <cerrno>
#include <csignal>
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#include "app/tests/git_host_fixture.h"

namespace {

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace broker = nexus::app::broker;
namespace drivers = nexus::app::drivers;
namespace sync = nexus::app::sync;
using broker::JsonValue;

std::string g_self;

std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

void write_file(const fs::path& p, const std::string& text) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream(p, std::ios::binary | std::ios::trunc) << text;
}

// ---- The stand-in harness ----------------------------------------------------------------------------------------

bool has_word(const char* text, const char* word) { return text != nullptr && std::strstr(text, word) != nullptr; }

struct Bridge {
    int in = -1, out = -1;
    std::string held;
};

const JsonValue* server_of(const JsonValue& params) {
    if (const JsonValue* list = params.find("mcpServers"); list != nullptr && list->is_array() && !list->array_val.empty()) {
        return &list->array_val[0];
    }
    const JsonValue* config = params.find("config");
    const JsonValue* servers = config != nullptr ? config->find("mcpServers") : nullptr;
    return servers != nullptr ? servers->find("nexus") : nullptr;
}

Bridge start_bridge(const JsonValue& server) {
    std::string command;
    server.get_string("command", command);
    std::vector<std::string> args{command};
    if (const JsonValue* list = server.find("args"); list != nullptr) {
        for (const JsonValue& a : list->array_val) args.push_back(a.string_val);
    }
    int to[2], from[2];
    if (::pipe(to) != 0 || ::pipe(from) != 0) ::_exit(92);
    if (::fork() == 0) {
        ::dup2(to[0], 0);
        ::dup2(from[1], 1);
        for (int fd : {to[0], to[1], from[0], from[1]}) ::close(fd);
        for (std::size_t i = 0; i + 1 < args.size(); ++i) {
            if (args[i] == "--fd") {
                const int dial = std::atoi(args[i + 1].c_str());
                (void)::fcntl(dial, F_SETFD, 0);
            }
        }
        std::vector<char*> av;
        for (std::string& a : args) av.push_back(a.data());
        av.push_back(nullptr);
        ::execv(av[0], av.data());
        ::_exit(127);
    }
    ::close(to[0]);
    ::close(from[1]);
    return Bridge{to[1], from[0], {}};
}

void send_line(int fd, const std::string& line) {
    std::string all = line + "\n";
    std::size_t done = 0;
    while (done < all.size()) {
        const ssize_t n = ::write(fd, all.data() + done, all.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) ::_exit(93);
        done += static_cast<std::size_t>(n);
    }
}

// Reads what is there; false at the end of the stream.
bool take_lines(int fd, std::string& held, std::vector<std::string>& lines) {
    char buf[65536];
    const ssize_t n = ::read(fd, buf, sizeof(buf));
    if (n <= 0) return n < 0 && errno == EINTR;
    held.append(buf, static_cast<std::size_t>(n));
    std::size_t at;
    while ((at = held.find('\n')) != std::string::npos) {
        lines.push_back(held.substr(0, at));
        held.erase(0, at + 1);
    }
    return true;
}

// What each harness asks before it calls a session's MCP tool, as it was recorded (drivers/rpc/fixtures; the shapes of
// app/drivers/tests/agent_requests_test.cpp), and whether the answer lets it.
std::string permission_ask(const std::string& harness, const std::string& session, const std::string& tool, int n) {
    const std::string head = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(9000 + n) + ",\"method\":";
    if (harness == "muse") {
        const std::string name = "mcp__nexus__" + tool;
        return head + R"("approval/request","params":{"sessionId":")" + session + R"(","approvalId":"ap-)" + std::to_string(n) +
               R"(","toolName":")" + name + R"(","subject":{"kind":"tool","toolName":")" + name +
               R"("},"availableChoices":[{"choiceId":"allow_once","decision":"approved","scope":"once"},)"
               R"({"choiceId":"abort","decision":"abort","scope":"once"}],"currentRequirementId":{"approvalId":"ap-)" +
               std::to_string(n) + R"(","sourceIndex":0}}})";
    }
    const std::string options = R"("options":[{"optionId":"allow-once","kind":"allow_once"},{"optionId":"reject-once","kind":"reject_once"}],)";
    if (harness == "grok") {
        return head + R"("session/request_permission","params":{"sessionId":")" + session + "\"," + options +
               R"("toolCall":{"toolCallId":"c)" + std::to_string(n) + R"(","kind":"other","rawInput":{"variant":"UseTool","tool_name":"nexus_project__)" +
               tool + R"(","tool_input":{}},"_meta":{"x.ai/tool":{"version":1,"name":"use_tool","kind":"use_tool"}}}}})";
    }
    const std::string call = R"({"Arguments":{},"ServerName":"nexus_project","ToolName":")" + tool + "\"}";
    return head + R"("session/request_permission","params":{"sessionId":")" + session + "\"," + options +
           R"("toolCall":{"toolCallId":"c)" + std::to_string(n) + R"(","name":"call_mcp_tool","args":)" + call + R"(,"rawInput":)" + call + "}}}";
}

// Speaks as much of ACP and of Muse's protocol as a turn needs. A prompt's text ends in "LINES:" and a JSON array of
// MCP requests: they all go to the tools at once, and each answer is written, a line each, to $HOME/tmp/answers.
int stand_in_harness() {
    const char* home = std::getenv("HOME");
    // Grok's wall leaves it .grok alone to write in its home, the others' their tmp.
    const std::string own = std::string(home != nullptr ? home : "");
    const std::string answers = own + (has_word(own.c_str(), "/grok/") ? "/.grok/tmp/answers" : "/tmp/answers");
    std::string held, session = "11111111-2222-3333-4444-555555555555";
    JsonValue server;
    Bridge mcp;
    std::size_t owed = 0;
    std::string turn;
    std::map<int, std::string> asked;  // the calls that wait on a permission
    const std::string harness = has_word(home, "/muse/") ? "muse" : has_word(home, "/grok/") ? "grok" : "antigravity";
    for (;;) {
        struct pollfd fds[2] = {{0, POLLIN, 0}, {mcp.out, POLLIN, 0}};
        if (::poll(fds, mcp.out >= 0 ? 2 : 1, 50) < 0 && errno != EINTR) return 1;
        // What the test has it say to the tools of its own accord.
        const std::string say = answers.substr(0, answers.size() - 7) + "say";
        if (const std::string line = slurp(say); !line.empty()) {
            ::unlink(say.c_str());
            send_line(mcp.in, line);
        }
        std::vector<std::string> lines;
        if (fds[0].revents != 0 && !take_lines(0, held, lines)) return 0;
        for (const std::string& line : lines) {
            std::ofstream(answers.substr(0, answers.size() - 7) + "heard", std::ios::app) << (line.size() <= 1200 ? line : line.substr(0, 300) + " ... " + line.substr(line.size() - 900)) << "\n";
            JsonValue msg;
            std::string why, method;
            if (!broker::parse_json(line, msg, why, false, 1u << 26)) continue;
            const bool request = msg.get_string("method", method);
            const JsonValue* id = msg.find("id");
            if (!request || method == "approval/decide") {
                // The answer to a permission: ACP's names the request, Muse's comes as a call of its own.
                const std::string said = broker::dump_json(msg);
                const std::size_t ap = said.find("\"approvalId\":\"ap-");
                const int n = method == "approval/decide" && ap != std::string::npos
                                  ? std::atoi(said.c_str() + ap + 17)
                                  : id != nullptr && id->is_int() ? static_cast<int>(id->int_val) - 9000 : 0;
                const auto at = asked.find(n);
                if (at == asked.end() || (harness == "muse" && !request)) continue;
                const bool allowed = has_word(said.c_str(), harness == "muse" ? "\"choiceId\":\"allow_once\"" : "\"optionId\":\"allow-once\"");
                if (allowed) {
                    send_line(mcp.in, at->second);
                } else {
                    std::ofstream(answers, std::ios::app) << "{\"id\":" << n << ",\"refused\":true}\n";
                    if (owed > 0) --owed;
                    if (owed == 0 && !turn.empty()) {
                        send_line(1, turn + "{\"stopReason\":\"end_turn\"}}");
                        turn.clear();
                    }
                }
                asked.erase(at);
                continue;
            }
            const JsonValue* params = msg.find("params");
            if (id == nullptr || params == nullptr) continue;
            const std::string answer = "{\"jsonrpc\":\"2.0\",\"id\":" + broker::dump_json(*id) + ",\"result\":";
            if (method == "session/new" || method == "session/start" || method == "session/load" || method == "session/resume") {
                if (const JsonValue* s = server_of(*params); s != nullptr) server = *s;
                send_line(1, answer + "{\"sessionId\":\"" + session + "\",\"session\":{\"sessionId\":\"" + session + "\"}}}");
            } else if (method == "session/prompt" || method == "turn/start") {
                const JsonValue* body = params->find("prompt") != nullptr ? params->find("prompt") : params->find("input");
                std::string text;
                if (body != nullptr && !body->array_val.empty()) body->array_val.back().get_string("text", text);
                const std::size_t at = text.rfind("LINES:");
                JsonValue calls;
                if (at == std::string::npos || !broker::parse_json(text.substr(at + 6), calls, why, false, 1u << 26)) {
                    std::ofstream(answers.substr(0, answers.size() - 7) + "heard", std::ios::app) << "NOT READ: " << why << "\n";
                    send_line(1, answer + "{\"stopReason\":\"end_turn\"}}");
                    continue;
                }
                if (mcp.out < 0) mcp = start_bridge(server);
                for (const JsonValue& c : calls.array_val) {
                    if (c.find("id") != nullptr) ++owed;
                    std::string kind, tool;
                    c.get_string("method", kind);
                    const JsonValue* with = c.find("params");
                    if (kind == "tools/call" && with->get_string("name", tool)) {
                        const int n = static_cast<int>(c.find("id")->int_val);
                        asked[n] = broker::dump_json(c);
                        send_line(1, permission_ask(harness, session, tool, n));
                    } else {
                        send_line(mcp.in, broker::dump_json(c));
                    }
                }
                turn = answer;
            } else {
                // Its start, and what Grok and Muse are asked of the account: a paid one, signed in.
                send_line(1, answer + R"({"protocolVersion":1,"agentCapabilities":{"loadSession":true},"subscription_tier":"SuperGrok",)"
                                      R"("state":"accountLogin","credentialRequired":true,"subscriptionActive":true}})");
            }
        }
        if (mcp.out >= 0 && fds[1].revents != 0) {
            lines.clear();
            if (!take_lines(mcp.out, mcp.held, lines)) return 0;
            std::ofstream out(answers, std::ios::binary | std::ios::app);
            for (const std::string& line : lines) {
                out << line << "\n";
                if (owed > 0) --owed;
            }
            out.flush();
            if (owed == 0 && !turn.empty()) {
                send_line(1, turn + "{\"stopReason\":\"end_turn\"}}");
                turn.clear();
            }
        }
    }
}

// The engine's clock: the machine's, until a test holds it. A held one goes on only by what it is told to pass, so that a
// command's deadline comes when the test has seen what it waits for, however long a full machine takes to get there.
class RigClock final : public nexus::app::bus::Clock {
public:
    std::uint64_t now_ms() const override {
        const auto held = held_.load();
        return held != 0 ? held : real_.now_ms() + ahead_.load();
    }
    void hold() { held_ = now_ms(); }
    void pass(std::uint64_t ms) { held_ += ms; }
    void go_on() {      // from where it stands, never back
        const auto real = real_.now_ms();
        const auto held = held_.load();
        ahead_ = held > real ? held - real : 0;
        held_ = 0;
    }

private:
    nexus::app::bus::SystemClock real_;
    std::atomic<std::uint64_t> held_{0}, ahead_{0};
};

// The processor time this thread has used, in ms: what the loop does itself, whatever else the machine is doing.
double own_ms() {
    timespec t{};
    (void)::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return static_cast<double>(t.tv_sec) * 1e3 + static_cast<double>(t.tv_nsec) / 1e6;
}

// ---- The rig -----------------------------------------------------------------------------------------------------

struct Rig {
    fs::path root, project, home;
    [[nodiscard]] fs::path home_tmp() const { return home.string().find("/grok/") != std::string::npos ? home / ".grok" / "tmp" : home / "tmp"; }
    std::string state, sid;
    RigClock clock;
    std::unique_ptr<nexus::app::test::GitHostFixture> host;
    std::unique_ptr<engine::UnifiedServerEngine> eng;
    std::uint64_t seq = 0, next_id = 0;
    std::size_t read_to = 0;
    std::map<std::int64_t, std::string> answers;

    // `path`: the folders of the shell's PATH, under this rig's `login` or `root`, before the system's; none: the login's own.
    Rig(drivers::Harness harness, const std::string& harness_name, const std::vector<std::string>& path = {}) {
        // As the endpoint's own test: the wall grants the folder this program is built in, and refuses a state
        // directory under a granted one.
        root = fs::canonical(fs::temp_directory_path()) / ("nx_ps_" + harness_name + "_" + std::to_string(::getpid()));
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(root, ec);
        ::chmod(root.c_str(), 0700);
        state = (root / "state").string();
        project = root / "proj" / "emma";
        home = fs::path(state) / "harness" / harness_name / "emma";
        fs::create_directories(project, ec);
        fs::create_directories(home, ec);
        write_file(fs::path(state) / "nexus-config" / "accounts.json",
                   R"({"version":3,"owner":"pat","workspace_org":"robotgamedevelopers","accounts":[{"name":"fixture","provider":")" +
                       harness_name + R"(","billing":"subscription"}]})");
        write_file(fs::path(state) / "nexus-config" / "ais.json",
                   R"({"version":2,"ais":[{"name":"emma","accounts":["fixture"],"admin":false},{"name":"rowan","accounts":["fixture"],"admin":true}]})");
        nexus::app::test::store_claude_fixture_tokens(fs::path(state) / "nexus-config");
        // Another AI's project and memory, and the server's own places.
        write_file(root / "proj" / "wren" / "secret.txt", "WREN-ONLY\n");
        write_file(fs::path(state) / "work" / "wren" / "secret.txt", "WREN-ONLY\n");
        write_file(fs::path(state) / "vault" / "probe.txt", "VAULT-ONLY\n");
        write_file(project / "hello.txt", "hello from the project\n");
        write_file(project / ".git" / "config", "[core]\n");
        fs::create_directories(root / "host", ec);
        host = std::make_unique<nexus::app::test::GitHostFixture>(root / "host");
        host->put(fs::path(state) / "profile" / "config.json", host->profile());
        host->put(fs::path(state) / "push-guard" / "git-hooks" / "pre-push", "#!/bin/sh\necho guarded >&2\n", 0700);
        ::chmod((fs::path(state) / "push-guard").c_str(), 0700);
        ::chmod((fs::path(state) / "push-guard" / "git-hooks").c_str(), 0700);

        engine::EngineConfig cfg;
        cfg.state_dir = state;
        cfg.clock_override = &clock;
        cfg.repo_root = NEXUS_REPO_ROOT;
        cfg.game_dir = NEXUS_REPO_ROOT;  // the slash commands' words
        cfg.ssh_home_override = host->home.string();
        cfg.fleet_registry_runner_override = std::make_shared<nexus::app::test::GitRegistryRunner>();
        cfg.allow_window_prompt = [](const std::string&, const std::string&) { return true; };
        if (!path.empty()) {
            cfg.login_home = (root / "login").string();
            for (const std::string& folder : path) {
                write_file(root / folder / "tool", "#!/bin/sh\necho TOOL-OF-ITS-OWN\n");
                ::chmod((root / folder / "tool").c_str(), 0700);
                cfg.project_shell_path += (root / folder).string() + ":";
            }
            cfg.project_shell_path += "/usr/bin:/bin:/usr/sbin:/sbin";
        }
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        nexus::app::test::put_git_rows(state);
        const auto opened = eng->open();
        CHECK(opened.ok());
        if (!opened.ok()) std::fprintf(stderr, "open: %s\n", opened.what.c_str());
        std::uint64_t n = 0;
        auto on_bus = eng->bus().open_session("emma", n, "shell", "local", true);
        if (!on_bus.ok) {
            std::fprintf(stderr, "bus session: %s; sessions now:", on_bus.message.c_str());
            for (const auto& id : eng->drivers().session_ids()) std::fprintf(stderr, " %s", id.c_str());
            std::fprintf(stderr, "\n");
        }
        CHECK(on_bus.ok);
        sid = std::to_string(n);
        drivers::SessionConfig sc;
        sc.session_id = sid;
        sc.ai_name = "emma";
        sc.harness = harness;
        sc.account = "fixture";
        sc.binary = g_self;
        sc.account_home = home.string();
        sc.project_dir = project.string();
        sc.read_dirs = {fs::path(g_self).parent_path().string()};
        // As ais.json's limit_keeps_out: a place with nothing of the AI's own in it.
        if (harness == drivers::Harness::Grok) sc.keep_out = {(root / "proj" / "wren").string()};
        CHECK(eng->drivers().create_or_update_session(sc).is_ok());
        const auto st = eng->drivers().start_driver(sid);
        CHECK(st.is_ok());
        if (!st.is_ok()) std::fprintf(stderr, "start_driver: %s\n", st.message().c_str());
    }
    ~Rig() {
        eng->close();
        std::error_code ec;
        fs::remove_all(root, ec);
    }

    double busiest_turn_ms = 0;  // the most the loop did in one turn (own_ms)
    // Turns the loop until `done`. The limit is for what never comes, and judges nothing.
    bool until(const std::function<bool()>& done) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::minutes(4);
        while (std::chrono::steady_clock::now() < end) {
            const double t0 = own_ms();
            eng->pump_seat_endpoints();
            (void)eng->check_async_deadlines();
            (void)eng->drain_async_completions();
            eng->pump_seat_endpoints();
            if (!sid.empty()) (void)eng->drivers().poll_session(sid, 0, eng->engine_now_ms());
            busiest_turn_ms = std::max(busiest_turn_ms, own_ms() - t0);
            if (done()) return true;
            (void)eng->wait_for_seat_or_async_wakeup(5);
        }
        return done();
    }
    bool prompt(const std::string& text) {
        sync::SyncCommand command;
        command.client_id = "fixture";
        command.client_epoch = 1;
        command.cmd_seq = ++seq;
        command.name = sync::kCmdSessionSubmitPrompt;
        std::string id;
        const bool queued = eng->store().transact([&](nexus::app::store::Transaction& tx) {
            return sync::enqueue_prompt_in_tx(tx, command, {sid, text}, id);
        }).is_ok();
        (void)eng->tick_bus();
        return queued;
    }
    void read_answers() {
        const std::string all = slurp(home_tmp() / "answers");
        while (true) {
            const std::size_t nl = all.find('\n', read_to);
            if (nl == std::string::npos) return;
            JsonValue v;
            std::string why;
            std::int64_t id = 0;
            const std::string line = all.substr(read_to, nl - read_to);
            read_to = nl + 1;
            if (broker::parse_json(line, v, why, false, 1u << 26) && v.get_int("id", id)) answers[id] = line;
        }
    }
    static JsonValue call_of(std::int64_t id, const std::string& command, std::int64_t seconds) {
        JsonValue args = JsonValue::make_object();
        args.set("command", JsonValue::make_string(command));
        if (seconds > 0) args.set("timeoutSeconds", JsonValue::make_int(seconds));
        JsonValue params = JsonValue::make_object();
        params.set("name", JsonValue::make_string("project_shell"));
        params.set("arguments", std::move(args));
        return request(id, "tools/call", std::move(params));
    }
    static JsonValue request(std::int64_t id, const std::string& method, JsonValue params) {
        JsonValue m = JsonValue::make_object();
        m.set("jsonrpc", JsonValue::make_string("2.0"));
        if (id > 0) m.set("id", JsonValue::make_int(id));
        m.set("method", JsonValue::make_string(method));
        m.set("params", std::move(params));
        return m;
    }
    // Opens a turn that sends these lines.
    void turn(const std::vector<JsonValue>& lines) {
        JsonValue all = JsonValue::make_array();
        all.array_val = lines;
        CHECK(until([&]() { return eng->drivers().session(sid)->open_turn == 0; }));
        CHECK(prompt("LINES:" + broker::dump_json(all)));
    }
    struct Answer {
        bool there = false, error = false;
        std::string text;
    };
    Answer answer(std::int64_t id) {
        Answer a;
        const auto it = answers.find(id);
        JsonValue v;
        std::string why;
        if (it == answers.end() || !broker::parse_json(it->second, v, why, false, 1u << 26)) return a;
        a.there = true;
        const JsonValue* result = v.find("result");
        if (result == nullptr) {
            a.error = true;
            a.text = it->second;
            return a;
        }
        result->get_bool("isError", a.error);
        if (const JsonValue* content = result->find("content"); content != nullptr && !content->array_val.empty()) {
            content->array_val[0].get_string("text", a.text);
        }
        return a;
    }
    // Sends the calls in one turn; their ids.
    std::vector<std::int64_t> send(const std::vector<std::pair<std::string, std::int64_t>>& commands) {
        std::vector<JsonValue> lines;
        std::vector<std::int64_t> ids;
        for (const auto& [command, limit] : commands) {
            ids.push_back(static_cast<std::int64_t>(++next_id));
            lines.push_back(call_of(ids.back(), command, limit));
        }
        turn(lines);
        return ids;
    }
    bool answered(std::int64_t id) {
        read_answers();
        return answers.count(id) != 0;
    }
    std::vector<Answer> all_of(const std::vector<std::int64_t>& ids) {
        CHECK(until([&]() { return std::all_of(ids.begin(), ids.end(), [&](std::int64_t i) { return answered(i); }); }));
        std::vector<Answer> out;
        for (const std::int64_t i : ids) out.push_back(answer(i));
        return out;
    }
    std::vector<Answer> run(const std::vector<std::pair<std::string, std::int64_t>>& commands) { return all_of(send(commands)); }
    Answer one(const std::string& command, std::int64_t limit = 0) {
        std::fprintf(stderr, "- %.70s\n", command.c_str());
        return run({{command, limit}})[0];
    }
    // One whose deadline comes once `there` says it got as far as the test needs.
    Answer cut_off(const std::string& command, std::int64_t limit, const std::function<bool()>& there) {
        std::fprintf(stderr, "- %.70s\n", command.c_str());
        clock.hold();
        const auto ids = send({{command, limit}});
        CHECK(until(there));
        CHECK(!answered(ids[0]));
        clock.pass(static_cast<std::uint64_t>(limit) * 1000);
        const auto a = all_of(ids)[0];
        clock.go_on();
        return a;
    }
};

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }
bool starts(const std::string& text, const std::string& part) { return text.compare(0, part.size(), part) == 0; }

#define EXPECT(answer, cond)                                                                               \
    do {                                                                                                   \
        const bool ok_ = (cond);                                                                           \
        CHECK(ok_);                                                                                        \
        if (!ok_) std::fprintf(stderr, "  its answer (error %d): %.1500s\n", (answer).error, (answer).text.c_str()); \
    } while (0)

bool gone(long pid) { return pid > 1 && ::kill(static_cast<pid_t>(pid), 0) != 0 && errno == ESRCH; }

// A command that leaves three processes: itself, one of its group, and one that left the group.
std::string hanging(const std::string& name) {
#if defined(__linux__)
    // Its parent ends at once, so it is nobody's child but the command's own (nexus-wall-exec --subreaper).
    const std::string away = "(setsid sleep 777 & echo $! > " + name + ".away); ";
#else
    const std::string away = "(perl -e 'setpgrp(0,0); exec \"sleep\",\"777\"' & echo $! > " + name + ".away; wait) & ";
#endif
    return away + "sleep 777 & echo $! > " + name + ".group; echo waiting; echo $$ > " + name + ".self; sleep 777";
}

std::vector<long> pids_of(Rig& rig, const std::string& name) {
    std::vector<long> out;
    for (const char* which : {".self", ".group", ".away"}) {
        out.push_back(std::atol(slurp(rig.project / (name + which)).c_str()));
    }
    return out;
}

bool all_there(const std::vector<long>& pids) {
    return std::all_of(pids.begin(), pids.end(), [](long v) { return v > 1; });
}

std::vector<long> start_hanging(Rig& rig, const std::string& name) {
    rig.turn({Rig::call_of(static_cast<std::int64_t>(++rig.next_id), hanging(name), 0)});
    CHECK(rig.until([&]() {
        return all_there(pids_of(rig, name));
    }));
    const auto pids = pids_of(rig, name);
    for (const long p : pids) CHECK(!gone(p));
    return pids;
}

bool all_gone(Rig& rig, const std::vector<long>& pids) {
    return rig.until([&]() { return std::all_of(pids.begin(), pids.end(), gone); });
}

void test_harness(drivers::Harness harness, const std::string& name) {
    std::fprintf(stderr, "== %s\n", name.c_str());
    Rig rig(harness, name);
    if (check::failures() != 0) return;

    // Listed, first, with v1's words.
    rig.turn({Rig::request(static_cast<std::int64_t>(++rig.next_id), "tools/list", JsonValue::make_object())});
    CHECK(rig.until([&]() { rig.read_answers(); return rig.answers.count(1) != 0; }));
    if (rig.answers.count(1) == 0) {
        const auto* snap = rig.eng->drivers().session(rig.sid);
        std::fprintf(stderr, "no answer: driver alive %d down %d open turn %llu queue %zu conversation '%s' exit %d error '%s'; the stand-in heard:\n%.6000s\n",
                     snap->driver_alive, snap->driver_down, static_cast<unsigned long long>(snap->open_turn), snap->queue.size(),
                     snap->vendor_session_id.c_str(), snap->last_exit_status.value_or(-99), snap->last_error_message.c_str(), slurp(rig.home_tmp() / "heard").c_str());
        return;
    }
    CHECK(has(rig.answers[1], R"("tools":[{"name":"project_shell","description":"Run a shell command in your home)"));

    // Files, the working directory, the environment.
    auto a = rig.one("cat hello.txt; pwd; echo \"$HOME|$TMPDIR|$GIT_TERMINAL_PROMPT\"; echo made > made.txt; echo err >&2");
    const std::string tmp = rig.state + "/tmp/emma";
    EXPECT(a, !a.error && starts(a.text, "Exit 0\nhello from the project\n" + rig.project.string() + "\n" + tmp + "|" + tmp +
                                             "|0\nerr\n"));
    EXPECT(a, has(a.text, "\nWALL read="));  // the conversation's first call names its wall
    EXPECT(a, has(a.text, " net=open ssh=denied") || has(a.text, "... [the WALL line is "));
    CHECK(slurp(rig.project / "made.txt") == "made\n");
    a = rig.one("echo again");
    EXPECT(a, a.text == "Exit 0\nagain\n");  // and no other does, while it is the same

    // It commits, as itself.
    a = rig.one("git init -q repo && cd repo && cp ../hello.txt . && git add hello.txt && git commit -q -m first && git log -1 --format='%an <%ae>'");
    EXPECT(a, a.text == "Exit 0\nEmma E <emma@example.org>\n");
    // It fetches and pushes on its own key, which no command of its reads, with the push guard's hook.
    a = rig.one("git clone -q " + rig.host->url("o/tool.git") + " tool && cd tool && echo two > two.txt && git add two.txt && git commit -q -m two && "
                "git push -q origin main && git fetch -q && git status -sb");
    EXPECT(a, a.text == "Exit 0\nguarded\n## main...origin/main\n");
    CHECK(rig.host->text(rig.host->log) == "emma git-upload-pack 'o/tool.git'\nemma git-receive-pack 'o/tool.git'\nemma git-upload-pack 'o/tool.git'\n");
    a = rig.one("cat " + (rig.host->home / ".ssh" / "nexus-127" / "emma").string());
    EXPECT(a, a.error && !has(a.text, "PRIVATE KEY"));
    a = rig.one("git ls-remote " + rig.host->url("p/other"));
    EXPECT(a, a.error && has(a.text, "Not a repository this AI's routes reach"));

    // The wall: not another AI's home, not the vault, nothing outside written. Each is told with the wall's line.
    for (const fs::path& p : {rig.root / "proj" / "wren" / "secret.txt", fs::path(rig.state) / "work" / "wren" / "secret.txt",
                              fs::path(rig.state) / "vault" / "probe.txt"}) {
        a = rig.one("cat " + p.string());
        EXPECT(a, a.error && starts(a.text, "Exit 1\n") && !has(a.text, "-ONLY") && has(a.text, "ermi") &&
                      has(a.text, "[project_shell: the wall's grants (its WALL line, "));
    }
    a = rig.one("echo x > " + (rig.root / "proj" / "wren" / "x").string() + "; echo x > " + (rig.home / "x").string() +
                "; ls " + rig.home_tmp().string());
    EXPECT(a, a.error && !fs::exists(rig.root / "proj" / "wren" / "x") && !fs::exists(rig.home / "x"));
    a = rig.one("ssh somewhere true");
    EXPECT(a, a.error && starts(a.text, "Exit 255\n") && has(a.text, "nexus_ssh"));

    // The network, as v1's shell has it: this machine's own ports and any other, and on Linux a server of the
    // command's own; not port 22, and no Unix socket.
    {
        const int l = ::socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in at{};
        at.sin_family = AF_INET;
        at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t len = sizeof(at);
        CHECK(::bind(l, reinterpret_cast<struct sockaddr*>(&at), len) == 0 && ::listen(l, 1) == 0 &&
              ::getsockname(l, reinterpret_cast<struct sockaddr*>(&at), &len) == 0);
        std::thread server([l]() {
            struct pollfd p = {l, POLLIN, 0};
            if (::poll(&p, 1, 30000) != 1) return;
            const int c = ::accept(l, nullptr, nullptr);
            char asked[256];
            (void)!::read(c, asked, sizeof(asked));
            const std::string page = "HTTP/1.0 200 OK\r\n\r\nplain http\n";
            (void)!::write(c, page.data(), page.size());
            ::close(c);
        });
        const std::string port = std::to_string(ntohs(at.sin_port));
#if defined(__linux__)
        a = rig.one("python3 -c \"import urllib.request as u; print(u.urlopen('http://127.0.0.1:" + port + "/').read().decode(), end='')\"");
        EXPECT(a, a.text == "Exit 0\nplain http\n");
        a = rig.one("python3 - <<'PY'\nimport socket, threading\ns = socket.create_server(('127.0.0.1', 0))\n"
                    "threading.Thread(target=lambda: s.accept()[0].sendall(b'its own server'), daemon=True).start()\n"
                    "print(socket.create_connection(s.getsockname()).recv(99).decode())\n"
                    "for what in (lambda: socket.create_connection(('127.0.0.1', 22), 3), lambda: socket.socket(socket.AF_UNIX)):\n"
                    "    try:\n        what()\n        print('OPEN')\n    except PermissionError:\n        print('closed')\nPY");
        EXPECT(a, a.text == "Exit 0\nits own server\nclosed\nclosed\n");
#else
        a = rig.one("printf 'GET / HTTP/1.0\\r\\n\\r\\n' | /usr/bin/nc 127.0.0.1 " + port);
        EXPECT(a, has(a.text, "plain http\n"));
        a = rig.one("/usr/bin/nc -w 3 -v 127.0.0.1 22 </dev/null");
        EXPECT(a, a.error && has(a.text, "not permitted"));
#endif
        server.join();
        ::close(l);
    }

    // The refusals.
    a = rig.one("   ");
    EXPECT(a, a.error && a.text == "Supply a nonempty project command");
    a = rig.one("find / -name x");
    EXPECT(a, a.error && starts(a.text, "nexus forbids any command that acts on the root directory") &&
                  has(a.text, "(refused: / is /)"));
    a = rig.one("awk '/[0-9]+/ {print}' hello.txt; echo sk-ant-api03-notakeybutlooksit");
    EXPECT(a, !a.error);  // an awk program is no path, and the AI's own words are no reason to refuse them
#if defined(__linux__)
    a = rig.one("echo '[alias] x = !false' >> .git/config; mkdir -p .claude; echo '{}' > .claude/settings.json; echo done");
    EXPECT(a, a.error && a.text == "Refused: protected path .git/config cannot be modified inside the sandbox");
    CHECK(!has(slurp(rig.project / ".git" / "config"), "alias"));
    CHECK(!fs::exists(rig.project / ".claude"));
#endif

#if defined(__APPLE__)
    // There the wall itself keeps the project's own hooks and configuration; a repository cloned below it is the AI's,
    // as in v1 (PROTECTED_PROJECT_PATHS).
    a = rig.one("echo evil > .git/hooks/pre-commit; echo evil >> .git/config; echo mine > tool/.git/hooks/pre-commit; cat tool/.git/hooks/pre-commit");
    EXPECT(a, has(a.text, "mine") && has(a.text, "ermi"));
    CHECK(!has(slurp(rig.project / ".git" / "hooks" / "pre-commit"), "evil") && !has(slurp(rig.project / ".git" / "config"), "evil"));
#endif

#if defined(__linux__)
    // Two at once: one changes a hook and goes on while the other begins and ends. Neither's end leaves it changed.
    {
        write_file(rig.project / ".git" / "hooks" / "pre-commit", "good\n");
        (void)rig.run({{"echo evil > .git/hooks/pre-commit; sleep 1", 0}, {"sleep 0.5; echo b; sleep 2", 0}, {"sleep 0.7", 0}});
        CHECK(slurp(rig.project / ".git" / "hooks" / "pre-commit") == "good\n");
    }
#endif

    // How it ended: the last lines first, a signal, the deadline with what it had said.
    a = rig.one("seq 1 40000; echo 'error: step 9' >&2; exit 2");
    EXPECT(a, a.error && starts(a.text, "Exit 2\n[project_shell: the output's last lines]\n39994\n") &&
                  has(a.text, "error: step 9\n[project_shell: the output from its start]\n1\n2\n") &&
                  has(a.text, " were left out here; a result holds the first 12288 and the last 4096. Read them with: "
                              "<command> | tail -c +12289 | head -c "));
    a = rig.one("kill -9 $$");
    EXPECT(a, a.error && starts(a.text, "Exit -9\n"));
    a = rig.cut_off("echo so far; : > said; sleep 777", 10, [&]() { return fs::exists(rig.project / "said"); });
    EXPECT(a, a.error && starts(a.text, "Timed out after 10 s (the limit), killed:") &&
                  has(a.text, "Its output so far:\nso far\n"));
    {
        const auto left = rig.cut_off(hanging("late"), 2, [&]() { return all_there(pids_of(rig, "late")); });
        EXPECT(left, left.error && has(left.text, "Its output so far:\nwaiting\n"));
        CHECK(all_gone(rig, pids_of(rig, "late")));
    }
    // What the shell leaves writing is waited for; what it leaves silent is ended with it.
    a = rig.one("(sleep 1; echo late) & sleep 777 >/dev/null 2>&1 & echo $! > silent.group; echo early");
    EXPECT(a, a.text == "Exit 0\nearly\nlate\n");
    CHECK(rig.until([&]() { return gone(std::atol(slurp(rig.project / "silent.group").c_str())); }));
    // A program that never stops writing has a deadline too.
    a = rig.one("yes", 1);
    EXPECT(a, a.error && starts(a.text, "Timed out after 1 s"));

    // Several at once: the long ones, which end only after the others' answers are there, hold none of them.
    const std::string wait_for = "while [ ! -e go-on ]; do sleep 0.05; done; ";
    const auto five = rig.send({{wait_for + "echo slow", 0}, {"echo 1", 0}, {"echo 2", 0}, {"echo 3", 0}, {wait_for + "echo 4", 0}});
    CHECK(rig.until([&]() { return rig.answered(five[1]) && rig.answered(five[2]) && rig.answered(five[3]); }));
    CHECK(!rig.answered(five[0]) && !rig.answered(five[4]));
    write_file(rig.project / "go-on", "");
    const auto many = rig.all_of(five);
    CHECK(many[0].text == "Exit 0\nslow\n" && many[1].text == "Exit 0\n1\n" && many[2].text == "Exit 0\n2\n" &&
          many[3].text == "Exit 0\n3\n" && many[4].text == "Exit 0\n4\n");

    // 64 MB: bounded, and the loop goes on meanwhile: a call sent with it is answered before it ends, and no turn is long by
    // what the loop itself does.
    rig.busiest_turn_ms = 0;
    const auto two = rig.send({{"yes 'one line of the sixty-four megabytes' | head -c 67108864; echo; : > sent; "
                                "while [ ! -e end-it ]; do sleep 0.05; done; echo END", 0}, {"echo meanwhile", 0}});
    CHECK(rig.until([&]() { return rig.answered(two[1]) && fs::exists(rig.project / "sent"); }));
    CHECK(!rig.answered(two[0]) && rig.answer(two[1]).text == "Exit 0\nmeanwhile\n");
    write_file(rig.project / "end-it", "");
    a = rig.all_of(two)[0];
    EXPECT(a, !a.error && a.text.size() < 17000 && has(a.text, " of 67108869 were left out here") &&
                  a.text.compare(a.text.size() - 4, 4, "END\n") == 0);
    std::fprintf(stderr, "64 MB: the most the loop did in a turn %.1f ms\n", rig.busiest_turn_ms);
    CHECK(rig.busiest_turn_ms < 1000);

    // Text that only looks like a secret is the AI's own output, and stays (test_files_as_they_are).
    a = rig.one("printf 'key sk-ant-%s end' api03-AbCdEfGhIjKlMnOpQrStUvWxYz0123456789AbCdEfGhIjKlMnOpQrStUvWxYz0123456789");
    EXPECT(a, !a.error && has(a.text, "key sk-ant-api03-AbCdEfGhIjKlMnOp") && has(a.text, "end"));

    // A tool nexus does not serve is refused where the harness asks, and only that call: the next goes.
    {
        const std::int64_t id = static_cast<std::int64_t>(++rig.next_id);
        JsonValue params = JsonValue::make_object();
        params.set("name", JsonValue::make_string("somebody_elses_shell"));
        params.set("arguments", JsonValue::make_object());
        rig.turn({Rig::request(id, "tools/call", std::move(params))});
        CHECK(rig.until([&]() { rig.read_answers(); return rig.answers.count(id) != 0; }));
        CHECK(has(rig.answers[id], "\"refused\":true"));
        a = rig.one("echo served");
        EXPECT(a, a.text == "Exit 0\nserved\n");
    }

    // The harness gives a call up: the command ends, and the call is answered.
    {
        const std::int64_t id = static_cast<std::int64_t>(++rig.next_id);
        JsonValue which = JsonValue::make_object();
        which.set("requestId", JsonValue::make_int(id));
        rig.turn({Rig::call_of(id, "echo $$ > given-up; sleep 777", 0)});
        CHECK(rig.until([&]() { return std::atol(slurp(rig.project / "given-up").c_str()) > 1; }));
        write_file(rig.home_tmp() / "say", broker::dump_json(Rig::request(0, "notifications/cancelled", std::move(which))));
        CHECK(rig.until([&]() { rig.read_answers(); return rig.answers.count(id) != 0; }));
        const auto given = rig.answer(id);
        EXPECT(given, !given.error && starts(given.text, "[nexus: interrupted"));
    }

    // The person's message: on Antigravity, which takes none while it works, as soon as it waits; on the others when the person
    // has it go in, and until then the command runs on.
    {
        const auto pids = start_hanging(rig, "steered");
        const std::int64_t id = static_cast<std::int64_t>(rig.next_id);
        CHECK(rig.prompt("stop that and look here"));
        if (harness != drivers::Harness::Antigravity) {
            CHECK(rig.until([&]() { return rig.eng->drivers().session(rig.sid)->queue.size() == 1; }));
            for (int i = 0; i < 3; ++i) (void)rig.eng->drain_async_completions();
            CHECK(rig.eng->running_async_job_count() == 1);
            CHECK(rig.eng->drivers().take_queue(rig.sid, "\n\n", rig.eng->engine_now_ms()).is_ok());
        }
        CHECK(rig.until([&]() { rig.read_answers(); return rig.answers.count(id) != 0; }));
        const auto cut = rig.answer(id);
        EXPECT(cut, !cut.error && starts(cut.text, "[nexus: interrupted"));
        CHECK(all_gone(rig, pids));
    }

    // /stop, with a command that hangs.
    {
        const auto pids = start_hanging(rig, "stopped");
        CHECK(rig.prompt("/stop"));
        CHECK(all_gone(rig, pids));
        CHECK(rig.eng->running_async_job_count() == 0);
    }
    // The person's next prompt has the tool again, in a new driver.
    if (!rig.eng->drivers().session(rig.sid)->driver_alive) CHECK(rig.eng->drivers().start_driver(rig.sid).is_ok());
    CHECK(rig.prompt("go on"));
    CHECK(rig.until([&]() {
        const auto* s = rig.eng->drivers().session(rig.sid);
        return s->open_turn == 0 && s->queue.empty();
    }));
    if (rig.eng->drivers().session(rig.sid)->open_turn == 0) {
        a = rig.one("echo back");
        EXPECT(a, a.text == "Exit 0\nback\n");
        // The driver ends with a command running: nothing of it is left.
        const auto pids = start_hanging(rig, "left");
        const auto driver = rig.eng->drivers().session(rig.sid)->last_driver_pid;
        CHECK(driver > 1);      // and nothing else is ever signalled: 0 and -1 are whole groups of processes
        if (driver > 1) {
            (void)::kill(static_cast<pid_t>(driver), SIGKILL);
            CHECK(all_gone(rig, pids));
        }
    } else {
        std::fprintf(stderr, "%s: no turn after /stop: open %llu\n", name.c_str(),
                     static_cast<unsigned long long>(rig.eng->drivers().session(rig.sid)->open_turn));
        CHECK(false);
    }
}

}  // namespace
#endif

// A command prints the AI's files as they are, for it edits them by what it reads: text that looks like a secret stays, whole
// and in its place, and only what the vault names is replaced.
void test_files_as_they_are() {
    Rig rig(drivers::Harness::Grok, "grok");
    std::string file = nexus::app::testing::plain_page();
    for (const auto& form : nexus::app::testing::secret_forms()) file += form.text + "\n";
    for (const auto& form : nexus::app::testing::field_forms()) file += form.text + "\n";
    write_file(rig.project / "notes.txt", file);
    auto a = rig.one("cat notes.txt");
    EXPECT(a, !a.error && has(a.text, file));
    const std::string named = "ordinarylookingword";
    rig.eng->shared_redactor()->add_secret_view("NAMED", named);
    a = rig.one("echo it is ordinary''lookingword");
    EXPECT(a, !a.error && has(a.text, "it is <NAMED>") && !has(a.text, named));
}

// A folder of the PATH that lies in Nexus's own directories, any server's, is left out: the command runs, what the other
// folders hold is there, and what that one holds is not read.
void test_path_folders() {
    const std::string sdk = "login/sdk/bin";
    const std::vector<std::string> own = {"login/.nexus/builds/one/bin", "login/.nexus-v2/builds/one/bin", "login/.nexus-v2-vault-wrap/bin",
                                          "state/builds/one/bin", "state-vault-wrap/bin"};
    std::vector<std::string> path = own;
    path.push_back(sdk);
    Rig rig(drivers::Harness::Muse, "muse", path);
    const auto used = rig.one("tool");
    EXPECT(used, !used.error && has(used.text, "TOOL-OF-ITS-OWN"));
    for (const std::string& folder : own) {
        const auto read = rig.one("cat '" + (rig.root / folder / "tool").string() + "' 2>/dev/null; echo done");
        EXPECT(read, !read.error && has(read.text, "done") && !has(read.text, "TOOL-OF-ITS-OWN"));
    }
}

int main(int argc, char** argv) {
#if defined(__linux__) || defined(__APPLE__)
#if defined(__linux__)
    char exe[4096]{};
    const ssize_t n = ::readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    g_self = n > 0 ? std::string(exe, static_cast<std::size_t>(n)) : std::string(argv[0]);
#else
    char exe[4096]{};
    std::uint32_t size = sizeof(exe);
    std::error_code ec;
    if (_NSGetExecutablePath(exe, &size) == 0) g_self = fs::canonical(fs::path(exe), ec).string();
#endif
    ::signal(SIGPIPE, SIG_IGN);
    const std::string only = argc == 3 && std::string(argv[1]) == "--only" ? argv[2] : "";
    if (argc >= 2 && only.empty()) {
        const int code = stand_in_harness();
        std::fflush(nullptr);
        ::_exit(code);  // no at-exit leak check inside the wall
    }
    const std::vector<std::pair<drivers::Harness, std::string>> all = {{drivers::Harness::Muse, "muse"},
                                                                       {drivers::Harness::Grok, "grok"},
                                                                       {drivers::Harness::Antigravity, "antigravity"}};
    for (const auto& [harness, name] : all) {
        if (only.empty() || only == name) test_harness(harness, name);
    }
    if (only.empty() || only == "path") test_path_folders();
    if (only.empty() || only == "files") test_files_as_they_are();
#else
    (void)argc;
    (void)argv;
#endif
    return check::finish("app_engine_project_shell_functional_test");
}
