// The window's link comes back (engine/ssp_sync_bridge.h, UnifiedWindowEngine::tick_window_sync). A window on another
// machine asks for the images a reply names; the server reads them, its answers are lost, and the server restarts. The
// window must see the link that comes back as a new one, say hello on it and ask again: before it did, two lost answers
// held both of its places in flight for ever, and no image came again. An outage without a restart loses nothing and is
// no new link.
//
// The real server and window engines over a real pair of link::Sessions, joined by queues in memory and a clock the test
// advances: no socket, and nothing checked here depends on real time (the frames it renders read the real clock).
#include "desktop_test_harness.h"
#include "reply_image_id.h"

#include "app/engine/ssp_sync_bridge.h"
#include "core/link/link.h"

#include <cstdint>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;
namespace fs = std::filesystem;
namespace link = nexus::core::link;
using nexus::app::test::PerSessionMockHost;
using nexus::app::test::Scratch;
using nexus::app::test::require;
using nexus::app::test::write_fixture;
using nexus::app::test::write_roster_fixtures;

struct HandClock final : link::Clock {
    std::int64_t now = 1000;
    std::int64_t now_ms() override { return now; }
};

// The two ends' datagrams. `cut` loses all that is sent to the window from then on.
struct Wire {
    link::Endpoint window{"10.0.0.10", 41000}, server{"10.0.0.99", 60001};
    std::deque<std::vector<std::uint8_t>> to_window, to_server;
    bool cut = false;
    std::size_t lost = 0;
};

class Port final : public link::DatagramTransport {
public:
    Port(Wire& wire, bool window) : wire_(wire), window_(window) {}
    link::Status send(const link::Endpoint&, const std::uint8_t* data, std::size_t size) override {
        if (!window_ && wire_.cut) ++wire_.lost;
        else (window_ ? wire_.to_server : wire_.to_window).emplace_back(data, data + size);
        return {};
    }
    link::Status receive(link::Endpoint& from, std::vector<std::uint8_t>& out, bool& got) override {
        auto& queue = window_ ? wire_.to_window : wire_.to_server;
        got = !queue.empty();
        if (!got) return {};
        from = window_ ? wire_.server : wire_.window;
        out = std::move(queue.front());
        queue.pop_front();
        return {};
    }

private:
    Wire& wire_;
    bool window_;
};

// One end of the link: its cipher, its session and the bridge the engine speaks through. What outlives a restart (its
// epochs) is the caller's.
struct End {
    End(Wire& wire, bool window, const std::vector<std::uint8_t>& key, link::EpochStore& epochs, link::Clock& clock)
        : port(wire, window) {
        require(link::Aes256OcbCipher::create(key, cipher).ok(), "the link's cipher");
        link::SessionOptions options;
        options.role = window ? link::Role::client : link::Role::server;
        if (window) options.peer = wire.server;
        options.pacing_ms = 1;
        options.initial_rto_ms = 40;
        options.epochs = &epochs;
        session = std::make_unique<link::Session>(options, cipher, port, clock);
        bridge = std::make_unique<engine::SspSyncBridge>(*session);
    }
    Port port;
    link::Aes256OcbCipher cipher;
    std::unique_ptr<link::Session> session;
    std::unique_ptr<engine::SspSyncBridge> bridge;
};

class Rig {
public:
    explicit Rig(const engine::EngineConfig& config)
        : config_(config), window_end_(wire_, true, key_, window_epochs_, clock_), window_(config) {
        start_server();
        require(window_.open(&*window_end_.bridge).ok(), "open the window engine");
        require(until([&] { return window_.window_sync()->ready() && session() != 0; }), "the window shows its AI");
    }
    ~Rig() { stop_server(); }

    void start_server() {
        server_ = std::make_unique<engine::UnifiedServerEngine>(config_);
        const auto opened = server_->open();
        if (!opened.ok()) throw std::runtime_error("server open: " + opened.what);
        server_end_ = std::make_unique<End>(wire_, false, key_, server_epochs_, clock_);
        started_ = false;
    }

    void stop_server() {
        if (!server_) return;
        while (server_->async_jobs().run_next_manual_work()) {
        }
        (void)server_->drain_async_completions();
        server_->stop_sync_channel();
        server_.reset();
        server_end_.reset();
    }

    // The server's process is gone, and another starts on the same state.
    void restart_server() {
        stop_server();
        wire_.to_window.clear();
        wire_.to_server.clear();
        wire_.cut = false;
        start_server();
    }

    void step() {
        clock_.now += 20;
        // The server's loop, as run_ssp_server_loop has it.
        (void)server_end_->session->tick();
        if (server_end_->session->connected() && !started_) {
            sync::ServerOptions options;
            options.expose_kind = engine::remote_window_record_kind;
            require(server_->start_sync_channel(*server_end_->bridge, std::move(options)).ok(), "start the server's sync");
            started_ = true;
        }
        if (started_) server_->pump_sync();
        // The window's, as run_ssp_client has it, and a frame now and then.
        (void)window_end_.bridge->tick_link();
        (void)window_.tick_window_sync();
        if (++steps_ % 8 == 0) {
            std::vector<std::uint8_t> rgba;
            require(window_.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", steps_, 640,
                                                360, rgba, 1.0f, nullptr, true)
                        .ok(),
                    "render a frame");
        }
    }

    template <class Done>
    bool until(Done&& done, int most = 2000) {
        for (int i = 0; i < most; ++i) {
            if (done()) return true;
            step();
        }
        return done();
    }

    // The server reads what it was asked for, and its answers go out on the link.
    void answer(std::size_t asks) {
        if (!until([&] { return server_->server_sync() && server_->server_sync()->blobs_awaited() == asks; })) {
            std::string why = "the server has " + std::to_string(server_->server_sync()->blobs_awaited()) + " asks of " +
                              std::to_string(asks) + "; window ready " + std::to_string(window_.window_sync()->ready()) +
                              ", restarts " + std::to_string(restarts_seen()) + ", last error '" +
                              window_.window_sync()->last_error().message + "'";
            for (const auto& path : wanted_) {
                const auto* slot = images().find(path);
                if (slot == nullptr) continue;
                why += "\n  " + path + ": state " + std::to_string(static_cast<int>(slot->state)) + ", tries " +
                       std::to_string(slot->tries) + ", '" + slot->refusal_reason + "'";
            }
            throw std::runtime_error(why);
        }
        for (std::size_t i = 0; i < asks; ++i) require(server_->async_jobs().run_next_manual_work(), "a read ran");
        require(server_->drain_async_completions() == asks, "the reads were answered");
    }

    std::uint64_t session() const {
        for (const auto& tab : window_.shell().tab_strip().tabs()) {
            if (tab.group == window::TabGroup::Ai && tab.title == "alpha") return tab.session_id;
        }
        return 0;
    }
    void want(const std::string& path) {
        wanted_.push_back(path);
        (void)images().want(path, path, sync::reply_image_blob_id(session(), path), "", 1);
    }
    window::ReplyImageCache& images() { return window_.shell().image_cache(); }
    std::uint64_t restarts_seen() const { return window_end_.session->peer_restarts(); }
    std::uint64_t link_id() const { return window_end_.bridge->connection_id(); }
    Wire& wire() { return wire_; }

private:
    engine::EngineConfig config_;
    std::vector<std::uint8_t> key_ = std::vector<std::uint8_t>(link::kAes256KeyBytes, 7);
    HandClock clock_;
    Wire wire_;
    link::MemoryEpochStore window_epochs_, server_epochs_;
    End window_end_;
    std::unique_ptr<End> server_end_;
    std::unique_ptr<engine::UnifiedServerEngine> server_;
    engine::UnifiedWindowEngine window_;
    std::vector<std::string> wanted_;
    bool started_ = false;
    std::uint64_t steps_ = 0;
};

// A 1 by 1 PNG, `width` in its header alone: the window sizes it by that, so each file is told from the others.
std::vector<std::uint8_t> png(std::uint8_t width) {
    return {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, width, 0, 0, 0, 1, 8, 2,
            0, 0, 0, 0x90, 'w', 'S', 0xde, 0, 0, 0, 12, 'I', 'D', 'A', 'T', 8, 0xd7, 'c', 0xf8, 0xcf, 0xc0, 0, 0, 3, 1, 1,
            0, 0x18, 0xdd, 0x8d, 0xb0, 0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xae, 'B', '`', 0x82};
}

void run(const char* repo_root) {
    Scratch state("nexus-link-back");
    write_roster_fixtures(state.path,
                          R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
    PerSessionMockHost host([](const std::string&, std::string_view) -> std::vector<std::string> { return {}; });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.repo_root = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2c4a2";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    config.async_jobs_manual_executor = true;

    std::vector<fs::path> files;
    for (std::uint8_t i = 1; i <= 5; ++i) {
        files.push_back(state.path / "work" / "alpha" / ("plot" + std::to_string(i) + ".png"));
        fs::create_directories(files.back().parent_path());
        const auto bytes = png(i);
        write_fixture(files.back(), std::string(bytes.begin(), bytes.end()));
    }

    Rig rig(config);
    const auto want = [&](std::size_t i) { rig.want(files[i].string()); };
    const auto shown = [&](std::size_t i) {
        const auto* slot = rig.images().find(files[i].string());
        return slot != nullptr && slot->state == window::ReplyImageState::Shown && slot->original_bytes == png(static_cast<std::uint8_t>(i + 1));
    };
    const auto first_link = rig.link_id();

    // The way to the window is cut for a while, the server lives: the answer waits in the link and arrives. No new link.
    want(0);
    rig.wire().cut = true;
    rig.answer(1);
    for (int i = 0; i < 600; ++i) rig.step();   // 12 s, past the 8 that the link calls an outage
    require(rig.wire().lost > 0 && !shown(0), "the answer was sent and lost");
    rig.wire().cut = false;
    require(rig.until([&] { return shown(0); }), "after an outage the answer arrives by itself");
    require(rig.restarts_seen() == 0 && rig.link_id() == first_link, "an outage is no new link");

    // Three more, two of them asked for at once. Their answers are lost and the server restarts, twice.
    for (std::size_t i = 1; i < 4; ++i) want(i);
    for (std::uint64_t restart = 1; restart <= 2; ++restart) {
        rig.wire().cut = true;
        const auto lost = rig.wire().lost;
        rig.answer(2);
        for (int i = 0; i < 20; ++i) rig.step();
        require(rig.wire().lost > lost, "the answers were sent and lost");
        rig.restart_server();
        require(rig.until([&] { return rig.restarts_seen() == restart; }), "the window's link saw the restart");
        require(rig.link_id() == first_link + restart, "the link that came back is a new one");
    }
    rig.answer(2);
    require(rig.until([&] { return rig.images().in_flight_count() < 2; }), "a place in flight came free");
    rig.answer(1);
    require(rig.until([&] { return shown(1) && shown(2) && shown(3); }), "every image arrived");

    // And the window goes on as before.
    want(4);
    rig.answer(1);
    require(rig.until([&] { return shown(4); }), "an image first asked for on the new link");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: app_engine_desktop_link_reconnect_test <repo-root>\n";
        return 2;
    }
    try {
        run(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "app_engine_desktop_link_reconnect_test: " << e.what() << "\n";
        return 1;
    }
    std::cout << "app_engine_desktop_link_reconnect_test: passed\n";
    return 0;
}
