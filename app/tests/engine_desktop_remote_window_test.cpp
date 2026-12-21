#include "desktop_test_harness.h"

#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <memory>
#include <thread>

#if defined(NEXUS_TRAVEL_TAILNET)
namespace travel {
struct TailnetBridge;
TailnetBridge* bridge_start(unsigned short server_port);
unsigned short bridge_port(TailnetBridge*);
bool bridge_down(TailnetBridge*);
bool bridge_up(TailnetBridge*);
void bridge_destroy(TailnetBridge*);
}  // namespace travel
#endif

namespace {

using namespace nexus::app;
using test::require;
using namespace std::chrono_literals;
namespace ci = nexus::core::interface;
namespace link = nexus::core::link;

constexpr char kLoopback[] = "127.0.0.1";
constexpr char kPrompt[] = "What happened while travelling?";
[[maybe_unused]] constexpr char kPrefix[] = "The train ";
constexpr char kReply[] = "The train arrived.";
constexpr char kDraft[] = "An unfinished follow-up";
constexpr char kPeer[] = "peer arrival notice";
constexpr char kPeerReply[] = "arrival confirmed";

// Only the listener thread touches the server and mock while serving. Join
// before advancing the driver offline or inspecting delivery counts.
struct Listener {
    std::atomic<bool> stop{false};
    std::future<int> result;

    ~Listener() {
        stop = true;
        if (result.valid()) result.wait();
    }

    void start(engine::UnifiedServerEngine& server, const std::string& dir, std::uint16_t port) {
        stop = false;
        const auto ready = dir + "/ready";
        std::filesystem::remove(ready);
        result = std::async(std::launch::async, [this, &server, dir, ready, port] {
            std::vector<std::uint8_t> key;
            bool created = false;
            require(engine::load_or_create_link_key(dir + "/desktop-link.key", key, &created).ok(),
                    "initialize temporary server");
            const int rc = engine::run_ssp_server_loop(server, kLoopback, port, key, ready, 55000,
                                                       dir, created, false, {}, true, &stop);
            link::secure_zero(key.data(), key.size());
            return rc;
        });
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (!std::filesystem::exists(ready)) {
            require(result.wait_for(2ms) != std::future_status::ready, "loopback listener exited at startup");
            require(std::chrono::steady_clock::now() < deadline, "loopback listener startup timed out");
        }
    }

    void join() {
        stop = true;
        require(result.get() == 0, "loopback listener failed");
    }
};

void run(const char* root) {
    test::Scratch studio("nexus-remote-studio");
    test::Scratch laptop("nexus-remote-client");
    test::write_roster_fixtures(studio.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");
    unsigned prompts = 0;
    unsigned notices = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "beta" && line.find(kPrompt) != std::string_view::npos) {
            ++prompts;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"trip"}}})",
#if defined(NEXUS_TRAVEL_TAILNET)
                test::make_text_delta(kReply),
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                R"({"type":"result","subtype":"success","is_error":false,"result":"The train arrived."})"};
#else
                test::make_text_delta(kPrefix)};
#endif
        }
        if (seat == "alpha" && line.find(kPeer) != std::string_view::npos) {
            ++notices;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"notice"}}})",
                test::make_text_delta(kPeerReply)};
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig cfg;
    cfg.game_dir = root;
    cfg.day1_bridge_nova_clis = false;
    cfg.state_dir = studio.path.string();
    cfg.driver_process_host_override = &host;
    cfg.clock_override = &clock;
    cfg.allow_window_prompt = [](const auto&, const auto& ai) {
        return ai == "alpha" || ai == "beta";
    };
    engine::UnifiedServerEngine server(cfg);
    require(server.open().ok(), "open synthetic server");
    std::uint64_t alpha = 0, beta = 0;
    for (const auto& session : server.bus().snapshot().sessions) {
        if (session.ai_name == "alpha") alpha = session.id;
        if (session.ai_name == "beta") beta = session.id;
    }
    require(alpha && beta && alpha != beta, "two distinct server sessions");
    require(server.drivers().start_driver(std::to_string(alpha)).is_ok(), "start peer driver");
    (void)server.tick_bus();
    bus::SendRequest notice;
    notice.from_session = beta;
    notice.to = "alpha";
    notice.subject = "Arrival";
    notice.body = kPeer;
    require(server.bus().send(notice).status.ok, "send peer notice");
    for (unsigned i = 0; i < 32 && !notices; ++i) (void)server.tick_bus();
    require(notices == 1, "deliver peer notice");
    test::enqueue_completion(host, "alpha", "", kPeerReply);
    for (unsigned i = 0; i < 8; ++i) (void)server.tick_bus();

    Listener listener;
    listener.start(server, cfg.state_dir, 0);
    link::ConnectInfo endpoint;
    require(engine::read_connect_file(cfg.state_dir + "/ready", endpoint).ok(), "read temporary endpoint");
    auto port = endpoint.port;
#if defined(NEXUS_TRAVEL_TAILNET)
    std::unique_ptr<travel::TailnetBridge, decltype(&travel::bridge_destroy)> bridge(
        travel::bridge_start(port), travel::bridge_destroy);
    require(bridge != nullptr, "start tailnet bridge");
    port = travel::bridge_port(bridge.get());
#endif
    engine::EngineConfig local;
    local.game_dir = root;
    local.day1_bridge_nova_clis = false;
    local.state_dir = laptop.path.string();
    local.fold_peer_talk = true;
    local.composer_checkpoint_path = local.state_dir + "/composer.bin";
    engine::RemoteWindowClient client;
    const auto opened = client.open(local, kLoopback, port, endpoint.key);
    link::secure_zero(endpoint.key.data(), endpoint.key.size());
    if (!opened.ok()) throw std::runtime_error("open remote window: " + opened.what);
    auto* const win = &client.window();
    auto* const replica = win->window_sync();
    require(replica != nullptr, "remote window owns a sync replica");

    std::uint64_t frame = 0;
    std::vector<std::uint8_t> pixels;
    const auto pump = [&] {
        if (const auto st = client.pump(); !st.ok()) throw std::runtime_error("remote pump: " + st.what);
        require(&client.window() == win && win->window_sync() == replica, "window and replica must survive");
        require(win->render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "",
                                         ++frame, 640, 360, pixels, 1.0f, nullptr, true).ok(),
                "render remote desktop");
        std::this_thread::sleep_for(2ms);
    };
    const auto until = [&](auto predicate, const char* message) {
        const auto deadline = std::chrono::steady_clock::now() + 12s;
        do {
            pump();
            if (predicate()) return;
        } while (std::chrono::steady_clock::now() < deadline);
        throw std::runtime_error(message);
    };
    auto& shell = win->shell();
    const auto& tabs = shell.tab_strip();
    until([&] {
        return client.connected() && replica->ready() && tabs.roster_tab_id("alpha") && tabs.roster_tab_id("beta");
    }, "remote roster never arrived");
    const auto beta_tab = tabs.roster_tab_id("beta");
    const auto type = [&](std::uint64_t sid, const char* text) {
        require(shell.focused_composer_session() == sid, "selected composer focused");
        ci::Input input;
        input.kind = ci::InputKind::text;
        input.text = text;
        win->route_input(input);
        require(shell.draft_for_session(sid).text == text, "keyboard input in selected composer");
    };
    require(shell.select_tab(tabs.roster_tab_id("alpha"), 0).is_ok(), "select alpha");
    pump();
    type(alpha, "background draft");
    require(shell.select_tab(beta_tab, 0).is_ok(), "select beta");
    pump();
    type(beta, kPrompt);
#if defined(NEXUS_TRAVEL_TAILNET)
    require(travel::bridge_down(bridge.get()), "interrupt tailnet before submission");
#endif
    ci::Input enter;
    enter.kind = ci::InputKind::key_down;
    enter.key_sym = 13;
    win->route_input(enter);
#if defined(NEXUS_TRAVEL_TAILNET)
    // Keep pumping through the production outage threshold. A short gap
    // could recover with a single retransmission before either peer noticed.
    until([&] { return !client.connected(); }, "window never observed the tailnet outage");
    const auto* offline = shell.find_transcript_for_session(beta);
    require(!offline || (offline->streaming_text().empty() && offline->committed_entries().empty()),
            "no reply through interrupted bridge");
    require(travel::bridge_up(bridge.get()), "restore tailnet");
#else
    until([&] {
        const auto* tx = shell.find_transcript_for_session(beta);
        return shell.draft_for_session(beta).text.empty() && tx &&
               test::is_visible_stream_prefix(tx->streaming_text(), kPrefix);
    }, "remote prompt did not stream");
    listener.join();
    require(prompts == 1, "single prompt reached the driver");
    type(beta, kDraft);
    pump();
    test::enqueue_completion(host, "beta", "arrived.", kReply);
    for (unsigned i = 0; i < 8; ++i) (void)server.tick_bus();
    const auto* completed = server.drivers().session(std::to_string(beta));
    require(completed && completed->open_turn == 0 && completed->next_turn == 2, "reply settled offline");
    listener.start(server, cfg.state_dir, endpoint.port);
#endif
    const auto exact_reply = [&] {
        const auto* tx = shell.find_transcript_for_session(beta);
        return tx && tx->streaming_text().empty() && tx->committed_entries().size() == 2 &&
               tx->committed_entries()[0].text == kPrompt && tx->committed_entries()[1].text == kReply;
    };
    until([&] { return client.connected() && replica->ready() && exact_reply(); },
          "same desktop did not recover the settled reply");
#if defined(NEXUS_TRAVEL_TAILNET)
    until([&] { return shell.draft_for_session(beta).text.empty(); }, "accepted prompt still in composer");
    type(beta, kDraft);
#endif
    // Inspect the replica before shell rendering filters. Request the full
    // view as a positive control, then fold it again and require both texts gone.
    const auto projected = [&](bool folded) {
        const auto row = replica->get(sync::kKindSessionTranscript, std::to_string(alpha));
        if (!replica->ready() || !row) return false;
        const std::string bytes(row->value.begin(), row->value.end());
        return (bytes.find(kPeer) == std::string::npos) == folded &&
               (bytes.find(kPeerReply) == std::string::npos) == folded;
    };
    require(projected(true), "reconnected replica exposed folded peer conversation");
    shell.set_hide_mode(false);
    until([&] { return projected(false); }, "full projection missing peer notice or answer");
    shell.set_hide_mode(true);
    until([&] { return projected(true); }, "server did not remove folded peer conversation");
    listener.join();
    const auto* driver = server.drivers().session(std::to_string(beta));
    require(prompts == 1 && notices == 1 && driver && driver->open_turn == 0 &&
            driver->next_turn == 2 && exact_reply(), "replayed prompt or reply");
    require(tabs.active_tab() && tabs.active_tab()->tab_id == beta_tab &&
            shell.focused_composer_session() == beta && shell.draft_for_session(beta).text == kDraft &&
            shell.draft_for_session(alpha).text == "background draft",
            "local selection, focus and unfinished draft survived");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    try {
        run(argv[1]);
        std::cout << "remote desktop window: PASS\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "remote desktop window: FAIL: " << error.what() << '\n';
        return 1;
    }
}
