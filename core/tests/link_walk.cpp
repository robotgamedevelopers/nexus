// Model walk for CoreConnectionTrace.tla: runs two real nexus::core::link::Session instances (client and server)
// over a deterministic simulated UDP relay with seeded writes, packet drops, reordering, endpoint roams,
// extended UDP outages (simulating Tailscale restarts), replay attempts, and forged-packet injections.
// --faulty-noauth accepts tampered forged packets in the walk's cipher, which TLC's Matches invariant must reject.
// Each record carries rxAccepted, the server's count of packets the code accepted (its Step::rx events), so a replayed
// packet the code takes in shows in the trace and CoreConnectionTrace's NoReplayAccepted fails; core_link_walk_mut_replay
// is this walk built on link code with NEXUS_CORE_FAULT_ACCEPT_REPLAY planted, and its check must go red.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

#include "link/link.h"
#include "walk.h"

namespace link = nexus::core::link;

namespace {

class WalkClock final : public link::Clock {
public:
    std::int64_t now_ms() override { return now_; }
    void advance(std::int64_t delta) { now_ += delta; }
private:
    std::int64_t now_ = 1000;
};

void compute_tag(std::uint64_t dseq, const std::uint8_t* pt, std::size_t len, std::uint8_t out[16]) {
    std::uint64_t h1 = 0xcbf29ce484222325ULL ^ dseq;
    std::uint64_t h2 = 0x9e3779b97f4a7c15ULL + dseq;
    for (std::size_t i = 0; i < len; ++i) {
        h1 = (h1 ^ pt[i]) * 0x100000001b3ULL;
        h2 = (h2 * 1315423911ULL) ^ (pt[i] + i);
    }
    for (int i = 0; i < 8; ++i) {
        out[i] = static_cast<std::uint8_t>((h1 >> (i * 8)) & 0xFFu);
        out[8 + i] = static_cast<std::uint8_t>((h2 >> (i * 8)) & 0xFFu);
    }
}

class WalkCipher final : public link::PacketCipher {
public:
    bool allow_forged = false;
    std::size_t key_size() const override { return 32; }
    link::Status seal(std::uint64_t dseq, const std::uint8_t* pt, std::size_t len, std::vector<std::uint8_t>& out) override {
        out.resize(8 + len + 16);
        for (int i = 0; i < 8; ++i) out[static_cast<std::size_t>(7 - i)] = static_cast<std::uint8_t>((dseq >> (i * 8)) & 0xFFu);
        for (std::size_t i = 0; i < len; ++i) out[8 + i] = static_cast<std::uint8_t>(pt[i] ^ 0x5Au);
        compute_tag(dseq, pt, len, out.data() + 8 + len);
        return link::Status{};
    }
    link::Status open(const std::uint8_t* pkt, std::size_t len, std::uint64_t& dseq, std::vector<std::uint8_t>& out) override {
        if (!pkt || len < 24) return link::Status{link::Code::invalid, 0, "short"};
        dseq = 0;
        for (int i = 0; i < 8; ++i) dseq = (dseq << 8) | pkt[i];
        std::size_t plen = len - 24;
        out.resize(plen);
        for (std::size_t i = 0; i < plen; ++i) out[i] = static_cast<std::uint8_t>(pkt[8 + i] ^ 0x5Au);
        std::uint8_t tag[16];
        compute_tag(dseq, out.data(), plen, tag);
        if (!allow_forged && std::memcmp(tag, pkt + 8 + plen, 16) != 0) {
            out.clear();
            return link::Status{link::Code::auth_failed, 0, "tag mismatch"};
        }
        return link::Status{};
    }
};

struct QueuedPacket {
    link::Endpoint src, dst;
    std::vector<std::uint8_t> bytes;
};

struct WalkWire {
    bool in_outage = false;
    link::Endpoint client_ep{"10.0.0.1", 40001};
    link::Endpoint server_ep{"10.0.1.1", 50000};
    std::deque<QueuedPacket> c2s, s2c;
    std::vector<QueuedPacket> delivered_c2s;
};

class WalkEndpoint final : public link::DatagramTransport {
public:
    WalkEndpoint(WalkWire& wire, bool is_client) : wire_(wire), client_(is_client) {}
    link::Status send(const link::Endpoint& to, const std::uint8_t* data, std::size_t size) override {
        if (wire_.in_outage) return link::Status{};
        QueuedPacket p{client_ ? wire_.client_ep : wire_.server_ep, to, std::vector<std::uint8_t>(data, data + size)};
        if (client_) {
            wire_.c2s.push_back(p);
            
        } else {
            wire_.s2c.push_back(std::move(p));
        }
        return link::Status{};
    }
    link::Status receive(link::Endpoint& from, std::vector<std::uint8_t>& out, bool& got) override {
        auto& q = inbox_;
        if (q.empty()) { got = false; return link::Status{}; }
        from = q.front().src;
        out = std::move(q.front().bytes);
        q.pop_front();
        got = true;
        return link::Status{};
    }
    void push_rx(QueuedPacket p) { inbox_.push_back(std::move(p)); }

private:
    WalkWire& wire_;
    bool client_;
    std::deque<QueuedPacket> inbox_;
};

class RxCounter final : public link::Observer {
public:
    std::uint64_t accepted = 0;
    void seen(const link::Event& event) override { if (event.step == link::Step::rx) ++accepted; }
};

std::string tlc_quote(const std::string& s) { return "\"" + s + "\""; }

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    const bool faulty_noauth = args.faulty == "noauth";
    if (!args.faulty.empty() && !faulty_noauth) return 2;

    walk::Random rng(args.seed);
    WalkClock clock;
    WalkCipher client_cipher, server_cipher;
    server_cipher.allow_forged = faulty_noauth;
    WalkWire wire;
    WalkEndpoint c_sock(wire, true), s_sock(wire, false);

    link::SessionOptions c_opts;
    link::MemoryEpochStore c_opts_epochs;
    c_opts.epochs = &c_opts_epochs;
    c_opts.role = link::Role::client;
    c_opts.peer = wire.server_ep;
    c_opts.initial_rto_ms = 200;
    c_opts.max_rto_ms = 1000;
    c_opts.heartbeat_ms = 500;
    c_opts.outage_threshold_ms = 1500;
    c_opts.counter_bits = 16;  // sequences stay inside TLC's 32-bit integers: epoch << 16 | counter

    link::SessionOptions s_opts = c_opts;
    link::MemoryEpochStore s_epochs;
    s_opts.epochs = &s_epochs;
    s_opts.role = link::Role::server;
    s_opts.peer = link::Endpoint{};
    RxCounter server_rx;
    s_opts.observer = &server_rx;

    link::Session client(c_opts, client_cipher, c_sock, clock);
    link::Session server(s_opts, server_cipher, s_sock, clock);

    link::ChannelId ch = 0;
    if (!client.open_channel("ctrl", ch).ok()) return 1;

    std::uint64_t total_written = 0, total_delivered = 0;
    std::string expected, observed;
    std::vector<std::string> records;

    auto drain_server = [&]() -> bool {
        if (server.channels().empty()) return true;
        std::string chunk;
        link::Status rs = server.read_channel_string(ch, 65536, chunk);
        if (!rs.ok() && rs.code != link::Code::closed) return false;
        observed += chunk;
        total_delivered = observed.size();
        if (expected.compare(0, observed.size(), observed) != 0) {
            std::fprintf(stderr, "prefix mismatch expected=%zu got=%zu\n", expected.size(), observed.size());
            return false;
        }
        return true;
    };

    auto emit = [&](const std::string& op) {
        std::string peer_str = server.peer().valid() ? server.peer().text() : "none";
        records.push_back("[op |-> " + tlc_quote(op) +
                          ", txSeq |-> " + std::to_string(client.tx_seq()) +
                          ", txState |-> " + std::to_string(client.tx_state_num()) +
                          ", ackState |-> " + std::to_string(client.peer_acked_state()) +
                          ", rxHigh |-> " + std::to_string(server.rx_highest_seq()) +
                          ", peer |-> " + tlc_quote(peer_str) +
                          ", roams |-> " + std::to_string(server.roams()) +
                          ", authDrops |-> " + std::to_string(server.auth_drops()) +
                          ", replayDrops |-> " + std::to_string(server.replay_drops()) +
                          ", rxAccepted |-> " + std::to_string(server_rx.accepted) +
                          ", delivered |-> " + std::to_string(total_delivered) +
                          ", outage |-> " + walk::boolean(wire.in_outage) + "]");
    };

    emit("start");

    auto pump_pair = [&](bool do_roam_check) -> std::string {
        std::uint64_t before_roams = server.roams();
        if (!wire.c2s.empty()) {
            QueuedPacket p = std::move(wire.c2s.front());
            wire.c2s.pop_front();
            // The last 32 packets the server was given: recent ones sit inside its 64-packet replay window, so a
            // replay of one is caught by the window's mask rather than by its age.
            if (wire.delivered_c2s.size() == 32) wire.delivered_c2s.erase(wire.delivered_c2s.begin());
            wire.delivered_c2s.push_back(p);
            s_sock.push_rx(std::move(p));
        }
        if (!server.tick().ok()) return "err";
        if (!drain_server()) return "err";
        while (!wire.s2c.empty()) {
            c_sock.push_rx(std::move(wire.s2c.front()));
            wire.s2c.pop_front();
        }
        if (!client.tick().ok()) return "err";
        if (do_roam_check && server.roams() > before_roams) return "roam";
        return "sync";
    };

    // Initial packet establishes peer so replay/roam tests have a baseline.
    if (!client.tick().ok()) return 1;
    pump_pair(false);
    emit("sync");

    const link::Endpoint roams[] = {{"10.0.0.1", 40001}, {"10.0.0.2", 40002}, {"10.0.0.3", 40003}};
    int next_roam_idx = 1;
    std::uint64_t next_write_byte = 0;

    // Replays a packet the server has already been given, unchanged: the code must drop it (replayDrops + 1, nothing
    // accepted); the record says what it did whichever way, and the model judges it.
    auto replay = [&](std::size_t back) -> bool {
        QueuedPacket old_pkt = wire.delivered_c2s[wire.delivered_c2s.size() - 1 - back];
        s_sock.push_rx(std::move(old_pkt));
        if (!server.tick().ok()) return false;
        drain_server();
        emit("replay");
        return true;
    };

    for (int s = 0; s < args.steps; ++s) {
        if (faulty_noauth && s == 0) {
            std::vector<std::uint8_t> forged;
            if (!client_cipher.seal(777, reinterpret_cast<const std::uint8_t*>("\x00\x01\x00\x00\x00\x00\x00\x00\x00\x01\x00\x00\x80\x00"), 14, forged).ok()) return 1;
            forged.back() ^= 0xFFu;
            s_sock.push_rx(QueuedPacket{{"198.51.100.99", 9999}, wire.server_ep, std::move(forged)});
            if (!server.tick().ok()) return 1;
            drain_server();
            emit("authdrop");
            continue;
        }

        unsigned act = rng.below(10);
        if (act < 3) {
            std::string chunk = "msg-" + std::to_string(next_write_byte++) + ";";
            expected += chunk;
            total_written += chunk.size();
            if (!client.write_channel(ch, chunk.data(), chunk.size()).ok()) return 1;
            emit("write");
        } else if (act == 3 && !wire.in_outage && wire.delivered_c2s.size() >= 1 && server.peer().valid()) {
            if (!replay(rng.below(static_cast<unsigned>(wire.delivered_c2s.size())))) return 1;
        } else if (act == 4 && server.peer().valid()) {
            std::vector<std::uint8_t> forged;
            if (!client_cipher.seal(99999, reinterpret_cast<const std::uint8_t*>("\x00\x01\x00\x00\x00\x00\x00\x00\x00\x01\x00\x00\x80\x00"), 14, forged).ok()) return 1;
            forged.back() ^= 0x42u;
            s_sock.push_rx(QueuedPacket{{"198.51.100.99", 9999}, wire.server_ep, std::move(forged)});
            if (!server.tick().ok()) return 1;
            drain_server();
            emit("authdrop");
        } else if (act == 5) {
            wire.client_ep = roams[static_cast<std::size_t>(next_roam_idx)];
            next_roam_idx = (next_roam_idx + 1) % 3;
            clock.advance(250);
            if (!client.tick().ok()) return 1;
            std::string op = pump_pair(true);
            if (op == "err") return 1;
            emit(op);
        } else if (act == 6) {
            wire.in_outage = !wire.in_outage;
            clock.advance(wire.in_outage ? 2000 : 300);
            if (!client.tick().ok()) return 1;
            if (!server.tick().ok()) return 1;
            if (!drain_server()) return 1;
            emit(wire.in_outage ? "outage" : "resume");
        } else {
            if (act == 7 && wire.c2s.size() >= 2) {
                std::swap(wire.c2s[0], wire.c2s[1]);
            } else if (act == 8 && wire.c2s.size() >= 2) {
                wire.c2s.pop_front();
            }
            clock.advance(250);
            if (!client.tick().ok()) return 1;
            std::string op = pump_pair(true);
            if (op == "err") return 1;
            emit(op);
        }
    }

    wire.in_outage = false;
    for (int i = 0; i < 64 && total_delivered < total_written; ++i) {
        clock.advance(250);
        if (!client.tick().ok()) return 1;
        if (pump_pair(true) == "err") return 1;
        emit("sync");
    }
    // Every trace ends with a replay of the newest packet the server took, whatever the seed drew.
    if (!replay(0)) return 1;
    if (total_delivered != total_written || observed != expected) {
        std::fprintf(stderr, "final delivery incomplete %llu/%llu\n",
                     static_cast<unsigned long long>(total_delivered),
                     static_cast<unsigned long long>(total_written));
        return 1;
    }
    return walk::write(args.out, "CoreConnectionTraceData", records, "") ? 0 : 1;
}
