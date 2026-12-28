// The link's epochs across restarts (CoreLinkEpoch.tla): a unit test, so no real time, no sockets and no network; the
// sessions run on a simulated wire and a test clock, and the file store writes only inside this test's own directory.
//   - no nonce is ever sent twice under one key, by any incarnation of a sender, at any counter width;
//   - a restarted peer (client, server or both) reconnects every time, however long it was down (no 70-minute wrap);
//   - a packet recorded before a restart is never taken in after it (the floor);
//   - the file store keeps its epochs and floor, is 0600, and is never reset under a key that may have been used: a
//     missing file under an older key, a file for another key and one it cannot read are refused; a new key with no
//     file starts, and its file exists from the open on.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "check.h"
#include "crypto/pq_sign.h"
#include "link/link.h"
#include "platform/platform.h"

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

#define CHECK_LINK_OK(status)                                                      \
    do {                                                                           \
        const nexus::core::link::Status st_ = (status);                            \
        check::report(st_.ok(), #status, __FILE__, __LINE__, st_.what);            \
    } while (0)

namespace link = nexus::core::link;

namespace {

class TestClock final : public link::Clock {
public:
    std::int64_t now_ms() override { return now_; }
    void advance(std::int64_t delta) { now_ += delta; }

private:
    std::int64_t now_ = 1000;
};

struct Packet {
    link::Endpoint src, dst;
    std::vector<std::uint8_t> data;
};

struct Wire {
    link::Endpoint client_ep{"10.0.0.10", 41000};
    link::Endpoint server_ep{"10.0.0.99", 60001};
    std::deque<Packet> to_server, to_client;
    std::vector<Packet> recorded_c2s;
};

class Port final : public link::DatagramTransport {
public:
    Port(Wire& wire, bool client) : wire_(wire), client_(client) {}
    link::Status send(const link::Endpoint& to, const std::uint8_t* data, std::size_t size) override {
        Packet p{client_ ? wire_.client_ep : wire_.server_ep, to, std::vector<std::uint8_t>(data, data + size)};
        if (client_) {
            wire_.recorded_c2s.push_back(p);
            wire_.to_server.push_back(std::move(p));
        } else {
            wire_.to_client.push_back(std::move(p));
        }
        return link::Status{};
    }
    link::Status receive(link::Endpoint& from, std::vector<std::uint8_t>& out, bool& got) override {
        auto& q = client_ ? wire_.to_client : wire_.to_server;
        got = !q.empty();
        if (got) {
            from = q.front().src;
            out = std::move(q.front().data);
            q.pop_front();
        }
        return link::Status{};
    }

private:
    Wire& wire_;
    bool client_;
};

// Every nonce a session seals, by direction: the same (direction, sequence) twice under one key is the failure.
class NonceLog final : public link::Observer {
public:
    explicit NonceLog(std::set<std::uint64_t>& seen, bool server) : seen_(seen), dir_(server ? (std::uint64_t{1} << 63) : 0) {}
    void seen(const link::Event& e) override {
        if (e.step != link::Step::tx) return;
        if (!seen_.insert(dir_ | e.seq).second) ++reused;
        last_seq = e.seq;
    }
    std::uint64_t reused = 0, last_seq = 0;

private:
    std::set<std::uint64_t>& seen_;
    std::uint64_t dir_;
};

const std::vector<std::uint8_t> kKey(32, 0x5D);

link::SessionOptions options(link::Role role, const Wire& wire, link::EpochStore& epochs, unsigned counter_bits) {
    link::SessionOptions o;
    o.role = role;
    o.peer = role == link::Role::client ? wire.server_ep : link::Endpoint{};
    o.initial_rto_ms = 40;
    o.max_rto_ms = 200;
    o.heartbeat_ms = 100;
    o.outage_threshold_ms = 5000;
    o.epochs = &epochs;
    o.counter_bits = counter_bits;
    return o;
}

// One side of the link as a process: a restart destroys it and makes a new one over the same store (its disk).
struct Side {
    Side(link::Role role, Wire& wire, link::EpochStore& epochs, TestClock& clock, std::set<std::uint64_t>& nonces,
         unsigned counter_bits)
        : port(wire, role == link::Role::client), log(nonces, role == link::Role::server) {
        (void)link::Aes256OcbCipher::create(kKey, cipher);
        link::SessionOptions o = options(role, wire, epochs, counter_bits);
        o.observer = &log;
        session = std::make_unique<link::Session>(o, cipher, port, clock);
    }
    link::Aes256OcbCipher cipher;
    Port port;
    NonceLog log;
    std::unique_ptr<link::Session> session;
};

void pump(Side& c, Side& s, TestClock& clock, int rounds) {
    for (int i = 0; i < rounds; ++i) {
        CHECK_LINK_OK(c.session->tick());
        CHECK_LINK_OK(s.session->tick());
        clock.advance(20);
    }
}

// Sends text from the client and reports whether the server got all of it within the rounds. A peer restart ends
// every channel (link.h), so a channel that is gone is opened again and the text sent again, as a user of the link does.
bool round_trip(Side& c, Side& s, TestClock& clock, const std::string& text, int rounds = 80) {
    link::ChannelId id = 0;
    std::string got;
    for (int i = 0; i < rounds && got != text; ++i) {
        link::ChannelStatus cst;
        if (id == 0 || !c.session->channel_status(id, cst)) {
            got.clear();
            if (!c.session->open_channel("data", id).ok() || !c.session->write_channel(id, text.data(), text.size()).ok()) return false;
        }
        pump(c, s, clock, 1);
        std::string part;
        link::ChannelStatus st;
        if (s.session->channel_status(id, st) && s.session->read_channel_string(id, 4096, part).ok()) got += part;
    }
    return got == text;
}

// Independent sender starts can see the same counter after a directory restore.
// The session id, not a 4-byte salt, is what keeps those nonces apart. A peer that
// did not seal the packet still opens it, and a second seal of the same sequence is refused.
void test_link_start_prefix() {
    link::Aes256OcbCipher peer;
    CHECK_LINK_OK(link::Aes256OcbCipher::create(kKey, peer));
    const std::vector<std::uint8_t> text{42, 0, 11};
    std::set<std::vector<std::uint8_t>> ids;
    for (int start = 0; start < 4; ++start) {
        link::Aes256OcbCipher sender;
        CHECK_LINK_OK(link::Aes256OcbCipher::create(kKey, sender));
        std::vector<std::uint8_t> id, first;
        for (std::uint64_t seq = 1; seq < 3; ++seq) {
            std::vector<std::uint8_t> packet, decoded;
            CHECK_LINK_OK(sender.seal(seq, text.data(), text.size(), packet));
            CHECK(packet.size() == text.size() + link::kWireHeaderBytes + link::kWireTagBytes);
            std::vector<std::uint8_t> current(packet.begin(), packet.begin() + link::kWireSessionBytes);
            CHECK(std::any_of(current.begin(), current.end(), [](std::uint8_t b) { return b != 0; }));
            if (seq == 1) {
                id = current;
                ids.insert(id);
                first = packet;
            } else {
                CHECK(current == id);
            }
            std::uint64_t got = 0;
            CHECK_LINK_OK(peer.open(packet.data(), packet.size(), got, decoded));
            CHECK(got == seq && decoded == text);
        }
        std::vector<std::uint8_t> again;
        CHECK(sender.seal(1, text.data(), text.size(), again).code == link::Code::nonce_exhausted);
        link::Aes256OcbCipher other;
        CHECK_LINK_OK(link::Aes256OcbCipher::create(kKey, other));
        std::vector<std::uint8_t> other_packet, decoded;
        CHECK_LINK_OK(other.seal(1, text.data(), text.size(), other_packet));
        const auto body = [](const std::vector<std::uint8_t>& packet) {
            return std::vector<std::uint8_t>(packet.begin() + link::kWireHeaderBytes, packet.end());
        };
        CHECK(body(other_packet) != body(first));
        std::uint64_t got = 0;
        CHECK_LINK_OK(peer.open(other_packet.data(), other_packet.size(), got, decoded));
        CHECK(got == 1 && decoded == text);
        auto bad = other_packet;
        bad[link::kWireSessionBytes - 1] ^= 0x5a;
        if (std::all_of(bad.begin(), bad.begin() + link::kWireSessionBytes, [](std::uint8_t b) { return b == 0; })) bad[0] = 0x5a;
        CHECK(peer.open(bad.data(), bad.size(), got, decoded).code == link::Code::auth_failed);
    }
    CHECK(ids.size() == 4);
}

// The key a packet is sealed under is its cipher's own, made of the pairing key and the id in the packet, never the
// pairing key: two clients of one pairing may send the same sequence. The key is worked out here again from RFC 5869,
// with the offsets written out, so that a change of the wire format fails here.
void test_link_session_key() {
    namespace crypto = nexus::core::crypto;
    const std::vector<std::uint8_t> text{7, 7, 0, 9};
    link::Aes256OcbCipher sender;
    CHECK_LINK_OK(link::Aes256OcbCipher::create(kKey, sender));
    std::vector<std::uint8_t> packet;
    CHECK_LINK_OK(sender.seal(5, text.data(), text.size(), packet));
    const auto opens = [&](const std::vector<std::uint8_t>& key, const std::uint8_t* nonce, std::size_t head) {
        crypto::OcbSession session;
        std::vector<std::uint8_t> plain(text.size());
        return packet.size() == head + text.size() + 16 && session.init_pq(key.data(), key.size()).ok() &&
               session.open(nonce, nullptr, 0, packet.data() + head, text.size(), packet.data() + head + text.size(),
                            plain.data()).ok() && plain == text;
    };
    const std::uint8_t counted[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 5};
    CHECK(!opens(kKey, packet.data(), 12));  // under the pairing key, with a nonce sent whole
    for (std::size_t head : {8u, 12u, 24u}) CHECK(!opens(kKey, counted, head));
    CHECK(packet.size() == 16 + 8 + text.size() + 16);
    if (packet.size() < 24) return;
    const auto prk = crypto::hmac_sha256(packet.data(), 16, kKey.data(), kKey.size());
    std::string info = "nexus-link-session-v1";
    info.push_back('\x01');
    const auto own = crypto::hmac_sha256(prk.data(), prk.size(), reinterpret_cast<const std::uint8_t*>(info.data()), info.size());
    CHECK(opens(own, counted, 24));

    // Every byte of the id is random: over 64 ciphers none keeps one value (by chance once in 2^500).
    std::vector<std::set<std::uint8_t>> seen(16);
    for (int i = 0; i < 64; ++i) {
        link::Aes256OcbCipher one;
        std::vector<std::uint8_t> out;
        CHECK_LINK_OK(link::Aes256OcbCipher::create(kKey, one));
        CHECK_LINK_OK(one.seal(1, text.data(), text.size(), out));
        for (std::size_t at = 0; at < 16 && at < out.size(); ++at) seen[at].insert(out[at]);
    }
    for (const auto& values : seen) CHECK(values.size() > 1);

    // A packet with a made-up id opens nothing and leaves the peer's session as it was.
    link::Aes256OcbCipher peer;
    CHECK_LINK_OK(link::Aes256OcbCipher::create(kKey, peer));
    std::uint64_t got = 0;
    std::vector<std::uint8_t> decoded, forged = packet;
    forged[0] ^= 0x5a;
    forged[1] |= 1;
    for (int i = 0; i < 3; ++i) {
        CHECK_LINK_OK(peer.open(packet.data(), packet.size(), got, decoded));
        CHECK(got == 5 && decoded == text);
        CHECK(peer.open(forged.data(), forged.size(), got, decoded).code == link::Code::auth_failed);
        CHECK(peer.remembers(packet.data()) && !peer.remembers(forged.data()));
    }
}

void test_layout_and_counter_exhaustion() {
    // A 2-bit counter: three packets an epoch, then a new epoch from the store, never a wrap into the old range.
    TestClock clock;
    Wire wire;
    link::MemoryEpochStore ce, se;
    std::set<std::uint64_t> nonces;
    Side c(link::Role::client, wire, ce, clock, nonces, 2), s(link::Role::server, wire, se, clock, nonces, 2);
    CHECK(c.session->tx_seq() == (std::uint64_t{1} << 2));  // epoch 1, counter 0: the first packet is 1<<2 | 1
    for (int i = 0; i < 6; ++i) CHECK(round_trip(c, s, clock, "layout " + std::to_string(i)));
    CHECK(c.session->tx_epoch() > 1);
    CHECK(c.session->boot_epoch() == 1);
    CHECK(c.log.reused == 0 && s.log.reused == 0);
    for (std::uint64_t seq : nonces) CHECK((seq & 3u) != 0);  // a counter of 0 is never sent
    CHECK(c.session->peer_restarts() == 0 && s.session->peer_restarts() == 0);  // a new epoch is not a restart
}

void test_no_session_without_store() {
    TestClock clock;
    Wire wire;
    Port port(wire, true);
    link::Aes256OcbCipher cipher;
    CHECK_LINK_OK(link::Aes256OcbCipher::create(kKey, cipher));
    link::SessionOptions o;
    o.peer = wire.server_ep;
    link::Session none(o, cipher, port, clock);
    CHECK(none.tick().code == link::Code::invalid);
    CHECK(wire.to_server.empty());
    link::MemoryEpochStore store;
    o.epochs = &store;
    o.counter_bits = 41;
    link::Session wide(o, cipher, port, clock);
    CHECK(wide.tick().code == link::Code::invalid);
}

class FullStore final : public link::EpochStore {
public:
    link::Status next_epoch(std::uint64_t& out) override {
        out = link::kMaxEpoch + 1;
        return link::Status{};
    }
    std::uint64_t peer_floor() const override { return 0; }
    link::Status raise_peer_floor(std::uint64_t) override { return link::Status{}; }
};

void test_epochs_used_up() {
    TestClock clock;
    Wire wire;
    Port port(wire, true);
    link::Aes256OcbCipher cipher;
    CHECK_LINK_OK(link::Aes256OcbCipher::create(kKey, cipher));
    FullStore full;
    link::SessionOptions o = options(link::Role::client, wire, full, link::kCounterBits);
    link::Session s(o, cipher, port, clock);
    CHECK(s.tick().code == link::Code::nonce_exhausted);
    CHECK(wire.to_server.empty());
}

// The client restarts again and again, sometimes after more than 2^22 ms (the old layout's 70-minute wrap): every new
// incarnation reconnects and no nonce repeats in either direction.
void test_client_restarts_reconnect_every_time() {
    TestClock clock;
    Wire wire;
    link::MemoryEpochStore ce, se;
    std::set<std::uint64_t> nonces;
    Side s(link::Role::server, wire, se, clock, nonces, link::kCounterBits);
    auto c = std::make_unique<Side>(link::Role::client, wire, ce, clock, nonces, link::kCounterBits);
    CHECK(round_trip(*c, s, clock, "first"));
    for (int i = 0; i < 40; ++i) {
        const std::uint64_t before = c->session->boot_epoch();
        wire.to_client.clear();
        c.reset();
        if (i % 3 == 0) clock.advance((std::int64_t{1} << 22) + 1234);
        c = std::make_unique<Side>(link::Role::client, wire, ce, clock, nonces, link::kCounterBits);
        CHECK(c->session->boot_epoch() > before);
        CHECK(round_trip(*c, s, clock, "client run " + std::to_string(i)));
        CHECK(s.session->peer_restarts() == static_cast<std::uint64_t>(i + 1));
        CHECK(c->log.reused == 0 && s.log.reused == 0);
    }
}

// The server restarts: the client's live epoch is at the fresh server's floor, so the server drops it and nudges the
// client, which moves to a new epoch and is taken in. Every time.
void test_server_restarts_reconnect_every_time() {
    TestClock clock;
    Wire wire;
    link::MemoryEpochStore ce, se;
    std::set<std::uint64_t> nonces;
    Side c(link::Role::client, wire, ce, clock, nonces, link::kCounterBits);
    auto s = std::make_unique<Side>(link::Role::server, wire, se, clock, nonces, link::kCounterBits);
    CHECK(round_trip(c, *s, clock, "first"));
    for (int i = 0; i < 40; ++i) {
        wire.to_server.clear();
        s.reset();
        if (i % 4 == 1) clock.advance((std::int64_t{1} << 22) + 99);
        s = std::make_unique<Side>(link::Role::server, wire, se, clock, nonces, link::kCounterBits);
        CHECK(round_trip(c, *s, clock, "server run " + std::to_string(i)));
        CHECK(c.session->peer_restarts() == static_cast<std::uint64_t>(i + 1));
        CHECK(c.log.reused == 0 && s->log.reused == 0);
    }
}

void test_both_restart() {
    TestClock clock;
    Wire wire;
    link::MemoryEpochStore ce, se;
    std::set<std::uint64_t> nonces;
    auto c = std::make_unique<Side>(link::Role::client, wire, ce, clock, nonces, 3);
    auto s = std::make_unique<Side>(link::Role::server, wire, se, clock, nonces, 3);
    CHECK(round_trip(*c, *s, clock, "before"));
    for (int i = 0; i < 10; ++i) {
        wire.to_server.clear();
        wire.to_client.clear();
        c.reset();
        s.reset();
        s = std::make_unique<Side>(link::Role::server, wire, se, clock, nonces, 3);
        c = std::make_unique<Side>(link::Role::client, wire, ce, clock, nonces, 3);
        CHECK(round_trip(*c, *s, clock, "both run " + std::to_string(i)));
        CHECK(c->log.reused == 0 && s->log.reused == 0);
    }
}

// Packets recorded before a server restart, replayed to the new server before the client speaks: none is taken in
// (the floor), nothing is delivered, and the live client still reconnects.
void test_replay_across_restart_refused() {
    TestClock clock;
    Wire wire;
    link::MemoryEpochStore ce, se;
    std::set<std::uint64_t> nonces;
    Side c(link::Role::client, wire, ce, clock, nonces, link::kCounterBits);
    auto s = std::make_unique<Side>(link::Role::server, wire, se, clock, nonces, link::kCounterBits);
    CHECK(round_trip(c, *s, clock, "recorded-before-restart"));
    pump(c, *s, clock, 20);
    const std::vector<Packet> recorded = wire.recorded_c2s;
    CHECK(recorded.size() >= 2);
    wire.to_server.clear();
    s.reset();
    s = std::make_unique<Side>(link::Role::server, wire, se, clock, nonces, link::kCounterBits);
    for (const Packet& p : recorded) wire.to_server.push_back(p);
    CHECK_LINK_OK(s->session->tick());
    CHECK(s->session->replay_drops() == recorded.size());
    CHECK(s->session->channels().empty());
    CHECK(!s->session->connected());
    CHECK(round_trip(c, *s, clock, "after"));
    // and again, once the new run has taken the client in: an old packet is below its epoch
    const std::uint64_t drops = s->session->replay_drops();
    wire.to_server.push_back(recorded.front());
    CHECK_LINK_OK(s->session->tick());
    CHECK(s->session->replay_drops() == drops + 1);
}

std::string read_text(const std::string& path) {
    std::string out;
    (void)nexus::core::platform::read_file(path, 4096, out);
    return out;
}

void test_file_store() {
    const std::string dir = "epoch-store";
    (void)nexus::core::platform::remove_tree(dir);
    CHECK(nexus::core::platform::durable_make_directory(dir).ok());
    const std::string path = dir + "/link.epochs";
    std::uint64_t e1 = 0, e2 = 0, e3 = 0;
    {
        link::FileEpochStore st;
        CHECK_LINK_OK(link::FileEpochStore::open(path, kKey, true, st));
        CHECK(st.peer_floor() == 0);
        CHECK_LINK_OK(st.next_epoch(e1));
        CHECK_LINK_OK(st.next_epoch(e2));
        CHECK_LINK_OK(st.raise_peer_floor(9));
        CHECK_LINK_OK(st.raise_peer_floor(4));  // never lowered
        CHECK(st.peer_floor() == 9);
    }
    CHECK(e1 == 1 && e2 == 2);
#if !defined(_WIN32)
    struct stat sb{};
    CHECK(::stat(path.c_str(), &sb) == 0 && (sb.st_mode & 0777) == 0600);
#endif
    {
        link::FileEpochStore st;
        CHECK_LINK_OK(link::FileEpochStore::open(path, kKey, false, st));
        CHECK(st.peer_floor() == 9);
        CHECK_LINK_OK(st.next_epoch(e3));
        CHECK(e3 == 3);
    }
    {
        // a well-formed file whose check is another key's: refused, never reset (the file kept as it was)
        const std::string before = read_text(path);
        const std::string swapped = "nexus-link-epochs 1 0123456789abcdef 0 0\n";
        CHECK(nexus::core::platform::durable_replace(path, swapped.data(), swapped.size()).ok());
        link::FileEpochStore st;
        const link::Status s = link::FileEpochStore::open(path, kKey, false, st);
        CHECK(s.code == link::Code::protocol && s.what.find("never reset") != std::string::npos);
        CHECK(read_text(path) == swapped);
        CHECK(nexus::core::platform::durable_replace(path, before.data(), before.size()).ok());
    }
    {
        std::vector<std::uint8_t> other(32, 0x11);  // likewise this file under another key, even a new one
        link::FileEpochStore st;
        CHECK(link::FileEpochStore::open(path, other, true, st).code == link::Code::protocol);
        CHECK(link::FileEpochStore::open(path, other, false, st).code == link::Code::protocol);
    }
    {
        // the file removed while the key stays: refused, so the epochs never start again at 1 under this key
        const std::string before = read_text(path);
        CHECK(nexus::core::platform::remove_file(path).ok());
        link::FileEpochStore st;
        const link::Status s = link::FileEpochStore::open(path, kKey, false, st);
        CHECK(s.code == link::Code::protocol && s.what.find("never reset") != std::string::npos);
        CHECK(read_text(path).empty());
        CHECK(nexus::core::platform::durable_replace(path, before.data(), before.size()).ok());
    }
    CHECK(read_text(path).find(std::string(32, '5')) == std::string::npos);  // the key itself is never written
    const std::string bad = "nexus-link-epochs 1 zz\n";
    CHECK(nexus::core::platform::durable_replace(path, bad.data(), bad.size()).ok());
    {
        link::FileEpochStore st;
        CHECK(link::FileEpochStore::open(path, kKey, false, st).code == link::Code::protocol);
        CHECK(link::FileEpochStore::open(path, kKey, true, st).code == link::Code::protocol);
    }
    CHECK(read_text(path) == bad);  // refused, not reset
    {
        link::FileEpochStore st;
        CHECK(link::FileEpochStore::open(path, std::vector<std::uint8_t>(16, 1), true, st).code == link::Code::invalid);
    }
    (void)nexus::core::platform::remove_tree(dir);
}

void test_file_store_recovery() {
    namespace fs = nexus::core::platform;
    const std::string dir = "epoch-recovery", path = dir + "/link.epochs", copy = path + ".highwater";
    (void)fs::remove_tree(dir);
    CHECK(fs::durable_make_directory(dir).ok());
    auto write = [](const std::string& file, const std::string& text) {
        CHECK(fs::durable_replace(file, text.data(), text.size()).ok());
    };
    link::FileEpochStore st;
    std::uint64_t epoch = 0;
    CHECK_LINK_OK(link::FileEpochStore::open(path, kKey, true, st));
    CHECK_LINK_OK(st.next_epoch(epoch));
    CHECK_LINK_OK(st.raise_peer_floor(7));
    const std::string old = read_text(path);
    CHECK(!old.empty() && old == read_text(copy));
    CHECK_LINK_OK(st.next_epoch(epoch));
    CHECK_LINK_OK(st.raise_peer_floor(12));
    const std::string latest = read_text(path);

    // Restoring a single primary preserves both counters and repairs the stale bytes on open.
    write(path, old);
    CHECK_LINK_OK(link::FileEpochStore::open(path, kKey, false, st));
    CHECK(st.peer_floor() == 12 && read_text(path) == latest);
    CHECK_LINK_OK(st.next_epoch(epoch));
    CHECK(epoch == 3);

    // A v1-only installation upgrades without losing either value.
    CHECK(fs::remove_file(copy).ok());
    CHECK_LINK_OK(link::FileEpochStore::open(path, kKey, false, st));
    CHECK(st.peer_floor() == 12 && read_text(copy) == read_text(path));
    CHECK_LINK_OK(st.next_epoch(epoch));
    CHECK(epoch == 4);

    // Interrupt the second durable_replace after the first record has advanced.
    const std::string temp = copy + ".tmp";
    CHECK(fs::durable_make_directory(temp).ok());
    write(temp + "/hold", "occupied");
    CHECK(!st.next_epoch(epoch).ok());
    CHECK(epoch == 4 && read_text(path) != read_text(copy));
    CHECK(fs::remove_tree(temp).ok());
    CHECK(!st.raise_peer_floor(13).ok());  // stale object cannot overwrite the partial save
    CHECK_LINK_OK(link::FileEpochStore::open(path, kKey, false, st));
    CHECK(read_text(path) == read_text(copy));
    CHECK_LINK_OK(st.next_epoch(epoch));
    CHECK(epoch == 6);

    // Take the higher sender value and the higher peer floor independently.
    const auto prefix = old.substr(0, std::string("nexus-link-epochs 1 ").size() + 17);
    write(copy, prefix + "1 25\n");
    CHECK_LINK_OK(link::FileEpochStore::open(path, kKey, false, st));
    CHECK(st.peer_floor() == 25 && read_text(path) == prefix + "6 25\n");
    CHECK(read_text(copy) == read_text(path));

    const auto before = read_text(path);
    write(copy, "partial");
    CHECK(link::FileEpochStore::open(path, kKey, false, st).code == link::Code::protocol);
    CHECK(read_text(path) == before && read_text(copy) == "partial");
    write(copy, "nexus-link-epochs 1 0123456789abcdef 1 25\n");
    CHECK(link::FileEpochStore::open(path, kKey, true, st).code == link::Code::protocol);
    CHECK(read_text(path) == before);
    write(copy, prefix + "18446744073709551615 25\n");
    CHECK_LINK_OK(link::FileEpochStore::open(path, kKey, false, st));
    CHECK(st.next_epoch(epoch).code == link::Code::nonce_exhausted);
    CHECK(epoch == 6 && read_text(path) == prefix + "18446744073709551615 25\n");

    CHECK(fs::remove_file(path).ok());
    CHECK(link::FileEpochStore::open(path, kKey, true, st).code == link::Code::protocol);
    CHECK(fs::remove_file(copy).ok());
    CHECK(link::FileEpochStore::open(path, kKey, false, st).code == link::Code::protocol);
    (void)fs::remove_tree(dir);
}

// A fresh install: no key and no file. The new key's store starts at epoch 1 and its file exists from the open on,
// before any epoch is minted, so a restart that finds the key finds the file too.
void test_file_store_fresh_install() {
    const std::string dir = "epoch-fresh";
    (void)nexus::core::platform::remove_tree(dir);
    CHECK(nexus::core::platform::durable_make_directory(dir).ok());
    const std::string path = dir + "/link.epochs";
    {
        link::FileEpochStore st;
        CHECK_LINK_OK(link::FileEpochStore::open(path, kKey, true, st));
        CHECK(st.peer_floor() == 0);
    }
    CHECK(!read_text(path).empty());  // made with the key, though no epoch was minted
    {
        link::FileEpochStore st;
        CHECK_LINK_OK(link::FileEpochStore::open(path, kKey, false, st));
        std::uint64_t e = 0;
        CHECK_LINK_OK(st.next_epoch(e));
        CHECK(e == 1);
    }
    (void)nexus::core::platform::remove_tree(dir);
}

// A file store across "process" restarts: the sessions are rebuilt over newly opened stores each time.
void test_file_store_restarts() {
    const std::string dir = "epoch-restarts";
    (void)nexus::core::platform::remove_tree(dir);
    CHECK(nexus::core::platform::durable_make_directory(dir).ok());
    TestClock clock;
    Wire wire;
    std::set<std::uint64_t> nonces;
    link::FileEpochStore cst;
    CHECK_LINK_OK(link::FileEpochStore::open(dir + "/client.epochs", kKey, true, cst));
    for (int i = 0; i < 6; ++i) {
        link::FileEpochStore sst;
        CHECK_LINK_OK(link::FileEpochStore::open(dir + "/server.epochs", kKey, i == 0, sst));
        Side s(link::Role::server, wire, sst, clock, nonces, 4);
        Side c(link::Role::client, wire, cst, clock, nonces, 4);
        CHECK(round_trip(c, s, clock, "file run " + std::to_string(i)));
        CHECK(c.log.reused == 0 && s.log.reused == 0);
        wire.to_server.clear();
        wire.to_client.clear();
    }
    (void)nexus::core::platform::remove_tree(dir);
}

}  // namespace

int main() {
    test_link_start_prefix();
    test_link_session_key();
    test_layout_and_counter_exhaustion();
    test_no_session_without_store();
    test_epochs_used_up();
    test_client_restarts_reconnect_every_time();
    test_server_restarts_reconnect_every_time();
    test_both_restart();
    test_replay_across_restart_refused();
    test_file_store();
    test_file_store_recovery();
    test_file_store_fresh_install();
    test_file_store_restarts();
    return check::finish("link_epoch");
}
