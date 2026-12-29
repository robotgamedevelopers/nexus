// Signing an AI in from inside nexus, the whole way (swap rows 2.5 and 4.13): a real server engine and a real window
// engine, the provider's program started in its real wall, and the sessions that waited released. The programs are
// made up: small shell programs that print what v1 recorded of the real ones, and that first try to reach what their
// wall must keep from them. The driver is a mock. Functional: processes, a terminal, this machine's loopback, a
// directory of its own; no network, no browser, no real account.
#include "desktop_test_harness.h"

#include "app/engine/import_hold.h"
#include "app/engine/claude_renewer.h"
#include "app/engine/secret_service.h"
#include "app/engine/window_secrets.h"
#include "app/migration/handover.h"
#include "app/signin/login_run.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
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

const std::string kSecret = "fakeRt8vQmTrXw4kGdHbN2pL7cJ9sZ1";
const std::string kPasted = "4/0AfakePqZ8wX3cV6bN9mA2sD5fG7hJ1kL4pO";
const std::string kToken = "sk-ant-oat01-fakeTkZq8wX3cV6bN9mA2sD5fG7hJ1kL4pO0iU" + std::string(55, 'q') + "AA";
const std::string kCallback = "https://claude.com/cai/oauth/authorize?redirect_uri=http%3A%2F%2Flocalhost%3A54545%2Fcallback&state=fakeState";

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
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&at), sizeof at) == 0) {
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

    // `accounts`: accounts.json's rows; alpha is on the first, and beta too when `both`.
    Rig(const std::string& name, std::string provider_name, const std::string& signs_in, const std::string& repo_root,
        const std::string& email = {}, bool real_driver = false, bool runs_elsewhere = false,
        std::function<signin::LoginEnd(const signin::LoginJob&)> made_up_run = {}, bool shared = false)
        : provider(std::move(provider_name)) {
        base = fs::canonical(fs::current_path()) / name;
        fs::remove_all(base);
        state = base / "state";
        fs::create_directories(state / "nexus-config");
        fs::create_directories(base / "bin");
        fs::permissions(state, fs::perms::owner_all);
        const std::string more = email.empty() ? "" : ",\"email\":\"" + email + "\"";
        test::write_fixture(state / "nexus-config/accounts.json",
                            R"({"version":3,"owner":"pat","accounts":[{"name":"acct-one","provider":")" + provider +
                                R"(","billing":"subscription")" + more + R"(},{"name":"acct-two","provider":")" + provider +
                                R"(","billing":"subscription")" + (email.empty() ? "" : ",\"email\":\"ada@example.com\"") +
                                R"(},{"name":"acct-main","provider":"claude","billing":"subscription"}]})");
        test::write_fixture(state / "nexus-config/ais.json",
                            std::string(R"({"version":2,"ais":[{"name":"alpha","accounts":["acct-one","acct-two")") +
                                (runs_elsewhere ? R"(,"acct-main"],"default":"acct-main","admin":true},)"
                                                : R"(],"default":"acct-one","admin":true},)") +
                            (shared ? R"({"name":"beta","accounts":["acct-one","acct-two"]}]})" : R"({"name":"beta","accounts":["acct-one"]}]})"));
        const fs::path program = base / "bin" / provider;
        // What the wall must refuse, tried first: another AI's home, the login that is there, the server's own files, the
        // person's, the network's other ports. A program that reaches any of them never signs in.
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
            // The server's PATH is the program's too, but for what its wall does not let it read.
            "case \":$PATH:\" in *:/not/for/it:*) no a-place-of-the-persons;; *:/usr/local/lib/of-the-server:*) ;; *) no none-of-the-servers-path;; esac\n"
            "fi\n" + signs_in + "\n");
        fs::permissions(program, fs::perms::owner_all);
        test::write_fixture(state / "nexus-config/driver-launch.json",
                            R"({"version":1,"binaries":{")" + provider + "\":\"" + program.string() + "\"" +
                                (runs_elsewhere ? R"(,"claude":"/bin/true")" : "") + "}}");
        config.sign_in_run_override = std::move(made_up_run);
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
    // The provider refuses alpha's login in the middle of a turn, and alpha and beta are each given another prompt.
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
        require(server->drivers().account_signed_out("acct-one"), "the account is signed out, for beta too");
        until([&] { return offered(); }, "the offer");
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
    // The one turn that waited runs, once, and nothing after it.
    void released() {
        const std::uint64_t before = turns_;
        until([&] { return !session("alpha").sign_in_held && !server->drivers().account_signed_out("acct-one"); }, "the release");
        until([&] { return session("alpha").next_turn == before + 1; }, "the one turn that waited");
        clock.advance(60'000);
        for (int i = 0; i < 20; ++i) desktop->pump(1);
        require(session("alpha").next_turn == before + 1, "one turn, and no other");
        const auto& queue = session("alpha").queue;
        require(queue.empty(), "the prompt that waited is the one that ran");
    }
    void queue_one() { turns_ = session("alpha").next_turn; }
    std::uint64_t turns_ = 0;

    // Nothing of the sign-in is left where it ran, and no value of it is in any file but the login's own.
    void nothing_left(const fs::path& but) {
        for (const auto& f : fs::recursive_directory_iterator(state)) {
            const std::string name = f.path().filename().string();
            require(name.rfind("stage-", 0) != 0 && name != "record", "no stage is left");
            if (!f.is_regular_file() || f.path() == but) continue;
            const std::string bytes = read(f.path());
            for (const std::string& v : {kSecret, kPasted, kToken}) {
                if (bytes.find(v) != std::string::npos) throw std::runtime_error("a value is in " + f.path().string());
            }
        }
    }
};

const std::string kCodex = R"({"auth_mode":"chatgpt","tokens":{"id_token":"a.b.c","access_token":"x","refresh_token":")" + kSecret + "\"}}";

void codex(const std::string& root) {
    // Its browser login: it listens on its own port inside the wall, and the page is opened on this machine.
    Rig r("engine-sign-in-codex", "codex",
          "[ \"$1 $2\" = 'login -c' ] || no arguments\n[ \"$CODEX_HOME\" = \"$HOME/.codex\" ] || no home-variable\n"
          "echo 'https://auth.openai.com/oauth/authorize?client_id=fake&redirect_uri=http%3A%2F%2Flocalhost%3A1455%2Fauth%2Fcallback'\n"
          "sleep 0.3; printf '%s' '" + kCodex + "' > \"$CODEX_HOME/auth.json\"", root);
    r.refuse();
    r.queue_one();
    require(r.pages.empty(), "a sign-in is offered, and no page opens by itself");
    r.press();
    r.until([&] { return r.pages.size() == 1; }, "the page");
    require(r.pages[0].rfind("http://127.0.0.1:", 0) == 0, "the private page, on this machine");
    const std::string page = fetch(r.pages[0]);
    require(page.find("Sign in to Codex") != std::string::npos && page.find("nexus account acct-one") != std::string::npos,
            "its words are the game's");
    r.released();
    const fs::path login = r.state / "harness/codex/alpha/.codex/auth.json";
    require(read(login) == kCodex, "the login is in the home of the AI that was refused");
    require(!r.offered(), "and nothing more is asked");
    r.nothing_left(login);
}

void grok(const std::string& root) {
    const std::string login = R"({"https://auth.x.ai::b1a00492-073a-47ea-816f-4c329264a828":{"auth_mode":"oidc","oidc_issuer":"https://auth.x.ai",)"
                              R"("oidc_client_id":"b1a00492-073a-47ea-816f-4c329264a828","user_id":"u","key":"k","create_time":"2026-12-24T00:00:00Z",)"
                              R"("refresh_token":")" + kSecret + "\"}}";
    // Cancelled first: the old login stays, the account stays held, and the next press signs in.
    Rig r("engine-sign-in-grok", "grok",
          "echo 'Visit https://accounts.x.ai/device and enter FXTR-0001 there'\nif [ -e \"${0%/*}/ready\" ]; then printf '%s' '" + login +
              "' > \"$GROK_HOME/auth.json\"; exit 0; fi\nsleep 60", root);
    r.refuse();
    r.queue_one();
    r.press();
    r.until([&] { return r.pages.size() == 1; }, "the page");
    auto& hub = r.server->secrets()->hub();
    const auto flow = hub.sign_ins().flowOf("acct-one");
    require(flow.has_value(), "a flow");
    r.server->secrets()->hub().drop_sign_ins();     // as the person's cancel ends it
    r.until([&] { return !hub.sign_ins().live("acct-one"); }, "its end");
    for (int i = 0; i < 20; ++i) r.desktop->pump(1);
    require(r.session("alpha").sign_in_held && r.session("alpha").next_turn == r.turns_, "still held: nothing ran");
    test::write_fixture(r.base / "bin/ready", "x");
    r.server->secrets()->prompted(r.session("alpha").config.session_id);
    r.until([&] { return r.offered(); }, "the next offer");
    r.press();
    r.released();
    const fs::path file = r.state / "harness/grok/alpha/.grok/auth.json";
    require(read(file) == login, "the login");
    r.nothing_left(file);
}

void antigravity(const std::string& root) {
    const std::string login = R"({"token":{"access_token":")" + kSecret + "\"}}";
    Rig r("engine-sign-in-agy", "antigravity",
          "echo 'Go to https://accounts.google.com/o/oauth2/auth?x=1'\nprintf 'Paste the authorization code: '\nread -r code\n"
          "[ \"$code\" = '" + kPasted + "' ] || exit 1\nmkdir \"$HOME/.gemini/antigravity-cli\"\nprintf '%s' '" + login +
              "' > \"$HOME/.gemini/antigravity-cli/antigravity-oauth-token\"", root);
    r.refuse();
    r.queue_one();
    r.press();
    r.until([&] { return r.pages.size() == 1; }, "the page");
    require(r.pages[0] == "https://accounts.google.com/o/oauth2/auth?x=1", "Google's own page");
    auto& secrets = *r.desktop->window().secrets();
    r.until([&] { return secrets.ask() && secrets.ask()->kind == engine::WindowSecrets::AskKind::Code; }, "the code is asked for");
    require(secrets.answer(*secrets.ask(), signin::SecretValue(kPasted)), "the code is sent");
    r.released();
    const fs::path file = r.state / "harness/antigravity/alpha/.gemini/antigravity-cli/antigravity-oauth-token";
    require(read(file) == login, "the login");
    r.nothing_left(file);
}

// /signin, typed: no refusal is needed, and the page opens in the window that typed it.
void typed(const std::string& root) {
    Rig r("engine-sign-in-typed", "codex", "printf '%s' '" + kCodex + "' > \"$CODEX_HOME/auth.json\"", root);
    const auto tab = r.desktop->tab("alpha");
    r.desktop->type_and_submit(tab, "/signin");
    r.until([&] { return r.pages.size() == 1; }, "the page");
    require(r.session("alpha").next_turn == 1, "a sign-in is no prompt: no turn ran");
    // A turn on the login there was is answered meanwhile: the person's sign-in goes on all the same.
    const std::string sid = r.session("alpha").config.session_id;
    const auto turn = [&](const char* words) {
        std::uint64_t id = 0;
        require(r.server->drivers().submit_prompt(sid, words, &id, false, r.clock.now_ms()).is_ok() && id != 0, "a turn");
        drivers::proto::Text text;
        text.turn = id;
        text.delta = "an answer";
        drivers::proto::Done done;
        done.turn = id;
        done.outcome = drivers::proto::Outcome::Ok;
        r.host.enqueue_stdout("alpha", drivers::proto::encode_driver_message(text));
        r.host.enqueue_stdout("alpha", drivers::proto::encode_driver_message(done));
        r.until([&] { return r.session("alpha").open_turn == 0; }, "its end");
    };
    turn("on the old login");
    require(r.offered(), "an answer does not end it");
    // Given up, a working account is not left asking for a sign-in: the next answer ends the offer that came after it.
    r.server->secrets()->hub().drop_sign_ins();
    for (int i = 0; i < 20; ++i) r.desktop->pump(1);
    turn("after it was given up");
    r.until([&] { return !r.offered(); }, "nothing is offered any more");
    r.pages.clear();
    r.desktop->type_and_submit(tab, "/signin");
    r.until([&] { return r.pages.size() == 1; }, "the page, once more");
    const std::size_t started = r.host.spawned_specs().size();
    require(r.offered(), "the sign-in is still there");
    (void)fetch(r.pages[0]);
    const fs::path file = r.state / "harness/codex/alpha/.codex/auth.json";
    r.until([&] { return read(file) == kCodex && !r.offered(); }, "the login, and the end of the offer");
    turn("on the new login");
    require(r.host.spawned_specs().size() == started + 1, "the next turn's driver is one that read the new login");
    r.nothing_left(file);
}

// A sign-in to an AI's second account goes to that account's own home: the first one's login stays, and neither home holds
// the other's.
void second_account(const std::string& root) {
    Rig r("engine-sign-in-second", "codex", "printf '%s' '" + kCodex + "' > \"$CODEX_HOME/auth.json\"", root);
    drivers::SessionConfig on_one = r.session("alpha").config;
    on_one.harness = drivers::Harness::Codex;
    on_one.binary = "/bin/true";
    on_one.session_id = "900";
    require(r.server->drivers().create_or_update_session(on_one).is_ok(), "a tab on the first account");
    const fs::path first = r.state / "harness/codex/alpha/.codex/auth.json";
    const fs::path second = r.state / "harness-accounts/codex/alpha/acct-two/.codex/auth.json";
    fs::create_directories(first.parent_path());
    test::write_fixture(first, "the first account's");
    // Something was said on the first account, so there is something to go on with.
    const std::string sid = r.session("alpha").config.session_id;
    std::uint64_t said = 0;
    require(r.server->drivers().submit_prompt(sid, "first", &said, false, r.clock.now_ms()).is_ok() && said != 0, "a turn");
    drivers::proto::Done done;
    done.turn = said;
    done.outcome = drivers::proto::Outcome::Ok;
    r.host.enqueue_stdout("alpha", drivers::proto::encode_driver_message(done));
    r.until([&] { return r.session("alpha").open_turn == 0; }, "its end");
    const std::uint64_t before = r.session("alpha").next_turn;
    auto& hub = r.server->secrets()->hub();
    hub.report_signed_in("acct-two", false);
    r.until([&] { return hub.sign_ins().live("acct-two") && r.offered(); }, "the offer");
    const auto tab = r.desktop->tab("alpha");
    r.desktop->select(tab);
    r.desktop->window().secrets()->sign_in(tab.session_id, "acct-two", "codex");
    r.until([&] { return !r.pages.empty(); }, "the page");
    (void)fetch(r.pages.back());
    r.until([&] { return read(second) == kCodex && !hub.sign_ins().live("acct-two"); }, "the second account's login, in its own home");
    // The tab goes to it, and its idle AI goes on by itself, as after /account.
    r.until([&] { return r.session("alpha").config.account == "acct-two" && r.session("alpha").next_turn == before + 1; },
            "the AI goes on on the account that was signed in");
    r.until([&] {   // the run itself has ended too
        if (const auto jobs = r.server->shared_async_jobs()) (void)jobs->drain_completions();
        return r.server->async_drain_refusal().empty();
    }, "the end of its run");
    require(read(first) == "the first account's", "the first account's login stays");
    require((fs::status(second.parent_path().parent_path()).permissions() & (fs::perms::group_all | fs::perms::others_all)) == fs::perms::none,
            "its home is private");
    r.nothing_left(second);
}

void muse(const std::string& root) {
    const std::string login = R"({"providers":{"meta":{"mechanism":"oauth","access_token":")" + kSecret + "\"}}}";
    Rig r("engine-sign-in-muse", "muse",
          "if [ \"$1\" = serve ]; then while read -r l; do case \"$l\" in\n*'\"initialize\"'*) echo '{\"id\":1,\"result\":{}}' ;;\n"
          "*account/read*) echo '{\"id\":2,\"result\":{\"state\":\"accountLogin\",\"credentialRequired\":true}}' ;;\n"
          "*usage/refresh*) echo '{\"id\":3,\"result\":{\"subscriptionActive\":true}}' ;;\nesac; done; exit 0; fi\n"
          "echo 'https://auth.meta.com/device code ABCD-1234 '\nmkdir -p \"$HOME/.config/muse\"\nprintf '%s' '" + login +
              "' > \"$HOME/.config/muse/auth.json\"", root);
    r.refuse();
    r.queue_one();
    r.press();
    r.released();
    const fs::path file = r.state / "harness/muse/alpha/.config/muse/auth.json";
    require(read(file) == login, "the login");
    r.nothing_left(file);
}

void claude_token(const std::string& root) {
    Rig r("engine-sign-in-claude", "claude",
          "[ \"$1\" = setup-token ] || no arguments\nopen '" + kCallback + "' || no opener\nprintf '%s\\r\\n' '" + kToken + "'", root);
    r.refuse();
    r.queue_one();
    r.press();
    r.released();
    require(r.vault("server", "acct-one", "oauth-token") == kToken, "the login is in the server's seat");
    require(r.vault("alpha", "acct-one", "oauth-token") == "(none)" && r.vault("server", "acct-one", "verified-claude.json") == "(none)",
            "and nowhere else");
    r.nothing_left({});
}

// An account whose login is not in the vault at all: no driver ever starts to be refused. It is signed out all the same;
// the prompt that finds it waits, the sign-in is offered, and the prompt goes to a driver that has the login.
void claude_missing(const std::string& root) {
    Rig r("engine-sign-in-missing", "claude", "open '" + kCallback + "' || no opener\nprintf '%s\\r\\n' '" + kToken + "'", root, {}, true);
    const auto tab = r.desktop->tab("alpha");
    r.desktop->type_and_submit(tab, "hello there");
    r.until([&] { return r.session("alpha").sign_in_held && r.server->drivers().account_signed_out("acct-one"); }, "the hold");
    require(r.host.spawned_specs().empty(), "no driver started without a login");
    require(r.session("alpha").queue.size() == 1 && r.session("alpha").next_turn == 1, "the prompt waits");
    r.until([&] { return r.offered(); }, "the offer");
    r.press();
    r.until([&] { return r.session("alpha").open_turn == 1; }, "the prompt's turn");
    require(r.session("alpha").queue.empty() && r.host.spawned_specs().size() == 1, "one driver, one prompt");
    require(!r.server->drivers().account_signed_out("acct-one"), "and the account is signed in");
    require(r.vault("server", "acct-one", "oauth-token") == kToken, "by the login that was made");
    r.nothing_left({});
}

// A Claude account with an email signs in as whoever the browser says: kept under the account whose email that is.
void claude_verified(const std::string& root, const std::string& who) {
    Rig r("engine-sign-in-claude-as", "claude",
          "if [ \"$1 $2\" = 'auth status' ]; then echo '{\"loggedIn\":true,\"authMethod\":\"claude.ai\",\"apiProvider\":\"firstParty\",\"email\":\"" +
              who + "\"}'; exit 0; fi\n[ \"$*\" = 'auth login --claudeai --email pat@example.com' ] || no arguments\nopen '" + kCallback +
              "' || no opener\nprintf '%s' '{\"claudeAiOauth\":{\"accessToken\":\"" + kSecret +
              "\",\"refreshToken\":\"r\",\"expiresAt\":4102444800000,\"scopes\":[\"user:inference\"]}}' > \"$CLAUDE_CONFIG_DIR/.credentials.json\"",
          root, "pat@example.com");
    // A second tab of alpha's on the same account, which moves as its main one does.
    drivers::SessionConfig second = r.session("alpha").config;
    second.session_id = "900";
    second.harness = drivers::Harness::Claude;
    second.binary = (r.base / "bin/claude").string();
    second.project_dir.clear();
    require(r.server->drivers().create_or_update_session(second).is_ok(), "a second tab");
    // And one that was closed: it stays as it was.
    std::uint64_t gone = 0;
    require(r.server->bus().open_session("alpha", gone, {}, "local", false).ok, "a third tab");
    second.session_id = std::to_string(gone);
    require(r.server->drivers().create_or_update_session(second).is_ok() && r.server->bus().archive_session(gone).ok, "it is closed");
    r.refuse();
    r.queue_one();
    r.press();
    const auto record = [&](const char* account) { return r.vault("server", account, "verified-claude.json"); };
    if (who == "Pat@Example.com") {
        r.released();
        require(record("acct-one").find("\"credential\":{\"accessToken\":\"" + kSecret) != std::string::npos, "kept under its account");
        require(r.vault("server", "acct-one", "oauth-token") == "(none)", "an account with an email has no other login");
    } else if (who == "ada@example.com") {
        r.until([&] { return record("acct-two") != "(none)"; }, "the login of the account it belongs to");
        // The login is on the disk before the server's loop hears of it, and the tab moves then.
        r.until([&] { return r.server->drivers().session("900")->config.account == "acct-two"; }, "the second tab goes to it");
        for (int i = 0; i < 20; ++i) r.desktop->pump(1);
        require(record("acct-one") == "(none)", "never under the other");
        require(r.server->drivers().session(std::to_string(gone))->config.account == "acct-one", "the closed one does not");
        require(r.session("alpha").config.account == "acct-two" && !r.session("alpha").sign_in_held, "and so does the main one");
    } else {
        const auto flow = [&] { return r.server->secrets()->hub().sign_ins().flowOf("acct-one"); };
        const std::uint64_t first = flow()->first;
        r.until([&] { return flow() && flow()->first == first + 1; }, "the refusal, and a new offer");
        require(record("acct-one") == "(none)" && record("acct-two") == "(none)", "an identity no account has is kept nowhere");
        require(r.session("alpha").sign_in_held, "still held");
    }
    r.nothing_left({});
}

// A start that waits for the account's login hears of the sign-in's end: given up, it is refused and the prompt stays;
// done, it goes. It never waits for a sign-in that is over.
void waiting_start(const std::string& root) {
    Rig r("engine-sign-in-waits", "codex", "if [ -e \"${0%/*}/ready\" ]; then printf '%s' '" + kCodex +
          "' > \"$CODEX_HOME/auth.json\"; exit 0; fi\nexit 1", root, {}, true);
    auto& drivers = r.server->drivers();
    using Answer = drivers::DriverSessionManager::StartAnswer;
    Answer now = Answer::Waits;
    drivers.set_login_gate([&](const drivers::SessionConfig&, std::string& why) {
        if (now == Answer::Refused) why = "the account is signed out";
        return now;
    });
    const std::string sid = r.session("alpha").config.session_id;
    const auto prompt = [&](const char* words) {
        require(drivers.submit_prompt(sid, words, nullptr, false, r.clock.now_ms()).is_ok(), "the prompt is taken");
    };
    const auto sign_in = [&] {
        r.server->secrets()->hub().report_signed_in("acct-one", false);
        r.until([&] { return r.offered(); }, "the offer");
        r.press();
        r.until([&] { return !r.pages.empty(); }, "the page");
        (void)fetch(r.pages.back());
        r.pages.clear();
    };
    prompt("hello");
    r.until([&] { return drivers.start_waits(sid); }, "the wait");
    now = Answer::Refused;
    sign_in();
    r.until([&] { return !drivers.start_waits(sid); }, "a sign-in given up ends the wait");
    require(r.session("alpha").queue.size() == 1 && r.host.spawned_specs().empty(), "the prompt stays, and nothing started");
    now = Answer::Waits;
    prompt("again");
    r.until([&] { return drivers.start_waits(sid); }, "the next wait");
    test::write_fixture(r.base / "bin/ready", "x");
    now = Answer::Ready;
    sign_in();
    r.until([&] { return !r.host.spawned_specs().empty(); }, "a login that came starts it");
    require(!drivers.start_waits(sid) && r.host.spawned_specs().size() == 1, "once");
    drivers.set_login_gate({});
}

// A tab whose last turn was answered, held since for a lost login: a /restart lifts its hold while its new driver waits to
// start. That is no answer of the provider's, and the sign-in that is offered stays, as it is.
void restart_keeps_the_offer(const std::string& root) {
    Rig r("engine-sign-in-restarted", "codex", "exit 1", root);
    auto& drivers = r.server->drivers();
    const std::string sid = r.session("alpha").config.session_id;
    std::uint64_t turn = 0;
    require(drivers.submit_prompt(sid, "hello", &turn, false, r.clock.now_ms()).is_ok() && turn != 0, "a turn");
    drivers::proto::Text text;
    text.turn = turn;
    text.delta = "an answer";
    drivers::proto::Done done;
    done.turn = turn;
    done.outcome = drivers::proto::Outcome::Ok;
    r.host.enqueue_stdout("alpha", drivers::proto::encode_driver_message(text));
    r.host.enqueue_stdout("alpha", drivers::proto::encode_driver_message(done));
    r.until([&] { return r.session("alpha").turn_answered && r.session("alpha").open_turn == 0; }, "its answer");
    // A stand-in's start asks for no login: from here on the tab's driver is the real kind.
    drivers::SessionConfig real = r.session("alpha").config;
    real.harness = drivers::Harness::Codex;
    real.binary = (r.base / "bin/codex").string();
    require(drivers.create_or_update_session(real).is_ok() && r.session("alpha").turn_answered, "the same tab, its answer kept");
    // The next start waits, and finds that there is no login; the one after it waits too.
    using Answer = drivers::DriverSessionManager::StartAnswer;
    Answer now = Answer::Waits;
    drivers.set_login_gate([&](const drivers::SessionConfig&, std::string& why) {
        if (now == Answer::Refused) why = "no-credential: the account acct-one is not logged in";
        return now;
    });
    const auto restart_waits = [&] {
        (void)drivers.restart_driver(sid, r.clock.now_ms());
        r.until([&] { return drivers.start_waits(sid); }, "the restart's start waits");
    };
    restart_waits();
    now = Answer::Refused;
    (void)drivers.login_answered("acct-one", r.clock.now_ms());
    r.until([&] { return r.session("alpha").sign_in_held; }, "the hold");
    r.until([&] { return r.offered(); }, "the offer");
    const auto offer = [&] { return r.server->secrets()->hub().sign_ins().flowOf("acct-one"); };
    const auto first = offer();
    require(first && first->second == signin::SignInState::Needed, "it is offered");
    now = Answer::Waits;
    restart_waits();
    require(!r.session("alpha").sign_in_held && r.session("alpha").turn_answered, "its hold is lifted");
    for (int i = 0; i < 20; ++i) r.desktop->pump(1);
    require(offer() == first, "the offer stands");
    drivers.set_login_gate({});
}

// One home, two accounts: the login that is there is never replaced by another account's unsaid, not when no session of
// its account is open, and not after a restart. A sign-in that left none keeps the home for nobody.
// Two AIs have the second account. Signed in from beta's tab, which is on the first, the login is beta's: alpha, first in
// ais.json and signed in to it already, keeps hers.
void the_pressed_tabs_ai(const std::string& root) {
    Rig r("engine-sign-in-pressed", "codex", "printf '%s' '" + kCodex + "' > \"$CODEX_HOME/auth.json\"", root, {}, false, false, {}, true);
    const fs::path alphas = r.state / "harness-accounts/codex/alpha/acct-two/.codex/auth.json";
    const fs::path betas = r.state / "harness-accounts/codex/beta/acct-two/.codex/auth.json";
    fs::create_directories(alphas.parent_path());
    test::write_fixture(alphas, "alpha's own");
    auto& hub = r.server->secrets()->hub();
    hub.report_signed_in("acct-two", false);
    r.until([&] { return hub.sign_ins().live("acct-two") && r.offered(); }, "the offer");
    const auto tab = r.desktop->tab("beta");
    r.desktop->select(tab);
    r.desktop->window().secrets()->sign_in(tab.session_id, "acct-two", "codex");
    r.until([&] { return !r.pages.empty(); }, "the page");
    (void)fetch(r.pages.back());
    r.until([&] { return fs::exists(betas) || read(alphas) != "alpha's own"; }, "the login");
    require(read(alphas) == "alpha's own", "alpha's login is not replaced");
    require(read(betas) == kCodex, "the login is in the home of the AI whose tab it was asked in");
}

// The AI's default is another provider's. Each of its two Codex accounts signs in to a home of its own, before and after a
// restart, and the other's login is never touched.
void never_replaced(const std::string& root) {
    Rig r("engine-sign-in-kept", "codex", "if [ -e \"${0%/*}/ready\" ]; then printf '%s' \"$(cat \"${0%/*}/ready\")\" > "
          "\"$CODEX_HOME/auth.json\"; exit 0; fi\nexit 1", root, {}, false, true);
    const auto file = [&](const char* account) { return r.state / "harness-accounts/codex/alpha" / account / ".codex/auth.json"; };
    const auto hub = [&]() -> signin::SignInHub& { return r.server->secrets()->hub(); };
    const auto sign_in = [&](const std::string& account) {
        hub().report_signed_in(account, false);
        r.until([&] { return hub().sign_ins().live(account) && r.offered(); }, "the offer");
        const auto tab = r.desktop->tab("alpha");
        r.desktop->select(tab);
        const auto flow = hub().sign_ins().flowOf(account)->first;
        r.desktop->window().secrets()->sign_in(tab.session_id, account, "codex");
        r.until([&] { return !r.pages.empty(); }, "the page");
        (void)fetch(r.pages.back());
        require(!r.server->async_drain_refusal().empty(), "an upgrade waits for it");
        r.until([&] {
            const auto now = hub().sign_ins().flowOf(account);
            return !now || now->first != flow;
        }, "its end");
        r.pages.clear();
        // The host's loop hands finished jobs back (engine_main.cpp); this one is a test's.
        r.until([&] {
            if (const auto jobs = r.server->shared_async_jobs()) (void)jobs->drain_completions();
            return r.server->async_drain_refusal().empty();
        }, "and for nothing after it");
    };
    const auto login = [](const std::string& refresh) {
        return R"({"auth_mode":"chatgpt","tokens":{"id_token":"a.b.c","access_token":"x","refresh_token":")" + refresh + "\"}}";
    };
    sign_in("acct-two");        // no login comes of it
    require(!fs::exists(file("acct-two")) && !fs::exists(file("acct-one")), "nothing is there");
    test::write_fixture(r.base / "bin/ready", login("of-one"));
    sign_in("acct-one");
    require(read(file("acct-one")) == login("of-one") && !fs::exists(file("acct-two")), "the first account's login, in its home");
    test::write_fixture(r.base / "bin/ready", login("of-two"));
    sign_in("acct-two");
    require(read(file("acct-two")) == login("of-two") && read(file("acct-one")) == login("of-one"), "each in its own");
    require(!fs::exists(r.state / "harness/codex/alpha/.codex/auth.json"), "and none in a home that is nobody's");
    r.desktop.reset();
    r.server->close();
    r.server = std::make_unique<engine::UnifiedServerEngine>(r.config);
    require(r.server->open().ok(), "the next server");
    r.desktop = std::make_unique<Desktop>(*r.server, r.config);
    test::write_fixture(r.base / "bin/ready", login("of-one-again"));
    sign_in("acct-one");
    require(read(file("acct-one")) == login("of-one-again") && read(file("acct-two")) == login("of-two"), "the same homes after a restart");
}

// An AI whose directory ais.json's limit_keeps_out keeps out does not start, and no sign-in is run for it: its tab says why.
// Another AI's is, for the same account too, and its own is once the file is mended, whatever a tab that was closed before
// that still holds.
void kept_out(const std::string& root) {
    for (const std::string provider : {"codex", "claude"}) {
        std::atomic<int> runs{0};
        Rig r("engine-sign-in-kept-out-" + provider, provider, "exit 1", root, {}, false, false, [&](const signin::LoginJob&) {
            ++runs;
            return signin::LoginEnd{signin::LoginEnd::Kind::Ended, {}, {}, "it ran"};
        }, true);
        const fs::path roster = r.state / "nexus-config/ais.json";
        const std::string entry = (r.state / "work/alpha").string();
        const auto says = [&](bool wrong) {
            r.desktop.reset();
            r.server->close();
            test::write_fixture(roster, std::string(R"({"version":2,)") + (wrong ? R"("limit_keeps_out":[")" + entry + "\"]," : "") +
                                            R"("ais":[{"name":"alpha","accounts":["acct-one","acct-two"],"default":"acct-one","limit":true},)"
                                            R"({"name":"beta","accounts":["acct-one","acct-two"],"admin":true}]})");
            r.server = std::make_unique<engine::UnifiedServerEngine>(r.config);
            require(r.server->open().ok(), "the next server");
            r.desktop = std::make_unique<Desktop>(*r.server, r.config);
        };
        const auto lines = [&](const char* ai) {
            int n = 0;
            for (const auto& item : r.session(ai).transcript) {
                n += item.text.find("The AI does not start: limit_keeps_out in ais.json names " + entry + ",") == 0 ? 1 : 0;
            }
            return n;
        };
        const auto press = [&](const char* ai) {
            auto& hub = r.server->secrets()->hub();
            hub.report_signed_in("acct-one", false);
            r.until([&] { return hub.sign_ins().live("acct-one") && r.offered(); }, "the offer");
            const auto tab = r.desktop->tab(ai);
            r.desktop->select(tab);
            r.desktop->window().secrets()->sign_in(tab.session_id, "acct-one", r.provider);
        };
        says(true);
        press("alpha");
        r.until([&] { return lines("alpha") != 0; }, "the line that says why, in its tab");
        for (int n = 0; n < 50; ++n) r.desktop->pump(1);
        require(runs == 0 && lines("alpha") == 1 && lines("beta") == 0, "said once, there alone, and nothing was run");
        if (provider == "claude") {     // the account's login, whoever asks for it
            press("beta");
            r.until([&] { return runs == 1; }, "the sign-in the other AI's tab asked for");
            require(lines("beta") == 0, "and nothing is said there of the first AI's directory");
        }
        // A second tab from before, closed: it keeps what it was given.
        std::uint64_t id = 0;
        require(r.server->bus().open_session("alpha", id, {}, "local", false).ok, "a second tab");
        drivers::SessionConfig old = r.session("alpha").config;
        old.session_id = std::to_string(id);
        old.keep_out = {entry};
        require(r.server->drivers().create_or_update_session(old).is_ok() && r.server->bus().archive_session(id).ok, "it is closed");
        says(false);
        const int before = runs;
        press("alpha");
        r.until([&] { return runs == before + 1; }, "the sign-in, now that the file is mended");
    }
}

// The server ends in the middle of a second account's first sign-in. Nothing of it lands, the first account signs in to its
// own home as ever, and the second one's next try goes to the second's.
void cut_short(const std::string& root) {
    Rig r("engine-sign-in-cut", "codex", "if [ -e \"${0%/*}/ready\" ]; then printf '%s' '" + kCodex +
          "' > \"$CODEX_HOME/auth.json\"; exit 0; fi\nsleep 60", root);
    const fs::path file = r.state / "harness/codex/alpha/.codex/auth.json";
    const auto press = [&](const std::string& account) {
        r.server->secrets()->hub().report_signed_in(account, false);
        r.until([&] { return r.server->secrets()->hub().sign_ins().live(account) && r.offered(); }, "the offer");
        const auto tab = r.desktop->tab("alpha");
        r.desktop->select(tab);
        r.desktop->window().secrets()->sign_in(tab.session_id, account, "codex");
        r.until([&] { return !r.pages.empty(); }, "the page");
        (void)fetch(r.pages.back());
        r.pages.clear();
    };
    const fs::path second = r.state / "harness-accounts/codex/alpha/acct-two/.codex/auth.json";
    press("acct-two");
    r.desktop.reset();
    r.server->close();
    require(!fs::exists(file) && !fs::exists(second), "it was cut short");
    test::write_fixture(r.base / "bin/ready", "x");
    r.server = std::make_unique<engine::UnifiedServerEngine>(r.config);
    require(r.server->open().ok(), "the next server");
    r.desktop = std::make_unique<Desktop>(*r.server, r.config);
    press("acct-one");
    r.until([&] { return read(file) == kCodex; }, "the login");
    require(!fs::exists(second), "in the first account's home alone");
    press("acct-two");
    r.until([&] { return read(second) == kCodex; }, "the second account's, in its own");
}

// Every way a sign-in ends without a login for the account lets a start that waits for one ask again. The wait has no
// deadline of its own: a way that said nothing would leave the tab waiting for ever.
void every_end_is_heard(const std::string& root) {
    struct Way {
        const char* name;
        const char* provider;
        std::string program;
        std::string email;
        std::function<void(Rig&)> end;      // what ends it, once its program runs
    };
    const std::string stays = "echo x > \"${0%/*}/runs\"; sleep 60";
    const std::string saves = "printf '%s' '{\"claudeAiOauth\":{\"accessToken\":\"" + kSecret +
        "\",\"refreshToken\":\"r\",\"expiresAt\":4102444800000,\"scopes\":[\"user:inference\"]}}' > \"$CLAUDE_CONFIG_DIR/.credentials.json\"";
    const auto is = [](const std::string& who) {
        return "if [ \"$1 $2\" = 'auth status' ]; then echo '{\"loggedIn\":true,\"authMethod\":\"claude.ai\",\"apiProvider\":\"firstParty\",\"email\":\"" +
               who + "\"}'; exit 0; fi\n";
    };
    const auto drop = [](Rig& r) { r.server->secrets()->hub().drop_sign_ins(); };
    const std::vector<Way> ways{
        {"its program fails", "grok", "exit 1", {}, {}},
        {"it ends well and leaves no login", "grok", "exit 0", {}, {}},
        {"its program cannot be started", "grok", "exit 0", {}, [](Rig& r) { fs::remove(r.base / "bin/grok"); }},
        {"the person cancels", "grok", "echo 'Visit https://accounts.x.ai/device and enter FXTR-0001 there'; sleep 60", {}, drop},
        {"its time runs out", "grok", "echo 'Visit https://accounts.x.ai/device and enter FXTR-0001 there'; sleep 60", {},
         [](Rig& r) { r.clock.advance(11 * 60 * 1000); }},
        // Let go of, it runs on for another window to take up, and ends by its deadline.
        {"its window goes, and none takes it up", "grok", "echo 'Visit https://accounts.x.ai/device and enter FXTR-0001 there'; sleep 60", {},
         [](Rig& r) {
             r.desktop.reset();
             r.clock.advance(11 * 60 * 1000);
         }},
        {"another account's login", "claude", is("ada@example.com") + saves, "pat@example.com", {}},
        {"nobody's login", "claude", is("eve@example.com") + saves, "pat@example.com", {}},
        {"a token that is none", "claude", "echo sk-ant-api03-made-up", {}, {}},
    };
    for (const Way& way : ways) {
        Rig r("engine-sign-in-ends", way.provider, way.program, root, way.email, true);
        auto& drivers = r.server->drivers();
        int asked = 0;
        drivers.set_login_gate([&](const drivers::SessionConfig&, std::string&) {
            ++asked;
            return drivers::DriverSessionManager::StartAnswer::Waits;
        });
        const std::string sid = r.session("alpha").config.session_id;
        require(drivers.submit_prompt(sid, "hello", nullptr, false, r.clock.now_ms()).is_ok(), "the prompt is taken");
        r.until([&] { return drivers.start_waits(sid); }, "the wait");
        r.server->secrets()->hub().report_signed_in("acct-one", false);
        r.until([&] { return r.offered(); }, "the offer");
        const bool before = way.end && std::string(way.name) == "its program cannot be started";
        if (before) way.end(r);
        asked = 0;
        r.press();
        if (way.end && !before) {
            r.until([&] { return !r.pages.empty(); }, "the page");
            (void)fetch(r.pages.back());
            for (int i = 0; i < 20; ++i) r.desktop->pump(1);
            asked = 0;
            way.end(r);
        }
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (asked == 0) {
            if (std::chrono::steady_clock::now() > end) throw std::runtime_error(std::string("not heard: ") + way.name);
            if (r.desktop) r.desktop->pump(1);
            else (void)r.server->tick_bus(), r.server->pump_sync();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        require(r.session("alpha").queue.size() == 1, "the prompt is there still");
        drivers.set_login_gate({});
    }
}

// An AI's second Claude account: no home of the AI's stands in the way, as the login goes to the vault.
void claude_second(const std::string& root) {
    Rig r("engine-sign-in-claude-second", "claude", "open '" + kCallback + "' || no opener\nprintf '%s\\r\\n' '" + kToken + "'", root);
    drivers::SessionConfig on_one = r.session("alpha").config;
    on_one.harness = drivers::Harness::Claude;
    on_one.binary = (r.base / "bin/claude").string();
    on_one.session_id = "900";
    on_one.project_dir.clear();
    require(r.server->drivers().create_or_update_session(on_one).is_ok(), "a tab on the first account");
    auto& hub = r.server->secrets()->hub();
    hub.report_signed_in("acct-two", false);
    r.until([&] { return r.offered(); }, "the offer");
    const auto tab = r.desktop->tab("alpha");
    r.desktop->select(tab);
    r.desktop->window().secrets()->sign_in(tab.session_id, "acct-two", "claude");
    r.until([&] { return r.vault("server", "acct-two", "oauth-token") == kToken; }, "the second account's login");
    require(r.vault("server", "acct-one", "oauth-token") == "(none)", "and not the first's");
}

// The server ends in the middle: the program goes with it, the old login stays, and the next server signs in.
void restart(const std::string& root) {
    Rig r("engine-sign-in-restart", "codex", "echo $$ > \"$HOME/pid\"; cp \"$HOME/pid\" \"$HOME/tmp/pid\"; sleep 60", root);
    r.refuse();
    r.press();
    r.until([&] { return r.pages.size() == 1; }, "the page");
    (void)fetch(r.pages[0]);
    const fs::path home = r.state / "harness/codex/.signin-alpha";
    const auto stage = [&]() -> fs::path {
        for (const auto& e : fs::directory_iterator(home)) {
            if (e.path().filename().string().rfind("stage-", 0) == 0) return e.path();
        }
        return {};
    };
    r.until([&] { return !stage().empty() && !read(stage() / "tmp/pid").empty(); }, "the program");
    const pid_t pid = static_cast<pid_t>(std::stol(read(stage() / "tmp/pid")));
    require(::kill(pid, 0) == 0, "it runs");
    r.desktop.reset();
    r.server->close();
    require(::kill(pid, 0) != 0, "it ended with its server");
    require(stage().empty(), "and left nothing");
}

// Brought over from v1 and not yet let go (import_hold.h): the person's /signin and a login that is refused start no
// program and open no page. With the word the refused account is offered its sign-in, and it works.
void held_import(const std::string& root) {
    Rig r("engine-sign-in-held", "codex", "echo ran >> \"$HOME/ran\"; printf '%s' '" + kCodex + "' > \"$CODEX_HOME/auth.json\"", root);
    require(r.server->store().transact([](store::Transaction& tx) {
        return tx.put(engine::kImportHoldKind, engine::kImportHoldKey, store::Bytes{'1'});
    }).is_ok(), "the hold");
    r.desktop.reset();
    r.server->close();
    r.server = std::make_unique<engine::UnifiedServerEngine>(r.config);
    require(r.server->open().ok() && r.server->import_held(), "it is held");
    r.desktop = std::make_unique<Desktop>(*r.server, r.config);
    auto& hub = r.server->secrets()->hub();
    r.desktop->type_and_submit(r.desktop->tab("alpha"), "/signin");
    r.press();
    hub.report_signed_in("acct-one", false);
    for (int i = 0; i < 50; ++i) r.desktop->pump(1);
    require(r.pages.empty() && !r.offered() && !hub.sign_ins().live("acct-one"), "nothing signs in while it is held");
    require(!fs::exists(r.state / "harness/codex/.signin-alpha"), "and no program ran");
    test::write_fixture(r.state / engine::kImportGoFile, "");
    r.until([&] { return !r.server->import_held() && r.offered(); }, "the offer, with the word");
    r.press();
    r.until([&] { return r.pages.size() == 1; }, "the page");
    (void)fetch(r.pages[0]);
    r.until([&] { return !r.offered(); }, "the sign-in's end");
    require(read(r.state / "harness/codex/alpha/.codex/auth.json") == kCodex, "the login");
}

// A Claude sign-in whose program ends well only once the server's stop has told it to end: the stop had said by then that a
// login may still be saved, and it is. A run that is over is waited for no longer.
void finished_during_the_stop(const std::string& root) {
    const std::string login = "{\"version\":1,\"email\":\"pat@example.com\",\"credential\":{\"accessToken\":\"" + kSecret +
                              "\",\"refreshToken\":\"r\",\"expiresAt\":4102444800000,\"scopes\":[\"user:inference\"]},\"obtainedAt\":1700000000000}";
    std::atomic<bool> runs{false};
    Rig r("engine-sign-in-at-stop", "claude", ":", root, "pat@example.com", false, false, [&](const signin::LoginJob& job) {
        runs = true;
        while (!job.inbox->stopped()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return signin::LoginEnd{signin::LoginEnd::Kind::ClaudeLogin, signin::SecretValue(login), "pat@example.com", {}};
    });
    require(r.server->claude_renewals_left_ms() == 0, "nothing to save");
    r.refuse();
    r.press();
    r.until([&] { return runs.load(); }, "the program");
    r.desktop.reset();
    std::vector<std::uint64_t> told;
    r.server->stop([&](std::uint64_t left) { told.push_back(left); });
    require(told == std::vector<std::uint64_t>{engine::kRenewalWorstMs}, "the stop says that a login may be saved");
    r.server = std::make_unique<engine::UnifiedServerEngine>(r.config);
    require(r.server->open().ok(), "the next server");
    require(r.vault("server", "acct-one", "verified-claude.json").find(kSecret) != std::string::npos, "it has the login");

    // One that is over, before the loop has heard of it, is not counted.
    std::atomic<bool> ran{false};
    Rig over("engine-sign-in-over", "claude", ":", root, "pat@example.com", false, false, [&](const signin::LoginJob&) {
        ran = true;
        return signin::LoginEnd{signin::LoginEnd::Kind::Ended, {}, {}, "it exited 1"};
    });
    over.refuse();
    over.press();
    over.until([&] { return ran.load(); }, "its program");
    for (int i = 0; i < 2000 && over.server->claude_renewals_left_ms() != 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    require(over.server->claude_renewals_left_ms() == 0, "nothing left to save");
}

// A tab on the account, open or closed since, that kept a home of its own: the login does not go there, but to the home a
// start of the AI on that account reads.
void a_closed_tabs_home_gets_no_login(const std::string& root) {
    for (const bool closed : {true, false}) {
        Rig r("engine-sign-in-whose", "codex", "printf '%s' '" + kCodex + "' > \"$CODEX_HOME/auth.json\"", root, {}, false, true);
        std::uint64_t id = 0;
        require(r.server->bus().open_session("alpha", id, {}, "local", false).ok, "a second tab");
        drivers::SessionConfig tab = r.session("alpha").config;
        tab.session_id = std::to_string(id);
        tab.harness = drivers::Harness::Codex;
        tab.binary = (r.base / "bin/codex").string();
        tab.account = "acct-two";
        const fs::path own = r.state / "harness/codex/beta";
        tab.account_home = own.string();
        require(r.server->drivers().create_or_update_session(tab).is_ok(), "on the other account, in a home of its own");
        if (closed) require(r.server->bus().archive_session(id).ok, "it is closed");
        auto& hub = r.server->secrets()->hub();
        hub.report_signed_in("acct-two", false);
        r.until([&] { return hub.sign_ins().live("acct-two") && r.offered(); }, "the offer");
        const auto shown = r.desktop->tab("alpha");
        r.desktop->select(shown);
        r.desktop->window().secrets()->sign_in(shown.session_id, "acct-two", "codex");
        const auto in = [](const fs::path& home) { return fs::exists(home / ".codex/auth.json"); };
        const fs::path shared = r.state / "harness-accounts/codex/alpha/acct-two";
        r.until([&] {
            if (!r.pages.empty()) (void)fetch(r.pages.back());
            r.pages.clear();
            return in(own) || in(shared);
        }, "the login");
        require(!in(own) && in(shared), "in the home of the account and of the AI it was asked for, whatever a tab says of its own");
    }
}

// The login of a tab that was closed in the middle of its turn is refused: nobody is asked to sign its account in while no open
// tab is on it. With one, which is held for the same login, the person is asked; as they are for an open tab's own refusal.
void a_closed_tab_asks_for_nobody(const std::string& root) {
    for (const bool closed : {true, false}) {
        for (const bool another : {true, false}) {
            Rig r("engine-sign-in-closed", "codex", "exit 1", root);
            const std::string sid = r.session("alpha").config.session_id;
            std::uint64_t turn = 0;
            require(r.server->drivers().submit_prompt(sid, "first", &turn, false, r.clock.now_ms()).is_ok() && turn != 0, "a turn");
            if (closed) require(r.server->bus().archive_session(std::stoull(sid)).ok, "it is closed");
            // beta's tab is on the same account.
            if (!another) require(r.server->bus().archive_session(std::stoull(r.session("beta").config.session_id)).ok, "beta's too");
            drivers::proto::Error e;
            e.turn = turn;
            e.code = drivers::proto::ErrorCode::NoCredential;
            e.cause = "sign in required";
            r.host.enqueue_stdout("alpha", drivers::proto::encode_driver_message(e));
            (void)r.server->drivers().poll_session(sid, 0, r.clock.now_ms());
            r.until([&] { return r.session("alpha").sign_in_held; }, "the hold");
            for (int i = 0; i < 40; ++i) r.desktop->pump(1);
            const bool asked = r.server->secrets()->hub().sign_ins().live("acct-one");
            require(asked == (!closed || another), asked ? "nobody is there to be asked" : "the person is asked");
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const std::string root = argv[1];
    ::setenv("PATH", (std::string("/not/for/it:/usr/local/lib/of-the-server:") + (std::getenv("PATH") ? std::getenv("PATH") : "/usr/bin:/bin")).c_str(), 1);
    int failed = 0;
    const auto run = [&](const char* name, const std::function<void()>& test) {
        try {
            test();
            std::printf("%s: ok\n", name);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "engine_sign_in_test %s FAILED: %s\n", name, e.what());
            ++failed;
        }
    };
    run("codex", [&] { codex(root); });
    run("grok", [&] { grok(root); });
    run("antigravity", [&] { antigravity(root); });
    run("a second account", [&] { second_account(root); });
    run("the pressed tab's AI", [&] { the_pressed_tabs_ai(root); });
    run("typed", [&] { typed(root); });
    run("muse", [&] { muse(root); });
    run("claude token", [&] { claude_token(root); });
    run("claude, no login at all", [&] { claude_missing(root); });
    run("claude, its own email", [&] { claude_verified(root, "Pat@Example.com"); });
    run("claude, another account's", [&] { claude_verified(root, "ada@example.com"); });
    run("a start that waits", [&] { waiting_start(root); });
    run("a restart keeps the offer", [&] { restart_keeps_the_offer(root); });
    run("never replaced", [&] { never_replaced(root); });
    run("a kept-out place", [&] { kept_out(root); });
    run("cut short", [&] { cut_short(root); });
    run("every end is heard", [&] { every_end_is_heard(root); });
    run("claude, a second account", [&] { claude_second(root); });
    run("claude, nobody's", [&] { claude_verified(root, "eve@example.com"); });
    run("an import that is held", [&] { held_import(root); });
    run("restart", [&] { restart(root); });
    run("finished during the stop", [&] { finished_during_the_stop(root); });
    run("a closed tab's home", [&] { a_closed_tabs_home_gets_no_login(root); });
    run("a closed tab", [&] { a_closed_tab_asks_for_nobody(root); });
    return failed == 0 ? 0 : 1;
}
