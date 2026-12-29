// Secrets and sign-ins between a real server engine and a real window engine over their sync link (swap row 4.13,
// piece D5): an AI's ask opens the window's dialog, what the person types goes to the vault and nowhere else, and a
// provider's sign-in page opens in the browser of the window whose person asked for it.

#include "desktop_test_harness.h"

#include "app/engine/secret_service.h"
#include "app/engine/window_secrets.h"
#include "app/migration/handover.h"

#include <algorithm>
#include <cstdio>
#include <exception>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;
using test::Desktop;
using test::require;
namespace ci = nexus::core::interface;

constexpr const char* kValue = "fakeQm8vTrXwPq5LnZk3HdYs7Jb2";
constexpr const char* kState = "fakeStPw3kGdHbX5rT8yU2iO4mN7";
const std::string kUrl = std::string("https://claude.com/cai/oauth/authorize?client_id=fake-client"
                                     "&redirect_uri=http%3A%2F%2Flocalhost%3A54545%2Fcallback&state=") + kState;
const std::string kLogin = "sk-ant-oat01-fakeTkZq8wX3cV6bN9mA2sD5fG7hJ1kL4pO0iU" + std::string(55, 'q') + "AA";

void key(engine::UnifiedWindowEngine& window, std::uint32_t sym) {
    ci::Input in;
    in.kind = ci::InputKind::key_down;
    in.key_sym = sym;
    window.route_input(in);
}

void typed(engine::UnifiedWindowEngine& window, const std::string& text) {
    ci::Input in;
    in.kind = ci::InputKind::text;
    in.text = text;
    window.route_input(in);
}

// Whether the window draws `text`: as a run of text, not a box's name.
bool drawn(engine::UnifiedWindowEngine& window, const std::string& text) {
    const auto frame = window.shell().render_active_frame(1, window.window_sync());
    for (std::size_t i = 0; i < frame.cmd_count; ++i) {
        if (frame.cmds[i].kind == window::DrawCmdKind::TextRun && frame.cmds[i].text == text) return true;
    }
    return false;
}

// The card breaks a long line in pieces: whether one of them starts so.
bool drawn_from(engine::UnifiedWindowEngine& window, const std::string& start) {
    const auto frame = window.shell().render_active_frame(1, window.window_sync());
    for (std::size_t i = 0; i < frame.cmd_count; ++i) {
        if (frame.cmds[i].kind == window::DrawCmdKind::TextRun && std::string(frame.cmds[i].text).rfind(start, 0) == 0) return true;
    }
    return false;
}

std::string vault_value(engine::UnifiedServerEngine& server, const std::string& seat, const std::string& name) {
    vault::PqIdentity id;
    require(server.vault().load_local_identity(seat, id).ok(), "the seat's identity");
    vault::SecretBytes out;
    if (!server.vault().unwrap_secret({}, seat, name, id, out).ok()) return "(none)";
    return std::string(out.view_utf8());
}

// Every file the server keeps, searched for the made-up values: none may hold one as it is.
void nothing_on_disk(const std::filesystem::path& state, const char* when) {
    for (const auto& f : std::filesystem::recursive_directory_iterator(state)) {
        if (!f.is_regular_file()) continue;
        std::ifstream in(f.path(), std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        for (const std::string& v : {std::string(kValue), std::string(kState), kLogin}) {
            if (bytes.find(v) != std::string::npos) {
                throw std::runtime_error(std::string(when) + ": a value is in " + f.path().filename().string());
            }
        }
    }
}

int run(const std::string& repo_root) {
    test::Scratch state("nexus-secrets");
    (void)test::write_roster_fixtures(state.path, R"({"version":2,"ais":[
        {"name":"alpha","accounts":["fixture"],"default":"fixture","admin":true},
        {"name":"beta","accounts":["fixture"],"default":"fixture"}]})");
    test::PerSessionMockHost host([](const std::string&, std::string_view) { return std::vector<std::string>{}; });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8d5";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    std::vector<std::string> pages;
    config.open_url = [&](const std::string& url) {
        pages.push_back(url);
        return true;
    };

    engine::UnifiedServerEngine server(config);
    const auto opened = server.open();
    if (!opened.ok()) throw std::runtime_error("server: " + opened.what);
    require(server.secrets() != nullptr, "the server has its secret service");
    std::vector<std::string> answers;
    const auto answered = [&](const signin::SecretReply& r) { answers.push_back(r.stored ? "stored" : r.reason); };

    const std::string entry = migration::canonical_vault_secret_name("fixture", "oauth-token");
    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    {
        Desktop desktop(server, config);
        require(server.secrets()->window_linked(), "the window made its exchange");
        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        alpha_id = alpha.session_id;
        beta_id = beta.session_id;
        desktop.select(alpha);

        // An AI asks: the dialog opens, by itself, for that account and that name.
        require(server.secrets()->ask(alpha_id, "fixture", "oauth-token", "to sign in", answered).empty(), "alpha asks");
        desktop.pump();
        auto& dialog = desktop.shell().secret_dialog();
        require(dialog.is_open() && dialog.card().account == "fixture" && dialog.card().pill.key_name == "oauth-token" &&
                    dialog.card().ai_name == "alpha", "the ask is in the window's dialog");
        require(desktop.window().secrets()->facts_json().find("\"why\":\"to sign in\"") != std::string::npos,
                "the game reads what is asked, and why");
        // Typed, and sent on Return.
        for (const char* c = kValue; *c != 0; ++c) typed(desktop.window(), std::string(1, *c));
        require(dialog.card().pill.secret_bytes == kValue, "every key is the field's");
        require(drawn(desktop.window(), "alpha: to sign in"), "it says who asks, and why, where the person sees it");
        // More than one line, or more than fits, is refused whole: what was there stays as it was.
        typed(desktop.window(), "first\nsecond");
        typed(desktop.window(), std::string(17000, 'q'));
        require(dialog.card().pill.secret_bytes == kValue && !dialog.card().error_message.empty(), "no part of a bad paste");
        require(desktop.window().secrets()->facts_json().find(kValue) == std::string::npos, "the facts never hold it");
        std::vector<std::uint8_t> handover;
        require(desktop.window().save_handover(handover).ok(), "a handover with the dialog open");
        require(std::search(handover.begin(), handover.end(), kValue, kValue + 28) == handover.end(),
                "what is typed is in no handover");
        key(desktop.window(), 13);
        require(!dialog.is_open(), "the dialog goes on the press");
        desktop.pump();
        require(answers == std::vector<std::string>{"stored"}, "the asker hears stored");
        require(vault_value(server, "server", entry) == kValue && vault_value(server, "alpha", entry) == "(none)",
                "the vault holds it, under the importer's name, in the server's seat alone");
        nothing_on_disk(state.path, "after an answer");

        // Escape cancels, for the asker and every window.
        require(server.secrets()->ask(alpha_id, "fixture", "oauth-token", "", answered).empty(), "alpha asks again");
        desktop.pump();
        require(dialog.is_open(), "the dialog opens again");
        key(desktop.window(), 27);
        desktop.pump();
        require(!dialog.is_open() && answers.back() == "cancelled", "Escape cancels");

        // The vault's own entries are the AI's, in its own seat; names of the accounts' logins and of keys are refused.
        require(server.secrets()->ask_vault(beta_id, "EXAMPLE_KEY", answered, false).empty(), "beta asks for an entry");
        desktop.pump();
        require(dialog.is_open() && dialog.card().ai_name == "beta" &&
                    drawn(desktop.window(), "beta: Enter value for EXAMPLE_KEY (fixture)"), "beta's entry is asked for, as one");
        require(desktop.shell().paste_into_secret_dialog(kValue).is_ok(), "pasted");
        key(desktop.window(), 13);
        desktop.pump();
        require(answers.back() == "stored" && vault_value(server, "beta", "EXAMPLE_KEY") == kValue &&
                    vault_value(server, "alpha", "EXAMPLE_KEY") == "(none)", "in beta's seat alone");
        require(server.secrets()->ask_vault(beta_id, "SECOND_KEY", answered, /*by_child=*/true).empty(), "beta's sub-agent asks");
        desktop.pump();
        require(dialog.is_open() && drawn_from(desktop.window(), "beta: a sub-agent asks: enter"),
                "the card says that a sub-agent asks");
        key(desktop.window(), 27);
        desktop.pump();
        require(server.secrets()->ask_vault(beta_id, entry, answered, false) == signin::refusal::kNameTaken &&
                    server.secrets()->ask_vault(beta_id, "ID_BETA", answered, false) == signin::refusal::kNameTaken &&
                    server.secrets()->ask_vault(beta_id, "OAUTH_token", answered, false) == signin::refusal::kNameTaken,
                "an entry never takes a login's or a key's place, nor its looks");

        // The vault's pages: only of the session, AI and account that belong together now, whatever a window names.
        {
            signin::SecretValue reply;
            signin::PrivateAction show;
            show.kind = signin::PrivateActionKind::VaultShow;
            show.session = beta_id;
            show.ai = "beta";
            show.account = "fixture";
            show.name = "EXAMPLE_KEY";
            require(server.secrets()->vault_page(show, reply).empty() && reply.bytes() == kValue, "beta's own");
            reply.clear();
            auto other = show;
            other.session = alpha_id;
            require(!server.secrets()->vault_page(other, reply).empty() && reply.empty(), "not through alpha's session");
            other = show;
            other.ai = "alpha";
            require(!server.secrets()->vault_page(other, reply).empty() && reply.empty(), "nor as another AI");
            other = show;
            other.account = "another";
            require(!server.secrets()->vault_page(other, reply).empty() && reply.empty(), "nor on another account");
            other = show;
            other.name = entry;
            require(!server.secrets()->vault_page(other, reply).empty() && reply.empty(), "never an account's login");
            other.kind = signin::PrivateActionKind::VaultSet;
            other.secret = signin::SecretValue("fake-other-value");
            require(!server.secrets()->vault_page(other, reply).empty() && vault_value(server, "server", entry) == kValue, "nor over one");
            // An account chosen while a turn runs is the tab's from then on, here as in the window.
            require(server.drivers().submit_prompt(std::to_string(beta_id), "a turn", nullptr, false, clock.now_ms()).is_ok() &&
                        desktop.pump_until([&] { return server.drivers().session(std::to_string(beta_id))->open_turn != 0; }), ("a turn runs: " + [&] {
                            const auto* d = server.drivers().session(std::to_string(beta_id));
                            return "down " + std::to_string(d->driver_down) + " queue " + std::to_string(d->queue.size()) + " held " + std::to_string(d->sign_in_held) +
                                   " alive " + std::to_string(d->driver_alive) + " err " + d->last_error_message;
                        }()).c_str());
            const auto was = server.drivers().session(std::to_string(beta_id))->config;
            const auto choose = [&](const char* account) {
                drivers::DriverSessionManager::AccountChange change;
                change.next = {account, was.harness, was.binary, was.account_home, {}, {}, was.limited, was.api_billed};
                require(server.drivers().set_account(std::to_string(beta_id), std::move(change), clock.now_ms()).is_ok(), "chosen");
            };
            choose("another");
            other = show;
            require(!server.secrets()->vault_page(other, reply).empty() && reply.empty(), "not on the account before");
            other.account = "another";
            require(server.secrets()->vault_page(other, reply).empty() && reply.bytes() == kValue, "but on the one chosen");
            reply.clear();
            choose("fixture");
        }

        // A request left open when its window goes is shown by the next one.
        require(server.secrets()->ask(alpha_id, "fixture", "oauth-token", "", answered).empty(), "alpha asks once more");
        desktop.pump();
        require(dialog.is_open(), "shown");

        // The window ends and the server stays (/quit): it knows at once that no window is there to ask.
        server.sync_link_ended(desktop.link().server_side());
        require(!server.secrets()->window_linked(), "a window that ended is no taker, though its connection is still held");
    }
    require(!server.secrets()->window_linked(), "the window is gone");
    {
        Desktop desktop(server, config);
        auto& dialog = desktop.shell().secret_dialog();
        require(desktop.pump_until([&] { return dialog.is_open(); }), "the next window shows it");
        key(desktop.window(), 27);
        desktop.pump();
        desktop.select(desktop.tab("alpha"));

        // A sign-in: the provider refused the account; the person presses Sign in; the page opens in this window's
        // browser; the program's login is stored, and the account's sessions go on.
        std::vector<std::string> started;
        signin::SignInHub::Runner runner;
        runner.start = [&](std::uint64_t id, const std::string& account, bool) {
            started.push_back(account);
            server.secrets()->hub().sign_in_url(account, id, signin::SecretValue(kUrl));
        };
        server.secrets()->set_runner(std::move(runner), "fixture-host");
        server.secrets()->hub().report_signed_in("fixture", false);
        desktop.pump();
        auto& secrets = *desktop.window().secrets();
        require(secrets.facts_json().find("\"holder\":\"none\"") != std::string::npos && started.empty() && pages.empty(),
                "a sign-in is offered, and nothing starts by itself");
        secrets.sign_in(alpha_id, "fixture", "claude");
        desktop.pump();
        require(started == std::vector<std::string>{"fixture"} && pages == std::vector<std::string>{kUrl},
                "one press, one process, one page");
        const std::string facts = secrets.facts_json();
        require(facts.find("\"holder\":\"here\"") != std::string::npos && facts.find(kState) == std::string::npos &&
                    facts.find("https://") == std::string::npos, "the facts say whose it is, and no address");
        // Pressed again: the same page, no second process.
        secrets.sign_in(alpha_id, "fixture", "claude");
        desktop.pump();
        require(started.size() == 1 && pages.size() == 2 && pages[1] == kUrl, "pressed again, the page again");
        // Locked: the game is told nothing at all, and an ask waits.
        secrets.lock();
        require(secrets.facts_json() == "{}" && !secrets.ask() && secrets.device_code("fixture").empty(), "locked");
        secrets.unlock();
        server.secrets()->hub().sign_in_printed("fixture", signin::SecretValue(kLogin));
        desktop.pump();
        require(vault_value(server, "server", entry) == kLogin, "the login is stored");
        require(secrets.facts_json().find("\"sign_ins\":[]") != std::string::npos, "the offer is gone");
        nothing_on_disk(state.path, "after a sign-in");
    }
    // The words: every told value goes through the game's own file.
    const auto said = [&] {
        engine::UnifiedWindowEngine window(config);
        require(window.open().ok(), "a window of its own");
        return window.call_view("scripts/views/secret_words.star", "secret_dropped",
                                R"(["4","fixture","oauth-token","not-one-token"])");
    }();
    require(said.ok && said.result_json.find("not one token") != std::string::npos, "the words are Starlark's");
    server.close();
    nothing_on_disk(state.path, "after the server closed");
    return 0;
}

// A session its provider refused: nexus asks for the login itself, again when a window comes and at the next prompt.
// Only where a pasted login works: else nobody is asked for one.
void held(const std::string& repo_root, bool works) {
    test::Scratch state("nexus-secrets-held");
    (void)test::write_roster_fixtures(state.path, R"({"version":2,"ais":[{"name":"alpha","accounts":["acct-alpha"],"admin":true}]})");
    test::write_fixture(state.path / "nexus-config" / "accounts.json",
        R"({"version":3,"owner":"pat","accounts":[{"name":"acct-alpha","provider":"claude","billing":"subscription"}]})");
    test::PerSessionMockHost host([](const std::string&, std::string_view) { return std::vector<std::string>{}; });
    bus::ManualClock clock(1'700'000'000'000ULL);
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8d6";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    config.login_reaches_drivers = works;
    engine::UnifiedServerEngine server(config);
    const auto opened = server.open();
    if (!opened.ok()) throw std::runtime_error("server: " + opened.what);
    const auto ids = server.drivers().session_ids();
    require(ids.size() == 1, "alpha's one session");
    const std::string sid = ids.front();
    auto driver = server.drivers().session(sid)->config;
    driver.harness = drivers::Harness::Mock;
    require(server.drivers().create_or_update_session(std::move(driver)).is_ok(), "a mock driver");
    std::uint64_t turn = 0;
    require(server.drivers().submit_prompt(sid, "hello", &turn, false, clock.now_ms()).is_ok() && turn != 0, "a turn");
    drivers::proto::Error refused;
    refused.turn = turn;
    refused.code = drivers::proto::ErrorCode::NoCredential;
    refused.cause = "sign in required";
    host.enqueue_stdout("alpha", drivers::proto::encode_driver_message(refused));
    for (int i = 0; i < 50 && !server.drivers().session(sid)->sign_in_held; ++i) (void)server.tick_bus();
    require(server.drivers().session(sid)->sign_in_held, "held for its sign-in, with no window to say so");

    Desktop desktop(server, config);
    const auto alpha = desktop.tab("alpha");
    auto& dialog = desktop.shell().secret_dialog();
    if (!works) {
        for (int i = 0; i < 6; ++i) desktop.pump();
        require(!dialog.is_open(), "nobody is asked for a login that would change nothing");
        server.close();
        return;
    }
    require(desktop.pump_until([&] { return dialog.is_open(); }), "the window that comes later is asked");
    require(dialog.card().line == "acct-alpha has no login it can use: paste its oauth-token to sign it in", "in nexus's words");
    key(desktop.window(), 27);
    desktop.pump();
    desktop.pump();
    require(!dialog.is_open(), "Escape puts it away");
    desktop.select(alpha);
    desktop.type_and_submit(alpha, "again");
    require(desktop.pump_until([&] { return dialog.is_open(); }), "the next prompt asks again");
    // Blanks are not a value: the dialog stays, and takes the real one after.
    typed(desktop.window(), " ");
    key(desktop.window(), 13);
    require(dialog.is_open(), "blanks are not sent");
    key(desktop.window(), 8);
    typed(desktop.window(), kLogin);
    key(desktop.window(), 13);
    desktop.pump();
    require(!dialog.is_open() &&
                vault_value(server, "server", migration::canonical_vault_secret_name("acct-alpha", "oauth-token")) == kLogin,
            "the value is stored");
    desktop.pump();
    require(!server.drivers().session(sid)->sign_in_held && !dialog.is_open(), "the session goes on, and nothing more is asked");
    server.close();
}

double held_seconds = 100;      // the time of the frames and the input in enter_signs_in

// The provider refused the login: Enter in the tab signs in, and what is typed stays. A code that was not enough is said,
// the ready sound comes with the login, and an account beside another that is signed in is asked for by its email.
void enter_signs_in(const std::string& repo_root, const std::string& provider, bool email) {
    const bool claude = provider == "claude";
    const std::string mail = email ? R"(,"email":"pat@example.com")" : "";
    const std::string address = claude ? kUrl : "https://accounts.google.com/o/oauth2/auth?client_id=fake-client";
    test::Scratch state("nexus-secrets-enter");
    (void)test::write_roster_fixtures(state.path, R"({"version":2,"ais":[{"name":"alpha","accounts":["acct-alpha","acct-more"],"default":"acct-alpha","admin":true}]})");
    test::write_fixture(state.path / "nexus-config" / "accounts.json",
        R"({"version":3,"owner":"pat","accounts":[{"name":"acct-alpha","provider":")" + provider +
            R"(","billing":"subscription")" + mail + R"(},{"name":"acct-more","provider":")" + provider +
            R"(","billing":"subscription","email":"ada@example.com"}]})");
    test::write_fixture(state.path / "nexus-config" / "driver-launch.json",
                        R"({"version":1,"binaries":{")" + provider + R"(":"/bin/true"}})");
    test::PerSessionMockHost host([](const std::string&, std::string_view) { return std::vector<std::string>{}; });
    bus::ManualClock clock(1'700'000'000'000ULL);
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8d8";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    config.frame_time_override = [](std::uint64_t) {
        return std::chrono::steady_clock::time_point(
            std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(held_seconds)));
    };
    std::vector<std::string> pages;
    config.open_url = [&](const std::string& url) {
        pages.push_back(url);
        return true;
    };
    engine::UnifiedServerEngine server(config);
    const auto opened = server.open();
    if (!opened.ok()) throw std::runtime_error("server: " + opened.what);
    require(!server.drivers().session_ids().empty(), "alpha's session");
    const std::string sid = server.drivers().session_ids().front();
    auto driver = server.drivers().session(sid)->config;
    driver.harness = drivers::Harness::Mock;
    require(server.drivers().create_or_update_session(std::move(driver)).is_ok(), "a mock driver");
    auto& hub = server.secrets()->hub();
    std::vector<std::uint64_t> started;
    signin::SignInHub::Runner runner;
    runner.start = [&](std::uint64_t id, const std::string& account, bool) {
        started.push_back(id);
        hub.sign_in_url(account, id, signin::SecretValue(address));
    };
    server.secrets()->set_runner(std::move(runner), "fixture-host");

    std::vector<std::string> heard;     // outlives the window that raises into it
    Desktop desktop(server, config);
    const auto alpha = desktop.tab("alpha");
    desktop.select(alpha);
    desktop.shell().sounds().set_sink([&](const char* event) { heard.push_back(event); });
    std::uint64_t turn = 0;
    require(server.drivers().submit_prompt(sid, "hello", &turn, false, clock.now_ms()).is_ok() && turn != 0, "a turn");
    drivers::proto::Error refused;
    refused.turn = turn;
    refused.code = drivers::proto::ErrorCode::NoCredential;
    refused.cause = "sign in required";
    host.enqueue_stdout("alpha", drivers::proto::encode_driver_message(refused));
    require(desktop.pump_until([&] { return server.drivers().session(sid)->sign_in_held; }), "held for its sign-in");
    require(desktop.pump_until([&] { return desktop.window().sign_in_takes_send(); }), "the window knows");
    const auto turns = server.drivers().session(sid)->next_turn;

    typed(desktop.window(), "carry on");
    key(desktop.window(), 13);
    require(desktop.pump_until([&] { return pages.size() == 1; }), "Enter opens the page");
    if (claude && email) {
        require(pages[0].find("?email=pat%40example.com&selectAccount=true") != std::string::npos,
                "asked for by its email, beside the other account");
    } else {
        require(pages[0] == address, "the provider's own page");
    }
    require(desktop.shell().draft_for_session(alpha.session_id).text == "carry on", "what is typed stays");
    require(server.drivers().session(sid)->next_turn == turns && server.drivers().session(sid)->queue.empty(), "and nothing was sent");
    require(started.size() == 1, "one sign-in");

    // It does not finish: with a code given, that is said in the tab. The next page is opened as it came.
    auto& secrets = *desktop.window().secrets();
    if (!claude) {
        using AskKind = engine::WindowSecrets::AskKind;
        hub.sign_in_code_wanted("acct-alpha", started[0]);
        require(desktop.pump_until([&] { return secrets.ask() && secrets.ask()->kind == AskKind::Code; }), "the code is asked for");
        require(secrets.answer(*secrets.ask(), signin::SecretValue("fakeCode-123456")), "the code is sent");
        desktop.pump();
    }
    hub.sign_in_exited("acct-alpha", started[0], "it exited 1");
    require(desktop.pump_until([&] { return secrets.facts_json().find("\"holder\":\"none\"") != std::string::npos; }), "offered anew");
    require((secrets.facts_json().find("code-not-finished") != std::string::npos) == !claude, "a code that was not enough is said");
    require(heard.empty() || heard.back() != window::sound_event::kAccountSignedIn, "no sound for that");
    if (!claude) {
        // The code's card went without a key of his: what he types on is dropped until he can have seen it.
        key(desktop.window(), 13);
        for (int i = 0; i < 5; ++i) desktop.pump();
        require(pages.size() == 1, "an Enter as the card goes is not pressed in the tab");
        held_seconds += 1.5;
    }
    key(desktop.window(), 13);
    require(desktop.pump_until([&] { return pages.size() == 2; }), "Enter opens a fresh page");
    require(pages[1] == address, "as it came");
    require(secrets.facts_json().find("code-not-finished") == std::string::npos, "the press ends the notice");

    // Only a login that is there ends well, and only an account with no email needs no word of its provider's on whose it is.
    if (!claude || email) {
        server.close();
        return;
    }
    // Nothing is offered any more, for an AI's ask for the login is open: not signed in, and no sound.
    const auto nobody = [](const signin::SecretReply&) {};
    require(server.secrets()->ask(alpha.session_id, "acct-alpha", "oauth-token", "", nobody).empty(), "alpha asks for the login");
    hub.sign_in_exited("acct-alpha", started[1], "it exited 1");
    require(desktop.pump_until([&] { return secrets.facts_json().find("\"sign_ins\":[]") != std::string::npos; }), "nothing is offered");
    for (int i = 0; i < 5; ++i) desktop.pump();
    require(std::count(heard.begin(), heard.end(), std::string(window::sound_event::kAccountSignedIn)) == 0, "no sound without a login");
    if (desktop.shell().secret_dialog().is_open()) key(desktop.window(), 27);
    desktop.pump();
    hub.report_signed_in("acct-alpha", false);
    require(desktop.pump_until([&] { return desktop.window().sign_in_takes_send(); }), "offered once more");
    key(desktop.window(), 13);
    require(desktop.pump_until([&] { return pages.size() == 3; }), "Enter opens the page");
    hub.sign_in_printed("acct-alpha", signin::SecretValue(kLogin));
    require(desktop.pump_until([&] { return !heard.empty() && heard.back() == window::sound_event::kAccountSignedIn; }), "the ready sound");
    require(desktop.pump_until([&] { return !desktop.window().sign_in_takes_send(); }), "Enter is the prompt's again");
    server.close();
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    try {
        held(argv[1], true);
        held(argv[1], false);
        enter_signs_in(argv[1], "claude", true);
        enter_signs_in(argv[1], "claude", false);
        enter_signs_in(argv[1], "antigravity", false);
        return run(argv[1]);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "engine_desktop_secrets_test: %s\n", e.what());
        return 1;
    }
}
