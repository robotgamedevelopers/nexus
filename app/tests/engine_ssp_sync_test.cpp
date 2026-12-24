// Sync over the UDP link as the engine runs it: a ServerSync and a WindowSync, each on engine's own SspSyncBridge over a
// real core link::Session, the two joined by queues in memory and a clock the test advances (no socket, no real time).
// The link's queue takes 256 KiB, whole or not at all. A record, a changed record and a command larger than that each
// arrive, and a state many times larger than what the server may hold for a window: without FramePieces the first frame
// past the queue is refused for ever and the window is never ready.
#include "app/engine/ssp_sync_bridge.h"
#include "app/store/fs.h"
#include "app/store/store.h"

#include "check.h"

#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

namespace engine = nexus::app::engine;
namespace link = nexus::core::link;
namespace store_ns = nexus::app::store;
namespace sync_ns = nexus::app::sync;

namespace {

class TestClock final : public link::Clock {
public:
    std::int64_t now_ms() override { return now_; }
    void advance(std::int64_t delta) { now_ += delta; }

private:
    std::int64_t now_ = 1000;
};

struct Packet {
    link::Endpoint from;
    std::vector<std::uint8_t> data;
};

struct Wire {
    link::Endpoint client_ep{"10.0.0.10", 41000};
    link::Endpoint server_ep{"10.0.0.99", 60001};
    std::deque<Packet> to_server, to_client;
};

class Port final : public link::DatagramTransport {
public:
    Port(Wire& wire, bool client) : wire_(wire), client_(client) {}
    link::Status send(const link::Endpoint&, const std::uint8_t* data, std::size_t size) override {
        (client_ ? wire_.to_server : wire_.to_client)
            .push_back(Packet{client_ ? wire_.client_ep : wire_.server_ep, std::vector<std::uint8_t>(data, data + size)});
        return link::Status{};
    }
    link::Status receive(link::Endpoint& from, std::vector<std::uint8_t>& out, bool& got) override {
        auto& queue = client_ ? wire_.to_client : wire_.to_server;
        got = !queue.empty();
        if (!got) return link::Status{};
        from = queue.front().from;
        out = std::move(queue.front().data);
        queue.pop_front();
        return link::Status{};
    }

private:
    Wire& wire_;
    bool client_;
};

struct Pair {
    Wire wire;
    TestClock clock;
    Port client_port{wire, true}, server_port{wire, false};
    link::Aes256OcbCipher client_cipher, server_cipher;
    link::MemoryEpochStore client_epochs, server_epochs;
};

link::SessionOptions options(link::Role role, const link::Endpoint& peer, link::EpochStore& epochs) {
    link::SessionOptions o;  // as run_ssp_server_loop and run_ssp_client set them
    o.role = role;
    o.peer = peer;
    o.pacing_ms = 1;
    o.initial_rto_ms = 40;
    o.epochs = &epochs;
    return o;
}

store_ns::Bytes bytes_of(const std::string& s) { return store_ns::Bytes(s.begin(), s.end()); }

void test_frames_past_the_links_queue_arrive() {
    Pair pair;
    std::vector<std::uint8_t> key(32, 0x41);
    CHECK(link::Aes256OcbCipher::create(key, pair.client_cipher).ok());
    CHECK(link::Aes256OcbCipher::create(key, pair.server_cipher).ok());
    link::Session client(options(link::Role::client, pair.wire.server_ep, pair.client_epochs), pair.client_cipher,
                         pair.client_port, pair.clock);
    link::Session server(options(link::Role::server, link::Endpoint{}, pair.server_epochs), pair.server_cipher,
                         pair.server_port, pair.clock);

    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "ssp-sync", store_ns::OpenOptions{}, store).is_ok());
    const auto put = [&](const std::string& name, const std::string& text) {
        CHECK(store->transact([&](store_ns::Transaction& tx) { return tx.put("cards", name, bytes_of(text)); }).is_ok());
    };
    const std::string large(700001, 'l');
    CHECK(large.size() > link::kDefaultTxQueueLimit);
    put("large", large);
    for (int i = 0; i < 40; ++i) put("c" + std::to_string(i), std::string(30000, static_cast<char>('a' + i % 26)));

    engine::SspSyncBridge at_server(server), at_window(client);
    sync_ns::ServerOptions so;
    so.max_outbox_bytes = 64u * 1024u;
    sync_ns::ServerSync srv(*store, at_server, so);
    std::string commanded;
    srv.set_command_handler([&](const sync_ns::SyncCommand& c, store_ns::Transaction&, sync_ns::CommandResult& r) {
        commanded.assign(c.payload.begin(), c.payload.end());
        r.cmd_seq = c.cmd_seq;
        r.accepted = true;
        return store_ns::Status::ok();
    });
    CHECK(srv.start().is_ok());
    sync_ns::WindowSync win(at_window);
    const auto run = [&](auto&& done) {
        for (int i = 0; i < 200000 && !done(); ++i) {
            CHECK(client.tick().ok());
            CHECK(server.tick().ok());
            CHECK(win.tick().is_ok());
            CHECK(srv.tick().is_ok());
            pair.clock.advance(1);
        }
        return done();
    };
    CHECK(run([&] { return win.ready(); }));
    CHECK(win.list("cards").size() == 41);
    CHECK(win.get("cards", "large")->value == bytes_of(large));

    const std::string changed(800001, 'm');
    put("large", changed);
    CHECK(run([&] { return win.get("cards", "large")->value == bytes_of(changed); }));

    const std::string prompt(600001, 'p');
    CHECK(win.send_command("say", bytes_of(prompt)).is_ok());
    CHECK(run([&] { return win.pending_command_count() == 0; }));
    CHECK(commanded == prompt);
    CHECK(srv.links_dropped() == 0 && srv.snapshots_sent() == 1);
    srv.stop();
}

}  // namespace

int main() {
    test_frames_past_the_links_queue_arrive();
    return check::finish("app_engine_ssp_sync_test");
}
