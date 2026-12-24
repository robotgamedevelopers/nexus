// Mail is a prompt: mail for an AI whose driver is not running starts it, as a person's prompt does (v1.0.80: a message
// for a recipient that can take it opens a turn, src/sync/hub.cpp:1811-1818; a session with no driver gets one on its
// next prompt, src/server/drivers.cpp:1105-1130). Mail for an AI whose driver is down after a
// crash starts it too (row 2.6; v1 src/server/supervisor.cpp:2173). No upgrade is involved (swap row 3.10 pins the wake
// sink, app/engine/bus_wake_sink.cpp, EngineBusWakeSink::deliver).
//
// Unit test: in-memory window link, a fake process host, a manual clock, a state directory under the test's own
// working directory.
#include "desktop_test_harness.h"

#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;
namespace fs = std::filesystem;

constexpr char kBody[] = "Mail for beta, whose driver never started.";
constexpr char kBody3[] = "Mail for beta while the account is signed out.";
constexpr char kBody2[] = "Mail for beta while its driver is down.";

unsigned spawns_for(const PerSessionMockHost& host, std::string_view seat) {
    unsigned n = 0;
    for (const auto& spec : host.spawned_specs()) {
        if (fs::path(spec.cwd).filename().string() == seat) ++n;
    }
    return n;
}

bus::MessageStage stage_of(engine::UnifiedServerEngine& server, std::string_view subject) {
    bus::MessageStage stage = bus::MessageStage::Refused;
    for (const auto& m : server.bus().snapshot().messages) {
        if (m.subject == subject) stage = m.stage;
    }
    return stage;
}

void test_mail_starts_a_driver(const char* repo_root) {
    const fs::path dir = fs::current_path() / "mail-starts-driver";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    write_roster_fixtures(dir, R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},)"
                               R"({"name":"beta","accounts":["fixture"],"admin":true}]})");

    unsigned mail_sends = 0;
    unsigned down_sends = 0;
    unsigned out_sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "beta" && line.find(kBody) != std::string_view::npos) {
            ++mail_sends;
            return {R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"ms-1"}}})",
                    make_text_delta("Read ")};
        }
        if (seat == "beta" && line.find(kBody2) != std::string_view::npos) ++down_sends;
        if (seat == "beta" && line.find(kBody3) != std::string_view::npos) ++out_sends;
        return {};
    });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = dir.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2c3a1";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    {
        engine::UnifiedServerEngine server(config);
        const auto opened = server.open();
        if (!opened.ok()) throw std::runtime_error("open: " + opened.what);
        Desktop desktop(server, config);
        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        const std::string beta_sid = std::to_string(beta.session_id);
        require(host.spawned_specs().empty(), "no driver runs before any prompt");

        bus::SendRequest mail;
        mail.from_session = alpha.session_id;
        mail.to = "beta";
        mail.subject = "mail-starts-driver";
        mail.body = kBody;
        require(server.bus().send(mail).status.ok, "alpha's mail to beta was accepted");
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    return mail_sends == 1u;
                }, 64),
                "the mail reached beta: its driver was started for it");
        require(spawns_for(host, "beta") == 1u && spawns_for(host, "alpha") == 0u,
                "only beta's driver was started, once");
        enqueue_completion(host, "beta", "it.", "Read it.");
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* s = server.drivers().session(beta_sid);
                    return s && s->open_turn == 0;
                }, 64),
                "beta's mail turn ended");
        require(stage_of(server, "mail-starts-driver") == bus::MessageStage::Delivered && mail_sends == 1u,
                "the mail was delivered once");

        // A driver that is down after a crash is started for the mail, once.
        require(server.drivers().handle_driver_crash(beta_sid, "test: down").is_ok(), "beta's driver is down");
        require(server.drivers().session(beta_sid)->driver_down, "beta is down");
        mail.subject = "mail-to-down";
        mail.body = kBody2;
        require(server.bus().send(mail).status.ok, "alpha's second mail was accepted");
        for (unsigned i = 0; i < 6; ++i) {
            (void)server.tick_bus();
            desktop.pump(2);
        }
        require(down_sends == 1u && spawns_for(host, "beta") == 2u, "mail starts a driver that is down, once");
        require(stage_of(server, "mail-to-down") == bus::MessageStage::Delivered, "the mail was delivered");
        enqueue_completion(host, "beta", "Read.", "Read.");
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    return server.drivers().session(beta_sid)->open_turn == 0;
                }, 64),
                "beta's second mail turn ended");

        // alpha is refused for want of a login. The account is beta's too: mail for beta is held by the bus, with no
        // attempt at beta's driver on any pass, until the login lands (v1 Hub::holdReason, hub.cpp:2091-2095).
        const std::string alpha_sid = std::to_string(alpha.session_id);
        mail.from_session = beta.session_id;
        mail.to = "alpha";
        mail.subject = "mail-to-alpha";
        mail.body = "Mail for alpha.";
        require(server.bus().send(mail).status.ok, "beta's mail to alpha was accepted");
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    return server.drivers().session(alpha_sid)->open_turn != 0;
                }, 64),
                "alpha's turn opened");
        host.enqueue_stdout("alpha", R"({"type":"assistant","error":"authentication_failed","message":{"role":"assistant","content":[{"type":"text","text":"Not logged in"}]}})");
        host.enqueue_stdout("alpha", R"({"type":"result","subtype":"success","is_error":true,"result":"Not logged in"})");
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    return server.drivers().session(alpha_sid)->sign_in_held;
                }, 64),
                "alpha is held for a sign-in");
        require(!server.drivers().session(beta_sid)->sign_in_held && server.drivers().held_for_sign_in(beta_sid),
                "beta was not refused itself: its account was");
        mail.from_session = alpha.session_id;
        mail.to = "beta";
        mail.subject = "mail-while-out";
        mail.body = kBody3;
        require(server.bus().send(mail).status.ok, "alpha's third mail was accepted");
        for (unsigned i = 0; i < 6; ++i) {
            (void)server.tick_bus();
            desktop.pump(2);
        }
        for (const auto& m : server.bus().snapshot().messages) {
            if (m.subject == "mail-while-out") require(m.attempt == 0, "no attempt was made while signed out");
        }
        require(out_sends == 0u, "nothing reached beta while signed out");
        const auto stage = stage_of(server, "mail-while-out");
        require(stage == bus::MessageStage::Held, "the mail is held for the sign-in: stage " +
                                                      std::to_string(static_cast<int>(stage)));
        const auto* account = server.drivers().session(beta_sid);
        (void)server.drivers().clear_account_sign_in_hold(std::string(account->config.account), clock.now_ms());
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    return out_sends == 1u;
                }, 64),
                "it is given once the login landed");
    }
    fs::remove_all(dir, ec);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: app_engine_bus_mail_starts_driver_test <nexus source root>\n";
        return 2;
    }
    try {
        test_mail_starts_a_driver(argv[1]);
        std::cout << "mail starts driver: PASS\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "mail starts driver: FAIL: " << ex.what() << "\n";
        return 1;
    }
}
