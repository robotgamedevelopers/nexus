// v1.0.80 docs/secrets.md, "The flow" and "How an AI asks", src/sync/secrets.cpp
// (SecretDesk::ask, cancel) and drivers/rpc/nexus_rpc/secret_tool.py. Exercise the public
// tool over the synthetic seat and repeat with the dialog service as a control. Only the scratch
// roster and its made-up values are used. No vendor process, browser or real login.
#include "app/tests/desktop_test_harness.h"
#include "app/broker/json.h"
#include "app/engine/secret_service.h"
#include "app/engine/window_secrets.h"
#include "app/migration/handover.h"
#include "app/sync/session_action.h"
#include "nexus/vault/vault.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace {
using namespace nexus::app;
using namespace nexus::app::test;
namespace ci = nexus::core::interface;
using Replies = std::vector<std::string>;
constexpr char kExample[] = "made-up-desktop-day-answer";
constexpr char kReason[] = "to continue the example";

std::string outcome(const std::string& line, std::int64_t request) {
    broker::JsonValue doc;
    std::string why, text;
    std::int64_t id = 0;
    require(broker::parse_json(line, doc, why) && doc.get_int("id", id) && id == request,
            "the tool answered the right call");
    const auto* result = doc.find("result");
    const auto* parts = result ? result->find("content") : nullptr;
    bool error = false;
    if (result) (void)result->get_bool("isError", error);
    require(!error && parts && parts->is_array() && parts->array_val.size() == 1 &&
                parts->array_val.front().get_string("text", text),
            "one tool result");
    require(line.find(kExample) == std::string::npos, "the tool reply carries no value");
    return text;
}

void run(const char* repo, const std::string& scene, bool direct) {
    Scratch state("desktop-ask");
    write_roster_fixtures(state.path, R"({"version":2,"ais":[
        {"name":"alpha","accounts":["fixture"],"admin":true},
        {"name":"beta","accounts":["fixture"],"admin":true}]})");
    PerSessionMockHost host([](const std::string&, std::string_view line) -> Replies {
        if (line.find("\"interrupt\"") != std::string_view::npos)
            return {R"({"type":"result","subtype":"success","is_error":false,"result":"done"})"};
        if (line.find("Start the example") != std::string_view::npos)
            return {R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"m"}}})",
                    make_text_delta("working ")};
        return {};
    });
    bus::ManualClock clock;
    engine::EngineConfig cfg;
    cfg.state_dir = state.path.string();
    cfg.login_home = (state.path / "login-home").string();
    std::filesystem::create_directories(cfg.login_home);
    cfg.login_reach_override = [](const std::string&) { return std::string{}; };
    cfg.game_dir = repo;
    cfg.day1_bridge_nova_clis = false;
    cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8d5";
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    cfg.local_roster_window = true;
    engine::UnifiedServerEngine server(cfg);
    require(server.open().ok(), "open scratch store");
    auto win = std::make_unique<Desktop>(server, cfg);
    auto start = [&](const char* ai) {
        const auto tab = win->tab(ai);
        win->type_and_submit(tab, "Start the example");
        const auto sid = std::to_string(tab.session_id);
        require(win->pump_until([&] {
            const auto* s = server.drivers().session(sid);
            return s && s->driver_alive && s->open_turn;
        }), "the requesting turn is open");
        require(server.drivers().active_seat_mcp(sid), "the mock driver has its own endpoint");
        require(server.secrets() && server.secrets()->window_linked(), "the desktop can take an ask");
        return tab.session_id;
    };
    auto ask = [&](std::uint64_t sid, int id) {
        auto replies = std::make_shared<Replies>();
        if (direct) {
            const auto reason = server.secrets()->ask(sid, "fixture", "oauth-token", kReason,
                [replies](const signin::SecretReply& r) {
                    replies->push_back(r.stored ? "stored" : "refused: " + r.reason);
                });
            if (!reason.empty()) replies->push_back("refused: " + reason);
            return replies;
        }
        const std::string rpc = R"({"jsonrpc":"2.0","id":)" + std::to_string(id) +
            R"(,"method":"tools/call","params":{"name":"nexus_ask_secret","arguments":)"
            R"({"account":"fixture","what":"oauth-token","why":")" + kReason + R"("}}})";
        auto immediate = server.seat_endpoints()->send_virtual_request(std::to_string(sid), false, rpc,
            [replies](std::string reply) { replies->push_back(std::move(reply)); });
        if (!immediate.empty()) replies->push_back(std::move(immediate));
        return replies;
    };
    auto card = [&](const char* ai) {
        require(win->pump_until([&] { return win->shell().secret_dialog().is_open(); }),
                "nexus_ask_secret opens the window card");
        const auto request = win->window().secrets()->ask();
        require(request && request->id && request->asker == ai && request->account == "fixture" &&
                request->what == "oauth-token" && request->why == kReason, "the pending request is identified");
        const auto& shown = win->shell().secret_dialog().card();
        require(shown.ai_name == ai && shown.account == "fixture" && shown.pill.key_name == "oauth-token",
                "the card names the right AI, account and field");
        return request->id;
    };
    auto type = [&] {
        ci::Input input;
        input.kind = ci::InputKind::text;
        for (const char c : std::string_view(kExample)) {
            input.text.assign(1, c);
            win->window().route_input(input);
        }
        const auto& pill = win->shell().secret_dialog().card().pill;
        require(pill.secret_bytes == kExample && !pill.masked_display().empty() &&
                pill.masked_display().find(kExample) == std::string::npos, "masked field took the example");
    };
    auto press = [&](std::uint32_t key) {
        ci::Input input;
        input.kind = ci::InputKind::key_down;
        input.key_sym = key;
        win->window().route_input(input);
        require(!win->shell().secret_dialog().is_open(), "the card closed on the key");
        win->pump();
    };
    auto expect = [&](const std::shared_ptr<Replies>& replies, int id, const char* text) {
        require(win->pump_until([&] { return !replies->empty(); }), "the waiting call was answered");
        win->pump();
        require(replies->size() == 1 && (direct ? replies->front() : outcome(replies->front(), id)) == text, "one answer, in v1's words");
    };
    auto kept = [&] {
        // Only the test fixture's disposable server seat, as in engine_desktop_secrets_test.
        vault::PqIdentity identity;
        vault::SecretBytes bytes;
        const auto name = migration::canonical_vault_secret_name("fixture", "oauth-token");
        require(server.vault().load_local_identity("server", identity).ok() &&
                server.vault().unwrap_secret({}, "server", name, identity, bytes).ok(), "fixture remains readable");
        return bytes.view_utf8() == kExample;
    };

    const auto alpha = start("alpha");
    const auto beta = scene == "two_tabs" ? start("beta") : 0;
    const auto first = ask(alpha, 1);
    require(first->empty(), "nexus_ask_secret waits for the window instead of answering immediately");
    const auto original = card("alpha");
    require(first->empty(), "asking waits for the person");
    if (scene == "two_tabs") {
        require(beta && beta != alpha, "distinct tabs");
        const auto other = ask(beta, 2);
        expect(other, 2, "refused: busy");
        require(card("alpha") == original && first->empty(), "the first request kept its place");
    } else if (scene == "restart" || scene == "reopen") {
        type();
        win.reset();
        if (scene == "restart") {
            server.stop();
            require(server.open().ok(), "restart during the ask");
        }
        win = std::make_unique<Desktop>(server, cfg);
        if (scene == "restart") {
            require(!win->shell().secret_dialog().is_open() && !win->window().secrets()->ask() && !kept(),
                    "an open request ended with its server");
            const auto next = ask(start("beta"), 2);
            require(card("beta") > original, "the next request has a fresh id");
            press(27);
            expect(next, 2, "refused: cancelled");
            require(!kept(), "the old input never satisfied a new request");
            return;
        }
        require(card("alpha") == original && win->shell().secret_dialog().card().pill.secret_bytes.empty() &&
                    first->empty() && !kept(), "the same request reopened without the unsent text");
    } else if (scene == "stop") {
        // The ask outlives its asker. A stop ends the turn, whereas Escape cancels the request.
        require(win->window().send_session_action(sync::kCmdSessionStop, alpha).is_ok(), "send stop");
        require(win->pump_until([&] {
            const auto* s = server.drivers().session(std::to_string(alpha));
            return s && s->stopped_by_person && !s->open_turn;
        }), "the asking turn ended");
        require(card("alpha") == original, "the person can still answer");
    } else {
        require(scene == "cancel" || scene == "answer", "known scene");
    }
    type();
    const bool cancel = scene == "cancel";
    press(cancel ? 27 : 13);
    if (scene != "stop") expect(first, 1, cancel ? "refused: cancelled" : "stored");
    win->pump();
    require(!win->shell().secret_dialog().is_open() && kept() == !cancel, "only Enter stored the example");
    if (scene == "answer") {
        win.reset();
        server.stop();
        require(server.open().ok() && kept(), "stored survives a server restart");
    }
    if (scene == "stop")
        require(server.drivers().session(std::to_string(alpha))->stopped_by_person, "the answer did not resume work");
}
}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 3 || (argc == 4 && std::string_view(argv[3]) == "direct"), "repo and scenario");
        run(argv[1], argv[2], argc == 4);
        return 0;
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "ask day: %s\n", ex.what());
        return 1;
    }
}
