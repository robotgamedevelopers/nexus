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
        for (const char* c = kValue; *c != 0; ++c) require(dialog.type_char(*c).is_ok(), "a key in the field");
        require(desktop.window().secrets()->facts_json().find(kValue) == std::string::npos, "the facts never hold it");
        std::vector<std::uint8_t> handover;
        require(desktop.window().save_handover(handover).ok(), "a handover with the dialog open");
        require(std::search(handover.begin(), handover.end(), kValue, kValue + 28) == handover.end(),
                "what is typed is in no handover");
        key(desktop.window(), 13);
        require(!dialog.is_open(), "the dialog goes on the press");
        desktop.pump();
        require(answers == std::vector<std::string>{"stored"}, "the asker hears stored");
        require(vault_value(server, "alpha", entry) == kValue, "the vault holds it, under the importer's name");
        nothing_on_disk(state.path, "after an answer");

        // Escape cancels, for the asker and every window.
        require(server.secrets()->ask(alpha_id, "fixture", "oauth-token", "", answered).empty(), "alpha asks again");
        desktop.pump();
        require(dialog.is_open(), "the dialog opens again");
        key(desktop.window(), 27);
        desktop.pump();
        require(!dialog.is_open() && answers.back() == "cancelled", "Escape cancels");

        // The vault's own entries are the AI's, in its own seat; names of the accounts' logins and of keys are refused.
        require(server.secrets()->ask_vault(beta_id, "EXAMPLE_KEY", answered).empty(), "beta asks for an entry");
        desktop.pump();
        require(dialog.is_open() && dialog.card().ai_name == "beta", "beta's entry is asked for");
        require(desktop.shell().paste_into_secret_dialog(kValue).is_ok(), "pasted");
        key(desktop.window(), 13);
        desktop.pump();
        require(answers.back() == "stored" && vault_value(server, "beta", "EXAMPLE_KEY") == kValue &&
                    vault_value(server, "alpha", "EXAMPLE_KEY") == "(none)", "in beta's seat alone");
        require(server.secrets()->ask_vault(beta_id, entry, answered) == signin::refusal::kNameTaken &&
                    server.secrets()->ask_vault(beta_id, "ID_BETA", answered) == signin::refusal::kNameTaken,
                "an entry never takes a login's or a key's place");

        // A request left open when its window goes is shown by the next one.
        require(server.secrets()->ask(alpha_id, "fixture", "oauth-token", "", answered).empty(), "alpha asks once more");
        desktop.pump();
        require(dialog.is_open(), "shown");
    }
    require(!server.secrets()->window_linked(), "the window is gone");
    {
        Desktop desktop(server, config);
        // Its dialog has the keyboard already, so the tab's prompt never gets it (Desktop::select waits for that).
        require(desktop.shell().select_tab(desktop.tab("alpha").tab_id, 0).is_ok(), "alpha's tab");
        auto& dialog = desktop.shell().secret_dialog();
        require(desktop.pump_until([&] { return dialog.is_open(); }), "the next window shows it");
        key(desktop.window(), 27);
        desktop.pump();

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
        require(vault_value(server, "alpha", entry) == kLogin, "the login is stored");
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

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    try {
        return run(argv[1]);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "engine_desktop_secrets_test: %s\n", e.what());
        return 1;
    }
}
