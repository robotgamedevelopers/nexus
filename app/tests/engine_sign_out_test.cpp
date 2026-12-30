// /logout's server act for nexus v2: the person's conversation signs its account out.
//
// v1.0.80: docs/accounts.md "To clear an existing nexus login, open the AI tab, type `/logout` ... and confirm";
// docs/policy.md "The sign-out removes the selected nexus login and returns the AI tab to its sign-in card. An active
// turn or browser sign-in must finish first." The server act alone (the window's ask-first is another change): a real
// server engine and a real window engine, made-up programs only (never a real secret, real sign-in, or live state).
// Driven at the engine's own call, secrets_->sign_out, as the window's /logout will once its question is answered.
#include "desktop_test_harness.h"

#include "app/engine/secret_service.h"
#include "app/engine/window_secrets.h"
#include "app/migration/handover.h"
#include "app/migration/v1_json.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace nexus::app;
using test::Desktop;
using test::require;
namespace ci = nexus::core::interface;

const std::string kSecret = "fakeRt8vQmTrXw4kGdHbN2pL7cJ9sZ1";
const std::string kToken = "sk-ant-oat01-fakeTkZq8wX3cV6bN9mA2sD5fG7hJ1kL4pO0iU" + std::string(55, 'q') + "AA";
const std::string kCallback = "https://claude.com/cai/oauth/authorize?redirect_uri=http%3A%2F%2Flocalhost%3A54545%2Fcallback&state=fakeState";
const std::string kCodex = R"({"auth_mode":"chatgpt","tokens":{"id_token":"a.b.c","access_token":"x","refresh_token":")" + kSecret + "\"}}";

std::string read(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string fetch(const std::string& url) {
    const std::size_t slash = url.find('/', 7);
    const std::string host = url.substr(7, slash - 7);
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    at.sin_port = htons(static_cast<std::uint16_t>(std::stoi(host.substr(host.find(':') + 1))));
    std::string out;
    if (::connect(fd, reinterpret_cast<const struct sockaddr*>(&at), sizeof at) == 0) {
        const std::string request = "GET " + url.substr(slash) + " HTTP/1.1\r\nHost: " + host + "\r\n\r\n";
        (void)!::write(fd, request.data(), request.size());
        char buf[4096];
        for (ssize_t n = 0; (n = ::read(fd, buf, sizeof buf)) > 0;) out.append(buf, static_cast<std::size_t>(n));
    }
    ::close(fd);
    return out;
}
struct Rig {
    fs::path base;
    fs::path state;
    std::string provider;
    test::PerSessionMockHost host{[](const std::string&, std::string_view) { return std::vector<std::string>{}; }};
    bus::ManualClock clock{1'700'000'000'000ULL};
    engine::EngineConfig config;
    std::vector<std::string> pages;
    std::unique_ptr<engine::UnifiedServerEngine> server;
    std::unique_ptr<Desktop> desktop;

    Rig(const std::string& name, std::string provider_name, const std::string& signs_in, const std::string& repo_root,
        const std::string& email = {}, bool real_driver = false)
        : provider(std::move(provider_name)) {
        base = fs::canonical(fs::current_path()) / name;
        fs::remove_all(base);
        state = base / "state";
        fs::create_directories(state / "nexus-config");
        fs::create_directories(base / "bin");
        fs::permissions(state, fs::perms::owner_all);
        const std::string one = "{\"name\":\"acct-one\",\"provider\":\"" + provider +
                                  "\",\"billing\":\"subscription\"" + (email.empty() ? "" : ",\"email\":\"" + email + "\"") + "}";
        test::write_fixture(state / "nexus-config/accounts.json",
                            "{\"version\":3,\"owner\":\"pat\",\"accounts\":[" + one +
                                ",{\"name\":\"acct-two\",\"provider\":\"" + provider +
                                "\",\"billing\":\"subscription\"},{\"name\":\"acct-main\",\"provider\":\"claude\",\"billing\":\"subscription\"}]}");
        test::write_fixture(state / "nexus-config/ais.json",
                            R"({"version":2,"ais":[{"name":"alpha","accounts":["acct-one","acct-two"],"default":"acct-one","admin":true},)"
                            R"({"name":"beta","accounts":["acct-one"]}]})");
        const fs::path program = base / "bin" / provider;
        test::write_fixture(state / "not-yours", "x");
        test::write_fixture(program,
            "#!/bin/sh\numask 077\nstate='" + state.string() + "'\n"
            "no() { echo \"REACHED $1\"; exit 77; }\n"
            "if [ \"$1\" != auth ] || [ \"$2\" != status ]; then\n"
            "(cat \"$state/not-yours\") >/dev/null 2>&1 && no server-file\n"
            "(cat \"$state/nexus-config/accounts.json\") >/dev/null 2>&1 && no config\n"
            "(echo x > \"$state/harness/" + provider + "/alpha/planted\") 2>/dev/null && no home\n"
            "(echo x > \"$state/work/alpha/planted\") 2>/dev/null && no work\n"
            "(echo x > \"$state/tmp/alpha/planted\") 2>/dev/null && no tmp\n"
            "(echo x > /tmp/nexus-sign-in-planted) 2>/dev/null && no shared-tmp\n"
            "(ls \"$state/harness\") >/dev/null 2>&1 && no homes\n"
            "case \":$PATH:\" in *:/not/for/it:*) no a-place-of-the-persons;; *:/usr/local/lib/of-the-server:*) ;; *) no none-of-the-servers-path;; esac\n"
            "fi\n" + signs_in + "\n");
        fs::permissions(program, fs::perms::owner_all);
        test::write_fixture(state / "nexus-config/driver-launch.json",
                            R"({"version":1,"binaries":{")" + provider + "\":\"" + program.string() + "\"}}");
        config.state_dir = state.string();
        config.game_dir = repo_root;
        config.day1_bridge_nova_clis = false;
        config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8d7";
        config.clock_override = &clock;
        config.driver_process_host_override = &host;
        config.local_roster_window = true;
        config.login_reaches_drivers = true;
        config.open_url = [this](const std::string& url) {
            pages.push_back(url);
            return true;
        };
        server = std::make_unique<engine::UnifiedServerEngine>(config);
        const auto opened = server->open();
        if (!opened.ok()) throw std::runtime_error("server: " + opened.what);
        for (const std::string& sid : server->drivers().session_ids()) {
            if (real_driver) break;
            auto cfg = server->drivers().session(sid)->config;
            cfg.harness = drivers::Harness::Mock;
            require(server->drivers().create_or_update_session(std::move(cfg)).is_ok(), "a mock driver");
        }
        desktop = std::make_unique<Desktop>(*server, config);
    }
    ~Rig() {
        desktop.reset();
        if (server) server->close();
        std::error_code ec;
        fs::remove_all(base, ec);
    }

    const drivers::SessionSnapshot& session(const char* ai) const {
        for (const std::string& sid : server->drivers().session_ids()) {
            const auto* s = server->drivers().session(sid);
            if (s->config.ai_name == ai) return *s;
        }
        throw std::runtime_error("no session");
    }
    template <class Pred> void until(Pred&& pred, const char* what) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!pred()) {
            if (std::chrono::steady_clock::now() > end) {
                throw std::runtime_error(std::string("never came: ") + what + "; the window: " + desktop->window().secrets()->facts_json());
            }
            desktop->pump(1);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    void refuse() {
        const std::string sid = session("alpha").config.session_id;
        std::uint64_t turn = 0;
        require(server->drivers().submit_prompt(sid, "first", &turn, false, clock.now_ms()).is_ok() && turn != 0, "a turn");
        require(server->drivers().submit_prompt(sid, "second", nullptr, false, clock.now_ms()).is_ok(), "a prompt that waits");
        drivers::proto::Error e;
        e.turn = turn;
        e.code = drivers::proto::ErrorCode::NoCredential;
        e.cause = "sign in required";
        host.enqueue_stdout("alpha", drivers::proto::encode_driver_message(e));
        until([&] { return session("alpha").sign_in_held; }, "the hold");
        until([&] { return offered(); }, "the offer");
    }
    void key(std::uint32_t sym) {
        ci::Input in;
        in.kind = ci::InputKind::key_down;
        in.key_sym = sym;
        desktop->window().route_input(in);
    }
    // Enter on the typed /logout, then Enter on its question: the window asks first, naming the account.
    void logout_through_its_question(const char* tab_name) {
        const auto tab = desktop->tab(tab_name);
        desktop->type_and_submit(tab, "/logout");
        desktop->pump(4);
        key(13);
        desktop->pump(4);
    }
    void press() {
        const auto tab = desktop->tab("alpha");
        desktop->select(tab);
        desktop->window().secrets()->sign_in(tab.session_id, "acct-one", provider);
    }
    std::string vault(const std::string& seat, const std::string& account, const std::string& what) {
        vault::PqIdentity id;
        vault::SecretBytes out;
        if (!server->vault().load_local_identity(seat, id).ok() ||
            !server->vault().unwrap_secret({}, seat, migration::canonical_vault_secret_name(account, what), id, out).ok()) {
            return "(none)";
        }
        return std::string(out.view_utf8());
    }
    bool offered() { return desktop->window().secrets()->facts_json().find("\"sign_ins\":[]") == std::string::npos; }
    void released() {
        until([&] { return !session("alpha").sign_in_held; }, "the release");
    }
    void run_held() {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        for (;;) {
            if (session("alpha").queue.empty() && session("alpha").open_turn == 0) break;
            if (std::chrono::steady_clock::now() > end) throw std::runtime_error("the held prompts never ran out");
            if (session("alpha").open_turn != 0) {
                drivers::proto::Done done;
                done.turn = session("alpha").open_turn;
                done.outcome = drivers::proto::Outcome::Ok;
                host.enqueue_stdout("alpha", drivers::proto::encode_driver_message(done));
            }
            desktop->pump(1);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    void sign_out() {
        server->secrets()->sign_out(session("alpha").config.session_id);
        for (int i = 0; i < 4; ++i) desktop->pump(1);
    }
    bool transcript_says(std::uint64_t session_id, const std::string& words) {
        const auto* t = desktop->transcript(session_id);
        if (t == nullptr) return false;
        for (const auto& e : t->committed_entries()) {
            if (e.text.find(words) != std::string::npos) return true;
        }
        return false;
    }
};
// A codex login, signed in through the browser page, then /logout: the login is gone, the idle driver is retired,
// the conversation keeps its account, and the sign-in is offered for the same account again (v1.0.80
// docs/accounts.md "/logout").
void codex(const std::string& root) {
    Rig r("engine-sign-out-codex", "codex",
          "[ \"$1 $2\" = 'login -c' ] || no arguments\n[ \"$CODEX_HOME\" = \"$HOME/.codex\" ] || no home-variable\n"
          "echo 'https://auth.openai.com/oauth/authorize?client_id=fake&redirect_uri=http%3A%2F%2Flocalhost%3A1455%2Fauth%2Fcallback'\n"
          "sleep 0.3; printf '%s' '" + kCodex + "' > \"$CODEX_HOME/auth.json\"", root);
    r.refuse();
    r.press();
    r.until([&] { return r.pages.size() == 1; }, "the page");
    require(r.pages[0].rfind("http://127.0.0.1:", 0) == 0, "the private page, on this machine");
    require(fetch(r.pages[0]).find("Sign in to Codex") != std::string::npos, "its words are the game's");
    r.released();
    const fs::path login = r.state / "harness/codex/alpha/.codex/auth.json";
    require(read(login) == kCodex, "the login is in the home of the AI that was refused");
    require(!r.offered(), "and nothing more is asked");
    r.run_held();
    require(r.session("alpha").driver_alive, "an idle driver runs on the login");
    r.sign_out();
    r.until([&] { return !fs::exists(login); }, "the login is gone");
    require(r.session("alpha").config.account == "acct-one", "the conversation keeps its binding");
    require(r.server->secrets()->hub().signed_in().count("acct-one") == 0, "the account is signed out");
    require(r.server->drivers().account_signed_out("acct-one"), "and its starts wait for a sign-in");
    r.until([&] { return r.offered(); }, "the sign-in is offered for the same account again");
    // The retirement closes the driver's input; the exit path reaps it after the grace, on the engine's polls.
    // The retirement closes the driver's input; the exit path reaps it after the grace, on the engine's
    // polls. The grace is by the engine's clock, so move it while waiting.
    const auto retire_end = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    for (;;) {
        if (!r.session("alpha").driver_alive && !r.host.seat_alive("alpha")) break;
        if (std::chrono::steady_clock::now() > retire_end) {
            throw std::runtime_error("the idle driver is retired; the store: " +
                                     test::stored_session_bytes(*r.server, r.session("alpha").config.session_id));
        }
        r.clock.advance(1000);
        r.desktop->pump(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

// A claude login lives in the server's vault seat: /logout takes it out of there too.
void claude(const std::string& root) {
    Rig r("engine-sign-out-claude", "claude",
          "[ \"$1\" = setup-token ] || no arguments\nopen '" + kCallback + "' || no opener\nprintf '%s\\r\\n' '" + kToken + "'", root);
    r.refuse();
    r.press();
    r.released();
    require(r.pages.empty(), "no page for a pasted token");
    require(r.vault("server", "acct-one", "oauth-token") == kToken, "the login is in the server's seat");
    require(!r.offered(), "and nothing more is asked");
    r.run_held();
    require(r.session("alpha").driver_alive, "an idle driver runs on the login");
    r.sign_out();
    r.until([&] { return r.vault("server", "acct-one", "oauth-token") == "(none)"; }, "the login is gone");
    require(r.session("alpha").config.account == "acct-one", "the conversation keeps its binding");
    require(r.server->secrets()->hub().signed_in().count("acct-one") == 0, "the account is signed out");
    require(r.server->drivers().account_signed_out("acct-one"), "and its starts wait for a sign-in");
    r.until([&] { return r.offered(); }, "the sign-in is offered for the same account again");
    // The retirement closes the driver's input; the exit path reaps it after the grace, on the engine's polls.
    // The retirement closes the driver's input; the exit path reaps it after the grace, on the engine's
    // polls. The grace is by the engine's clock, so move it while waiting.
    const auto retire_end = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    for (;;) {
        if (!r.session("alpha").driver_alive && !r.host.seat_alive("alpha")) break;
        if (std::chrono::steady_clock::now() > retire_end) {
            throw std::runtime_error("the idle driver is retired; the store: " +
                                     test::stored_session_bytes(*r.server, r.session("alpha").config.session_id));
        }
        r.clock.advance(1000);
        r.desktop->pump(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

// An active turn must finish first (v1.0.80 docs/policy.md): /logout during one says so and keeps the login.
void open_turn(const std::string& root) {
    Rig r("engine-sign-out-open-turn", "codex",
          "[ \"$1 $2\" = 'login -c' ] || no arguments\n[ \"$CODEX_HOME\" = \"$HOME/.codex\" ] || no home-variable\n"
          "echo 'https://auth.openai.com/oauth/authorize?client_id=fake&redirect_uri=http%3A%2F%2Flocalhost%3A1455%2Fauth%2Fcallback'\n"
          "sleep 0.3; printf '%s' '" + kCodex + "' > \"$CODEX_HOME/auth.json\"", root);
    r.refuse();
    r.press();
    r.until([&] { return r.pages.size() == 1; }, "the page");
    require(fetch(r.pages[0]).find("Sign in to Codex") != std::string::npos, "its words are the game's");
    r.released();
    const fs::path login = r.state / "harness/codex/alpha/.codex/auth.json";
    require(read(login) == kCodex, "the login is in the home of the AI that was refused");
    r.until([&] { return r.session("alpha").open_turn != 0; }, "a turn runs on the login");
    r.sign_out();
    for (int i = 0; i < 20; ++i) r.desktop->pump(1);
    require(fs::exists(login), "the login stays while the turn runs");
    require(r.server->secrets()->hub().signed_in().count("acct-one") != 0, "and the account stays signed in");
    require(r.transcript_says(r.desktop->tab("alpha").session_id,
                              "Finish or stop the work using acct-one, then retry /logout."),
            "the refusal says to finish or stop the work first");
}

// A start that waits for the login ends refused when its account is signed out through the window's
// question: the queue is kept, the wait is said once naming the account, and the sign-in is offered again.
void waiting_start(const std::string& root) {
    Rig r("engine-sign-out-waiting", "claude", "exit 0", root, "pat@example.com", true);
    auto& drivers = r.server->drivers();
    using Answer = drivers::DriverSessionManager::StartAnswer;
    drivers.set_login_gate([&](const drivers::SessionConfig&, std::string&) { return Answer::Waits; });
    const std::string sid = r.session("alpha").config.session_id;
    require(drivers.submit_prompt(sid, "hello", nullptr, false, r.clock.now_ms()).is_ok(), "the prompt is taken");
    r.until([&] { return drivers.start_waits(sid); }, "the wait");
    r.logout_through_its_question("alpha");
    r.until([&] { return !drivers.start_waits(sid); }, "the wait ends refused");
    require(r.session("alpha").queue.size() == 1, "the prompt stays queued");
    const std::uint64_t shown = r.desktop->tab("alpha").session_id;
    require(r.transcript_says(shown, "Not sent yet: the driver could not start."), "the wait is said once");
    require(r.transcript_says(shown, "acct-one"), "naming the logout");
    require(r.server->secrets()->hub().signed_in().count("acct-one") == 0, "the account is signed out");
    r.until([&] { return r.offered(); }, "the sign-in is offered for the same account again");
    drivers.set_login_gate({});
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    ::setenv("PATH", (std::string("/not/for/it:/usr/local/lib/of-the-server:") + (::getenv("PATH") ? ::getenv("PATH") : "/usr/bin:/bin")).c_str(), 1);
    const std::string root = argv[1];
    int failed = 0;
    const auto run = [&](const char* name, const std::function<void()>& test) {
        try {
            test();
            std::printf("%s: ok\n", name);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "engine_sign_out_test %s FAILED: %s\n", name, e.what());
            ++failed;
        }
    };
    if (::getenv("SIGN_OUT_ONLY")) {
        run(::getenv("SIGN_OUT_ONLY"), [&](void) {
            const std::string which = ::getenv("SIGN_OUT_ONLY");
            if (which == "codex") codex(root);
            else if (which == "claude") claude(root);
            else if (which == "waiting start") waiting_start(root);
            else open_turn(root);
        });
    } else {
        run("codex", [&] { codex(root); });
        run("claude", [&] { claude(root); });
        run("open turn", [&] { open_turn(root); });
        run("waiting start", [&] { waiting_start(root); });
    }
    return failed == 0 ? 0 : 1;
}
