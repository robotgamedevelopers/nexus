// The window's sync over a network session (app/engine/ssp_sync_bridge.h). A server that gives up on it, or cannot read
// it, ends that link and no more: the session, the server and the window stay, and the window is linked again.
//
//   slow      a window stops reading, and the server's outbox passes its bound (ChannelTransport::drop_link)
//   spoilt    the server as it runs (run_ssp_server_loop), sent bytes that are no frame, over loopback
#include "app/engine/ssp_sync_bridge.h"
#include "desktop_test_harness.h"

#include <atomic>
#include <chrono>
#include <deque>
#include <filesystem>
#include <iostream>
#include <thread>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;
namespace link = nexus::core::link;
using engine::SspSyncBridge;

class TestClock final : public link::Clock {
public:
    std::int64_t now_ms() override { return now; }
    std::int64_t now = 1000;
};

struct Packet {
    link::Endpoint from;
    std::vector<std::uint8_t> data;
};

class Port final : public link::DatagramTransport {
public:
    Port(link::Endpoint self, std::deque<Packet>& in, std::deque<Packet>& out) : self_(std::move(self)), in_(in), out_(out) {}
    link::Status send(const link::Endpoint&, const std::uint8_t* data, std::size_t size) override {
        out_.push_back({self_, std::vector<std::uint8_t>(data, data + size)});
        return {};
    }
    link::Status receive(link::Endpoint& from, std::vector<std::uint8_t>& out, bool& got) override {
        got = !in_.empty();
        if (!got) return {};
        from = in_.front().from;
        out = std::move(in_.front().data);
        in_.pop_front();
        return {};
    }

private:
    link::Endpoint self_;
    std::deque<Packet>&in_, &out_;
};

link::SessionOptions options(link::Role role, link::EpochStore& epochs) {
    link::SessionOptions o;     // as run_ssp_server_loop and run_ssp_client set them
    o.role = role;
    o.pacing_ms = 1;
    o.initial_rto_ms = 40;
    o.epochs = &epochs;
    if (role == link::Role::client) o.peer = {"10.0.0.99", 60001};
    return o;
}

void slow() {
    TestClock clock;
    std::deque<Packet> to_server, to_window;
    Port server_port({"10.0.0.99", 60001}, to_server, to_window), window_port({"10.0.0.10", 41000}, to_window, to_server);
    const std::vector<std::uint8_t> key(link::kAes256KeyBytes, 7);
    link::Aes256OcbCipher server_cipher, window_cipher;
    require(link::Aes256OcbCipher::create(key, server_cipher).ok() && link::Aes256OcbCipher::create(key, window_cipher).ok(), "ciphers");
    link::MemoryEpochStore server_epochs, window_epochs;
    link::Session server(options(link::Role::server, server_epochs), server_cipher, server_port, clock);
    link::Session client(options(link::Role::client, window_epochs), window_cipher, window_port, clock);
    SspSyncBridge server_bridge(server), window_bridge(client);

    store::MemFs fs;
    std::unique_ptr<store::Store> store;
    require(store::Store::open(fs, "slow", store::OpenOptions{}, store).is_ok(), "a store");
    sync::ServerOptions small;
    small.max_outbox_bytes = 256u * 1024u;
    auto syncer = std::make_unique<sync::ServerSync>(*store, server_bridge, small);
    require(syncer->start().is_ok(), "a sync");
    sync::WindowSync window(window_bridge);
    auto connection = window_bridge.connection_id();
    require(window.send_hello().is_ok(), "hello");

    int dropped = 0;
    const auto server_turn = [&] {
        clock.now += 5;
        require(server.tick().ok(), "the server's session goes on");
        const bool left = server_bridge.relink();
        (void)syncer->tick();
        if (server_bridge.take_dropped()) ++dropped;
        else if (!left) return;
        syncer = std::make_unique<sync::ServerSync>(*store, server_bridge, small);
        require(syncer->start().is_ok(), "another sync");
    };
    const auto window_turn = [&] {
        require(client.tick().ok(), "the window's session goes on");
        (void)window_bridge.relink();
        if (window_bridge.connection_id() != connection) {
            connection = window_bridge.connection_id();
            window.on_link_reconnected();
        }
        require(window.tick().is_ok(), "the window can read what it is sent");
    };
    const auto put = [&](const std::string& name, std::size_t size) {
        require(store->transact([&](store::Transaction& tx) { return tx.put("thing", name, store::Bytes(size, 'x')); }).is_ok(), "a record");
    };
    const auto until = [&](auto&& done, const char* what) {
        for (int i = 0; i < 20000; ++i) {
            server_turn();
            window_turn();
            if (done()) return;
        }
        throw std::runtime_error(what);
    };
    put("first", 10);
    until([&] { return window.ready() && window.get("thing", "first").has_value(); }, "the window is linked");

    for (int round = 1; round <= 2; ++round) {
        // More than the session and the outbox hold, and the window does nothing.
        (void)syncer->put_blob("image" + std::to_string(round), store::ByteSpan(store::Bytes(1024u * 1024u, 'x')));
        for (int i = 0; dropped < round && i < 200; ++i) server_turn();
        require(dropped == round, "the server gives up on a window that does not read");
        const std::string last = "last" + std::to_string(round);
        put(last, 10);
        until([&] { return window.ready() && window.get("thing", last).has_value(); }, "the window is linked again");
        require(window.list("thing").size() == store->list("thing").size(), "and has all there is");
    }
    // The window lets go with much of its own on the way: the channels do not end together, and none of the old link's
    // bytes, which are no frames, are read on the next.
    for (int round = 1; round <= 3; ++round) {
        const auto before = window_bridge.connection_id();
        const std::vector<std::uint8_t> junk(200u * 1024u, 0xA5);
        const char* channel = round == 1 ? sync::kChannelBlob : round == 2 ? sync::kChannelCmd : sync::kChannelState;
        require(window_bridge.send(channel, junk.data(), junk.size()).is_ok(), "much to send");
        window_bridge.let_go();
        const std::string last = "after" + std::to_string(round);
        put(last, 10);
        until([&] { return window.ready() && window.get("thing", last).has_value(); }, "a window that let go is linked again");
        require(window_bridge.connection_id() != before, "on another connection");
        for (int i = 0; i < 500; ++i) {
            server_turn();
            window_turn();
        }
        put(last + "b", 10);
        until([&] { return window.get("thing", last + "b").has_value(); }, "and stays so");
    }
    require(dropped == 2 && server.peer_restarts() == 0 && client.peer_restarts() == 0, "over one session");
}

void spoilt(const char* repo_root) {
    Scratch state("nexus-ssp-link"), away("nexus-ssp-link-window");
    write_roster_fixtures(state.path, R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true,"memory":false}]})");
    engine::EngineConfig config, window_config;
    config.state_dir = state.path.string();
    config.game_dir = config.repo_root = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2d7c9";
    PerSessionMockHost host{[](const std::string&, std::string_view) { return std::vector<std::string>{}; }};
    config.driver_process_host_override = &host;
    window_config.game_dir = window_config.repo_root = repo_root;
    window_config.state_dir = away.path.string();
    engine::UnifiedServerEngine server(config);
    require(server.open().ok() && server.grant_capability("pat", "registry.machine.add").ok(), "a server");

    const std::vector<std::uint8_t> key(link::kAes256KeyBytes, 9);
    const std::string ready = (state.path / "connect").string();
    std::atomic<int> ended{-1};
    std::thread loop([&] { ended = engine::run_ssp_server_loop(server, "127.0.0.1", 0, key, ready, 40000, config.state_dir, true); });
    struct Join {
        std::thread& t;
        ~Join() { if (t.joinable()) t.join(); }
    } join{loop};
    link::ConnectInfo info;
    for (int i = 0; i < 5000 && !engine::read_connect_file(ready, info).ok(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));

    link::Aes256OcbCipher cipher;
    link::UdpSocket udp;
    link::MemoryEpochStore epochs;
    require(link::Aes256OcbCipher::create(key, cipher).ok() && udp.open_client(false).ok(), "a client");
    auto o = options(link::Role::client, epochs);
    o.peer = {"127.0.0.1", info.port};
    link::Session session(o, cipher, udp, link::system_clock());
    link::ChannelId control = 0, calls = 0;
    require(session.open_channel("nexus.control", control).ok() && session.open_channel("nexus.mcp", calls).ok(), "channels");
    SspSyncBridge bridge(session);
    engine::UnifiedWindowEngine window(window_config);
    require(window.open(&bridge).ok(), "a window");
    std::string said;
    const auto until = [&](auto&& done, const char* what) {
        for (int i = 0; i < 8000; ++i) {
            require(session.tick().ok(), "the session goes on");
            (void)bridge.relink();
            (void)window.tick_window_sync();
            if (window.take_link_error()) bridge.let_go();
            std::string chunk;
            if (session.read_channel_string(calls, 262144, chunk).ok()) said += chunk;
            if (done()) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        throw std::runtime_error(std::string(what) + "; it had said " + said);
    };
    const auto add = [&](const std::string& machine) {
        said.clear();
        const std::string call = R"({"op":"starlark.call","module":"scripts/fleet/records.star","fn":"api_write","args":[{"op":"add",)"
            R"("kind":"machine","name":")" + machine + R"(","actor":"pat","reason":"test","fields":{"user":"pat","os":"linux",)"
            R"("arch":"x86_64","cores":64,"roles":["bench"]}}]})" "\n";
        require(session.write_channel(calls, call.data(), call.size()).ok(), "a call");
        until([&] { return said.find('\n') != std::string::npos; }, "the server answers a call");
        until([&] { return window.window_sync()->get("fleet_machine", machine).has_value(); }, "and the window has what it did");
    };
    until([&] { return window.window_sync()->ready(); }, "the window is linked");
    add("one");
    for (const char* machine : {"two", "three"}) {
        const auto before = bridge.connection_id();
        const std::vector<std::uint8_t> junk(3000, 0xA5);
        require(bridge.send(sync::kChannelState, junk.data(), junk.size()).is_ok(), "junk");
        until([&] { return bridge.connection_id() != before; }, "the server lets go of the link");
        add(machine);
    }
    // A link that comes back under another id has nothing of the old one's faults.
    window.link_failed("of the old link");
    bridge.set_connection_id(bridge.connection_id() + 1);
    (void)window.tick_window_sync();
    require(!window.take_link_error(), "the old link's fault is not the new one's");
    require(session.write_channel(control, "shutdown", 8).ok(), "the end");
    until([&] { return ended >= 0; }, "the server ends when it is asked");
    require(ended == 0, "and not before");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    try {
        slow();
        spoilt(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "app_engine_ssp_link_test: " << e.what() << "\n";
        return 1;
    }
    std::cout << "app_engine_ssp_link_test: passed\n";
    return 0;
}
