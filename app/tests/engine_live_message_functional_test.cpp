// Functional (the engine, its own workers and real processes; ssh and gh are stand-ins, and nothing leaves this machine):
// the person has a message go in while a Codex AI is in a nexus_ssh or a nexus_github call (app/engine/live_calls.h).
// The call is answered at once with v1's sentence, the turn is not stopped, and the message opens the next one. The
// stand-in ssh runs what it is given in a directory of the test's, so nexus_ssh's own job script runs there: the command is
// started once, outlives the call, and is waited for by the job the answer named. Every wait is bounded. POSIX only.
#include "app/broker/project_shell.h"
#include "app/broker/ssh_github.h"
#include "app/engine/engine.h"
#include "app/engine/walled_runner.h"
#include "core/platform/platform.h"
#include "nexus/vault/vault.h"
#include "tests/check.h"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include <sys/stat.h>

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace broker = nexus::app::broker;
namespace drivers = nexus::app::drivers;
namespace cp = nexus::core::platform;

namespace {

void put(const fs::path& p, const std::string& text, mode_t mode = 0600) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream(p, std::ios::binary | std::ios::trunc) << text;
    CHECK(::chmod(p.c_str(), mode) == 0);
}
std::string text_of(const fs::path& p) {
    std::ostringstream out;
    out << std::ifstream(p, std::ios::binary).rdbuf();
    return out.str();
}
bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

class Registry final : public broker::ProcessRunner {
public:
    broker::CommandOutput run(const broker::CommandSpec& spec, int, std::string_view) override {
        broker::CommandOutput out;
        out.exit_code = 0;
        if (spec.program == "/usr/bin/ssh") out.stdout_text = "ssh-ed25519\n";
        else out.stdout_text = R"({"items":[{"fields":{"name":"bench1","address":"192.0.2.9","os":"linux"}}]})";
        return out;
    }
};

class NoWall final : public engine::SeatWallBuilder {
public:
    cp::Status wrap_seat_argv(const engine::SeatWallRequest&, std::vector<std::string>&, std::vector<std::string>&,
                              std::vector<int>&) const override {
        return {};
    }
    cp::Status wrap_broker_argv(const engine::BrokerWallRequest&, std::vector<std::string>&, std::vector<std::string>&,
                                std::vector<int>&) const override {
        return {};
    }
};

// The runs as they are, with the stand-ins where ssh and gh were.
class StandIns final : public engine::WalledProcessBackend {
public:
    std::string bin;
    std::shared_ptr<engine::WalledProcessBackend> real = engine::make_os_walled_process_backend();
    cp::Status execute(const engine::WalledPreparedSpawn& prepared,
                       const std::vector<std::pair<std::string, nexus::app::vault::SecretBytes>>& secrets,
                       std::uint64_t deadline_ms, const std::atomic<bool>& cancel, const engine::WalledBackendCallbacks& cb,
                       engine::WalledBackendOutcome& out) override {
        engine::WalledPreparedSpawn mine = prepared;
        for (std::string& a : mine.argv) {
            if (a == "/usr/bin/ssh") a = bin + "/ssh";
            else if (a == broker::resolve_github_program({})) a = bin + "/gh";
        }
        return real->execute(mine, secrets, deadline_ms, cancel, cb, out);
    }
};

// Codex's app-server, as much of it as a turn needs.
class Codex final : public drivers::MockProcessHost {
public:
    std::vector<std::string> lines;
    int turns = 0;
    Codex() {
        set_reply_handler([this](std::string_view line) {
            lines.emplace_back(line);
            broker::JsonValue msg;
            std::string why, method;
            if (!broker::parse_json(line, msg, why) || msg.find("id") == nullptr || !msg.get_string("method", method)) {
                return std::vector<std::string>{};
            }
            std::string result = "{}";
            if (method == "account/read") result = R"({"account":{"type":"chatgpt","planType":"plus"}})";
            if (method == "thread/start" || method == "thread/resume") result = R"({"thread":{"id":"root"}})";
            if (method == "turn/start") result = R"({"turn":{"id":"t)" + std::to_string(++turns) + R"("}})";
            return std::vector<std::string>{"{\"id\":" + broker::dump_json(*msg.find("id")) + ",\"result\":" + result + "}"};
        });
    }
    int sent(const std::string& words) const {
        int n = 0;
        for (const std::string& l : lines) n += has(l, words) ? 1 : 0;
        return n;
    }
};

struct Rig {
    fs::path base, machine;
    std::shared_ptr<StandIns> backend = std::make_shared<StandIns>();
    NoWall wall;
    Codex codex;
    std::unique_ptr<engine::UnifiedServerEngine> eng;
    std::string tab;
    int id = 0;

    explicit Rig(const std::string& name)
        : base(fs::current_path() / ("live_" + name + "_" + std::to_string(cp::current_process_id()))) {
        (void)cp::remove_tree(base.string());
        const fs::path state = base / "state", bin = base / "bin";
        machine = base / "machine";
        std::error_code ec;
        for (const fs::path& dir : {state, bin, machine}) fs::create_directories(dir, ec);
        for (const fs::path& dir : {base, state}) CHECK(::chmod(dir.c_str(), 0700) == 0);
        for (const char* p : {"codex", "nexus-wall-exec"}) put(bin / p, "#!/bin/sh\nexit 0\n", 0700);
        const std::string m = machine.string();
        put(bin / "ssh", "#!/bin/sh\necho call >> " + m + "/calls\nfor last; do :; done\ncd " + m + " || exit 255\n" +
                             "HOME=" + m + " PATH=/usr/bin:/bin:/usr/sbin:/sbin exec /bin/sh -c \"$last\"\n", 0700);
        put(bin / "gh", "#!/bin/sh\necho call >> " + m + "/calls\necho $$ > " + m + "/gh.pid\nexec sleep 777\n", 0700);
        put(state / "nexus-config" / "driver-launch.json",
            R"({"version":1,"binaries":{"codex":")" + (bin / "codex").string() + "\"}}");
        put(state / "nexus-config" / "accounts.json",
            R"({"version":3,"owner":"pat","workspace_org":"robotgamedevelopers","accounts":[{"name":"c","provider":"codex","billing":"subscription"}]})");
        put(state / "nexus-config" / "ais.json", R"({"version":2,"ais":[{"name":"bo","accounts":["c"],"admin":true}]})");
        put(state / "nexus-config" / "nova-registry.json", R"({"dsn":"postgres://reader@db.fixture.test/fleet"})");
        put(state / "harness-accounts" / "codex" / "bo" / "c" / ".codex" / "auth.json", "{\"made\":\"up\"}");
        put(base / "home" / ".ssh" / "nexus-ai-login" / "bo-pq", "fixture-login-key-of-bo\n");
        put(base / "home" / ".ssh" / "nova-fleet.known_hosts", "bench1 ssh-ed25519 AAAAfixture\n");

        backend->bin = bin.string();
        engine::EngineConfig cfg;
        cfg.state_dir = state.string();
        cfg.repo_root = NEXUS_REPO_ROOT;
        cfg.game_dir = NEXUS_REPO_ROOT;
        cfg.nova_bin_dir = "/fake/nova/bin";
        cfg.ssh_home_override = (base / "home").string();
        cfg.wall_exec_bin = (bin / "nexus-wall-exec").string();
        cfg.driver_process_host_override = &codex;
        cfg.allow_window_prompt = [](const std::string&, const std::string&) { return true; };
        cfg.fleet_registry_runner_override = std::make_shared<Registry>();
        cfg.walled_process_backend_override = backend;
        cfg.seat_wall_builder_override = &wall;
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        const cp::Status opened = eng->open();
        if (!opened.ok()) std::fprintf(stderr, "open: %s\n", opened.what.c_str());
        CHECK(opened.ok());
        if (!opened.ok()) return;
        nexus::app::vault::PqIdentity server;
        CHECK(eng->vault().load_local_identity("server", server).ok());
        CHECK(eng->vault().accept_secret("server", "GH_TOKEN", nexus::app::vault::SecretBytes(std::string_view("made-up-token-of-the-fixture")), server).ok());
        tab = eng->drivers().session_ids().front();
        CHECK(eng->drivers().session(tab)->config.harness == drivers::Harness::Codex);
    }
    ~Rig() {
        put(machine / "go", "");  // a command still there ends
        if (eng) eng->close();
        (void)cp::remove_tree(base.string());
    }

    const drivers::SessionSnapshot& snap() { return *eng->drivers().session(tab); }
    bool until(const std::function<bool()>& done, int ms = 20000) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        do {
            (void)eng->tick_bus();
            (void)eng->check_async_deadlines();
            (void)eng->drain_async_completions();
            (void)eng->drivers().poll_session(tab, 0, eng->engine_now_ms());
            if (done()) return true;
            eng->wait_for_async_wakeup(10);
        } while (std::chrono::steady_clock::now() < end);
        return done();
    }
    void send(const std::string& words) {
        CHECK(eng->drivers().submit_prompt(tab, words, nullptr, false, eng->engine_now_ms()).is_ok());
    }
    // What the person types, as a window sends it.
    nexus::app::store::Status typed(nexus::app::store::Transaction& tx, const std::string& words) {
        nexus::app::sync::SyncCommand command;
        command.client_id = "fixture";
        command.client_epoch = 1;
        command.cmd_seq = ++typed_;
        command.name = nexus::app::sync::kCmdSessionSubmitPrompt;
        std::string made;
        return nexus::app::sync::enqueue_prompt_in_tx(tx, command, {tab, words}, made);
    }
    std::uint64_t typed_ = 0;
    void say(const std::string& line) { codex.enqueue_stdout_all(line); }

    // One tool call, asked at the endpoint Codex was given.
    std::shared_ptr<std::string> ask(const std::string& tool, const std::string& args) {
        auto answer = std::make_shared<std::string>();
        ++id;
        const std::string now = eng->seat_endpoints()->send_virtual_request(
            tab, /*is_child=*/false, R"({"jsonrpc":"2.0","id":)" + std::to_string(id) + R"(,"method":"tools/call","params":{"name":")" + tool +
                      R"(","arguments":)" + args + "}}",
            [answer](std::string late) { *answer = std::move(late); });
        if (!now.empty()) *answer = now;
        return answer;
    }
    static std::string words(const std::string& reply, bool& is_error) {
        broker::JsonValue doc;
        std::string why, text;
        is_error = true;
        if (!broker::parse_json(reply, doc, why) || doc.find("result") == nullptr) return reply;
        doc.find("result")->get_bool("isError", is_error);
        if (const auto* content = doc.find("result")->find("content"); content != nullptr && !content->array_val.empty()) {
            content->array_val[0].get_string("text", text);
        }
        return text;
    }
    void item(const char* method) {
        say(std::string(R"({"method":")") + method +
            R"(","params":{"threadId":"root","turnId":"t1","item":{"type":"mcpToolCall","id":"call_1","server":"nexus","tool":"a"}}})");
    }

    // A turn that goes into `tool`, up to its command (`running`); the message typed, which ends nothing, and gone in. The
    // call's words; then the turn ends, and the message is the next one's.
    std::string interrupted(const std::string& tool, const std::string& args, const std::function<bool()>& running) {
        send("work");
        CHECK(until([&] { return codex.turns == 1 && snap().open_turn != 0; }));
        say(R"({"method":"turn/started","params":{"threadId":"root","turn":{"id":"t1"}}})");
        item("item/started");
        const auto answer = ask(tool, args);
        CHECK(until([&] { return running() || !answer->empty(); }));
        (void)until([] { return false; }, 500);  // what the machine said has come
        if (!answer->empty()) std::fprintf(stderr, "%s was answered: %s\n", tool.c_str(), answer->c_str());
        CHECK(answer->empty());
        const std::uint64_t turn = snap().open_turn;
        send("look here");
        (void)until([] { return false; }, 200);
        CHECK(answer->empty() && snap().queue.size() == 1);

        CHECK(eng->drivers().take_queue(tab, "\n\n", eng->engine_now_ms()).is_ok());
        CHECK(until([&] { return !answer->empty(); }, 5000));
        CHECK(snap().open_turn == turn && codex.sent("turn/interrupt") == 0 && codex.turns == 1);
        item("item/completed");
        say(R"({"method":"turn/completed","params":{"threadId":"root","turn":{"id":"t1","status":"completed"}}})");
        CHECK(until([&] { return codex.turns == 2; }));
        CHECK(codex.sent("look here") == 1 && codex.sent("turn/interrupt") == 0 && snap().queue.empty());
        bool is_error = true;
        const std::string said = words(*answer, is_error);
        CHECK(!is_error);
        return said;
    }
};

void test_nexus_ssh() {
    Rig rig("ssh");
    if (rig.tab.empty()) return;
    const std::string m = rig.machine.string();
    const std::string said = rig.interrupted(
        "nexus_ssh",
        R"({"action":"run","host":"bench1","timeoutSeconds":3600,"command":"echo ran >> )" + m + "/starts; while [ ! -e " + m +
            R"(/go ]; do sleep 0.05; done; echo finished"})",
        [&] { return !text_of(rig.machine / "starts").empty(); });
    const std::string head = std::string(broker::kProjectShellInterrupted) + "\n(remote nexus_ssh job ";
    if (said.rfind(head, 0) != 0) std::fprintf(stderr, "said: %s\n", said.c_str());
    CHECK(said.rfind(head, 0) == 0);
    const std::string job = said.substr(std::min(head.size(), said.size()), 16);
    CHECK(said == head + job + " on bench1 continues running in the background)\nWait for it with nexus_ssh action wait, host bench1, job " +
                      job + " (timeoutSeconds 0 only looks; any length, no upper limit). Nothing was stopped.");
    CHECK(text_of(rig.machine / "calls") == "call\n" && text_of(rig.machine / "starts") == "ran\n");

    const auto ended = [&](const std::string& tool, const std::string& args) {
        const auto answer = rig.ask(tool, args);
        CHECK(rig.until([&] { return !answer->empty(); }));
        bool is_error = false;
        return Rig::words(*answer, is_error);
    };
    CHECK(!has(ended("nexus_own", R"({"action":"list"})"), job));  // not on the ledger, as in v1
    const std::string look = R"({"action":"wait","host":"bench1","job":")" + job + R"(","timeoutSeconds":)";
    CHECK(has(ended("nexus_ssh", look + "0}"), "Still running on bench1 as job " + job));
    put(rig.machine / "go", "");
    CHECK(ended("nexus_ssh", look + "20}") == "Exit 0\nfinished\n");
    CHECK(text_of(rig.machine / "starts") == "ran\n");

    // Its driver goes while it waits for another: no one is told of that job, which runs on, so it is on the ledger.
    std::error_code ec;
    fs::remove(rig.machine / "go", ec);
    const auto lost = rig.ask("nexus_ssh", R"({"action":"run","host":"bench1","timeoutSeconds":3600,"command":"echo ran >> )" + m +
                                               "/second; while [ ! -e " + m + R"(/go ]; do sleep 0.05; done"})");
    CHECK(rig.until([&] { return !text_of(rig.machine / "second").empty(); }));
    rig.eng->seat_endpoints()->release(rig.tab, /*is_child=*/false);
    (void)rig.until([] { return false; }, 300);
    CHECK(lost->empty());
    std::string kept;
    const std::string now = rig.eng->handle_rpc_async(
        "bo", R"({"jsonrpc":"2.0","id":900,"method":"tools/call","params":{"name":"nexus_own","arguments":{"action":"list"}}})",
        rig.eng->open_async_connection(901), [&kept](std::string late) { kept = std::move(late); });
    kept = now.empty() ? kept : now;
    CHECK(has(kept, " on bench1: echo ran") && !has(kept, job));
}

// The person's /stop, the real one: the bus has the AI stopped, its declarations go, its jobs end. A job on a machine runs on and
// is on no ledger, whichever of the stop and the close of its connection came first, whether or not the person's next prompt
// came before the loop took what they left, and when the harness gives up, after all that, a call that a message had ended.
void test_a_stop_forgets() {
    // s: /stop, c: the connection closes, p: the person's prompt, m: a message goes in and is answered, g: the harness gives up
    for (const std::string order : {"sc", "cs", "spc", "scp", "csp", "mspg"}) {
        Rig rig("stop_" + order);
        if (rig.tab.empty()) return;
        const std::string m = rig.machine.string();
        rig.send("work");
        CHECK(rig.until([&] { return rig.codex.turns == 1 && rig.snap().open_turn != 0; }));
        rig.say(R"({"method":"turn/started","params":{"threadId":"root","turn":{"id":"t1"}}})");
        rig.item("item/started");
        const auto answer = rig.ask("nexus_ssh", R"({"action":"run","host":"bench1","timeoutSeconds":3600,"command":"echo ran >> )" + m +
                                                     "/starts; while [ ! -e " + m + R"(/go ]; do sleep 0.05; done; echo over >> )" + m + R"(/ends"})");
        CHECK(rig.until([&] { return !text_of(rig.machine / "starts").empty(); }));
        (void)rig.until([] { return false; }, 300);
        CHECK(answer->empty());
        for (const char what : order) {
            if (what == 's') {
                CHECK(rig.eng->store().transact([&](nexus::app::store::Transaction& tx) { return rig.typed(tx, "/stop"); }).is_ok());
                (void)rig.eng->tick_bus();
                CHECK(rig.eng->bus().stopped("bo"));
            }
            if (what == 'c') rig.eng->seat_endpoints()->release(rig.tab, /*is_child=*/false);
            if (what == 'p') {
                CHECK(rig.eng->store().transact([&](nexus::app::store::Transaction& tx) { return rig.typed(tx, "go on"); }).is_ok());
                (void)rig.eng->tick_bus();
                CHECK(!rig.eng->bus().stopped("bo"));
            }
            if (what == 'm') {
                rig.send("look here");
                CHECK(rig.eng->drivers().take_queue(rig.tab, "\n\n", rig.eng->engine_now_ms()).is_ok());
                CHECK(rig.until([&] { return !answer->empty(); }, 5000));
            }
            if (what == 'g') {
                (void)rig.eng->seat_endpoints()->send_virtual_request(
                    rig.tab, false, R"({"jsonrpc":"2.0","method":"notifications/cancelled","params":{"requestId":)" + std::to_string(rig.id) + "}}",
                    [](std::string) {});
            }
        }
        (void)rig.until([] { return false; }, 300);
        const bool none = rig.eng->owned_ledger().entries().empty();
        if (!none) std::fprintf(stderr, "%s: a stopped AI's job is on its ledger\n", order.c_str());
        CHECK(none);
        CHECK(text_of(rig.machine / "starts") == "ran\n" && text_of(rig.machine / "ends").empty());
        put(rig.machine / "go", "");
        CHECK(rig.until([&] { return text_of(rig.machine / "ends") == "over\n"; }));  // it ran on
    }
}

void test_nexus_github() {
    Rig rig("gh");
    if (rig.tab.empty()) return;
    long pid = 0;
    const std::string said = rig.interrupted("nexus_github", R"({"args":["run","watch","42","--repo","robotgamedevelopers/nexus"]})",
                                             [&] { return (pid = std::atol(text_of(rig.machine / "gh.pid").c_str())) > 1; });
    if (said != broker::kProjectShellInterrupted) std::fprintf(stderr, "said: %s\n", said.c_str());
    CHECK(said == broker::kProjectShellInterrupted);
    CHECK(text_of(rig.machine / "calls") == "call\n");
    CHECK(pid > 1 && rig.until([&] { return ::kill(static_cast<pid_t>(pid), 0) != 0 && errno == ESRCH; }));
}

}  // namespace

int main() {
    test_nexus_ssh();
    test_nexus_github();
    test_a_stop_forgets();
    return check::finish("app_engine_live_message_functional_test");
}
