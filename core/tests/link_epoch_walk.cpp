// Model walk for CoreLinkEpochTrace.tla: two real nexus::core::link::Session (client and server) under the real
// AES-256-OCB cipher and the real FileEpochStore (files in the walk's own directory), at the model's width
// (SessionOptions::counter_bits = 2, CoreLinkLayout's CBits), over a seeded simulated path that delays, drops, and
// replays packets, while either side restarts (its Session, cipher and store object made again, the files kept, as a
// new process would). Every sequence sent, every packet offered and whether it was taken in, and every restart is a
// record; the walk judges nothing and always writes its trace, so a planted fault is judged by TLC alone:
//   core_link_epoch_walk_mut_noepoch   (NEXUS_CORE_FAULT_NO_EPOCH)   must break NoNonceReuse
//   core_link_epoch_walk_mut_nofloor   (NEXUS_CORE_FAULT_NO_FLOOR)   must break NoReplayAcrossRestart
//   core_link_epoch_walk_mut_nonudge   (NEXUS_CORE_FAULT_NO_NUDGE)   must break ReconnectAfterRestart
//   core_link_epoch_walk_mut_oldopen   (session.cpp's open before a2a74d3c, rewritten by core/tests/CMakeLists.txt:
//                                      a missing epoch file is a new store under any key) must break NoNonceTwice
// Store faults, between runs (CoreLinkEpoch.tla's StoreFault): a side's process ends, its epoch file is deleted or
// replaced by another key's (made by FileEpochStore itself), and the real FileEpochStore::open is tried on it ("open",
// taken: opened). Refused, as it must be under a used key, the walk puts back the exact bytes it took ("restore": no run
// came between, so they are the latest) and the side restarts. Every open is a record; each walk makes one fault on the
// client after its first restart, whatever the seed, and up to two more where the seed draws them. The client's
// adoption record (app/engine) is not core's: the walk opens with key_is_new only at each side's first open, which
// is what load_or_create_link_key and link-client.adopted give.
// Each walk restarts the server early and replays to it a packet it took before, whatever the seed draws; after every
// restart it runs the link until both sides are linked to each other's current runs or 60 rounds (3 s) pass, and it
// ends the same way, with 400 rounds. --faulty-wide runs
// a 16-bit counter instead (the nonudge mutant's walk): at 2 bits a sender's counter runs out within a few packets and
// its new epoch gets past a fresh peer's floor, which would hide a missing nudge that at the code's 40 bits is a wedge.
#include <cstdint>
#include <cstdio>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "link/link.h"
#include "platform/platform.h"
#include "walk.h"

namespace link = nexus::core::link;

namespace {

unsigned g_counter_bits = 2;

class WalkClock final : public link::Clock {
public:
    std::int64_t now_ms() override { return now_; }
    void advance(std::int64_t delta) { now_ += delta; }

private:
    std::int64_t now_ = 1000;
};

struct Packet {
    link::Endpoint src, dst;
    std::vector<std::uint8_t> bytes;
    std::uint64_t uid = 0;
};

struct Path {
    link::Endpoint client_ep{"10.0.0.1", 40001};
    link::Endpoint server_ep{"10.0.1.1", 50000};
    std::deque<Packet> c2s, s2c;
    std::vector<Packet> taken_by_server, taken_by_client;  // copies, for replays
    std::uint64_t next_uid = 1;
};

std::string q(const std::string& s) { return "\"" + s + "\""; }

class Records {
public:
    std::vector<std::string> lines;
    bool linked = false;
    void add(const std::string& op, const std::string& side, std::uint64_t seq, std::uint64_t uid, bool taken) {
        lines.push_back("[op |-> " + q(op) + ", side |-> " + q(side) + ", seq |-> " + std::to_string(seq) +
                        ", uid |-> " + std::to_string(uid) + ", taken |-> " + walk::boolean(taken) +
                        ", linked |-> " + walk::boolean(linked) + "]");
    }
};

// One side as a process. Its observer writes a record for every packet it seals ("tx") and for the fate of the packet
// the walk last offered it ("rx": taken in, or dropped).
class Side final : public link::Observer, public link::DatagramTransport {
public:
    Side(link::Role role, Path& path, WalkClock& clock, Records& records, const std::vector<std::uint8_t>& key, bool first)
        : role_(role), path_(path), records_(records) {
        name_ = role == link::Role::client ? "c" : "s";
        if (!link::Aes256OcbCipher::create(key, cipher_).ok()) ok = false;
        const bool opened = link::FileEpochStore::open(name_ + ".epochs", key, first, store_).ok();
        records_.add("open", name_, 0, 0, opened);
        if (!opened) ok = false;
        link::SessionOptions o;
        o.role = role;
        o.peer = role == link::Role::client ? path.server_ep : link::Endpoint{};
        o.initial_rto_ms = 100;
        o.max_rto_ms = 400;
        o.heartbeat_ms = 200;
        o.outage_threshold_ms = 5000;
        o.counter_bits = g_counter_bits;
        o.epochs = &store_;
        o.observer = this;
        session = std::make_unique<link::Session>(o, cipher_, *this, clock);
    }

    void seen(const link::Event& e) override {
        if (e.step == link::Step::tx) {
            records_.add("tx", name_, e.seq, 0, false);
        } else if (offered_ != 0 && (e.step == link::Step::rx || e.step == link::Step::replay_drop || e.step == link::Step::auth_drop)) {
            const bool taken = e.step == link::Step::rx;
            records_.add("rx", name_, e.seq, offered_, taken);
            if (taken) (role_ == link::Role::server ? path_.taken_by_server : path_.taken_by_client).push_back(offered_packet_);
            offered_ = 0;
        }
    }

    link::Status send(const link::Endpoint& to, const std::uint8_t* data, std::size_t size) override {
        Packet p{role_ == link::Role::client ? path_.client_ep : path_.server_ep, to, std::vector<std::uint8_t>(data, data + size),
                 path_.next_uid++};
        (role_ == link::Role::client ? path_.c2s : path_.s2c).push_back(std::move(p));
        return link::Status{};
    }
    link::Status receive(link::Endpoint& from, std::vector<std::uint8_t>& out, bool& got) override {
        got = !inbox_.empty();
        if (got) {
            from = inbox_.front().src;
            out = inbox_.front().bytes;
            offered_ = inbox_.front().uid;
            offered_packet_ = inbox_.front();
            inbox_.pop_front();
        }
        return link::Status{};
    }

    // Offers one packet and runs the session once.
    bool offer(const Packet& p) {
        inbox_.push_back(p);
        const bool r = session->tick().ok();
        offered_ = 0;
        return r;
    }

    bool ok = true;

private:
    link::Role role_;
    Path& path_;
    Records& records_;
    std::string name_;
    link::Aes256OcbCipher cipher_;
    link::FileEpochStore store_;
    std::deque<Packet> inbox_;
    std::uint64_t offered_ = 0;
    Packet offered_packet_;

public:
    std::unique_ptr<link::Session> session;  // last, so it goes first: before the cipher and store it uses
};

bool linked(const Side& c, const Side& s) {
    return c.session->connected() && s.session->connected() && c.session->peer_boot_epoch() == s.session->boot_epoch() &&
           s.session->peer_boot_epoch() == c.session->boot_epoch();
}

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args) || (!args.faulty.empty() && args.faulty != "wide")) return 2;
    if (args.faulty == "wide") g_counter_bits = 16;
    (void)nexus::core::platform::remove_file("c.epochs");
    (void)nexus::core::platform::remove_file("c.epochs.highwater");
    (void)nexus::core::platform::remove_file("s.epochs");
    (void)nexus::core::platform::remove_file("s.epochs.highwater");

    walk::Random rng(args.seed);
    WalkClock clock;
    Path path;
    Records rec;
    std::vector<std::uint8_t> key(32);
    for (std::size_t i = 0; i < key.size(); ++i) key[i] = static_cast<std::uint8_t>(rng.below(256));
    rec.add("start", "", 0, 0, false);
    auto client = std::make_unique<Side>(link::Role::client, path, clock, rec, key, true);
    auto server = std::make_unique<Side>(link::Role::server, path, clock, rec, key, true);
    if (!client->ok || !server->ok) return 1;
    std::vector<std::uint8_t> other_key(32);
    for (std::size_t i = 0; i < other_key.size(); ++i) other_key[i] = static_cast<std::uint8_t>(rng.below(256));

    auto note = [&]() {  // a "link" record whenever the sides come to be linked, or stop being
        const bool now = linked(*client, *server);
        if (now != rec.linked) {
            rec.linked = now;
            rec.add("link", "", 0, 0, false);
        }
    };
    auto tick = [&](Side& side) -> bool {
        const bool r = side.session->tick().ok();
        note();
        return r;
    };
    auto deliver = [&](bool to_server) -> bool {
        auto& qd = to_server ? path.c2s : path.s2c;
        if (qd.empty()) return true;
        Packet p = std::move(qd.front());
        qd.pop_front();
        const bool r = (to_server ? *server : *client).offer(p);
        note();
        return r;
    };
    auto write = [&](Side& side, const std::string& text) {
        std::vector<link::ChannelId> ids = side.session->channels();
        link::ChannelId id = 0;
        link::ChannelStatus st;
        if (!ids.empty() && side.session->channel_status(ids.front(), st) && !st.local_closed) id = ids.front();
        if (id == 0 && !side.session->open_channel("walk", id).ok()) return;
        (void)side.session->write_channel(id, text.data(), text.size());
    };
    auto drain = [&](Side& side) {
        for (link::ChannelId id : side.session->channels()) {
            std::string out;
            (void)side.session->read_channel_string(id, 4096, out);
        }
    };
    auto restart = [&](bool is_server) {
        if (is_server) {
            server.reset();
            server = std::make_unique<Side>(link::Role::server, path, clock, rec, key, false);
        } else {
            client.reset();
            client = std::make_unique<Side>(link::Role::client, path, clock, rec, key, false);
        }
        rec.linked = false;
        rec.add("restart", is_server ? "s" : "c", 0, 0, false);
        note();
        return is_server ? server->ok : client->ok;
    };
    // A store fault between runs: the side's process ends, its epoch file is deleted (foreign false) or replaced by
    // another key's, and the real open is tried on it; refused, the walk puts the bytes it took back.
    auto store_fault = [&](bool is_server, bool foreign) -> bool {
        const std::string side = is_server ? "s" : "c", file = side + ".epochs";
        (is_server ? server : client).reset();
        std::string bytes;
        if (!nexus::core::platform::read_file(file, 256, bytes).ok()) return false;
        if (foreign) {
            link::FileEpochStore other;
            (void)nexus::core::platform::remove_file("other.epochs");
            (void)nexus::core::platform::remove_file("other.epochs.highwater");
            if (!link::FileEpochStore::open("other.epochs", other_key, true, other).ok()) return false;
            std::string other_bytes;
            if (!nexus::core::platform::read_file("other.epochs", 256, other_bytes).ok()) return false;
            if (!nexus::core::platform::durable_replace(file, other_bytes.data(), other_bytes.size()).ok()) return false;
        } else if (!nexus::core::platform::remove_file(file).ok()) {
            return false;
        }
        rec.add("fault", side, 0, foreign ? 2 : 1, false);
        link::FileEpochStore probe;
        const bool opened = link::FileEpochStore::open(file, key, false, probe).ok();
        rec.add("open", side, 0, 0, opened);
        if (!opened) {
            if (!nexus::core::platform::durable_replace(file, bytes.data(), bytes.size()).ok()) return false;
            rec.add("restore", side, 0, 0, false);
        }
        (is_server ? server : client) = std::make_unique<Side>(is_server ? link::Role::server : link::Role::client, path,
                                                                clock, rec, key, false);
        rec.linked = false;
        rec.add("restart", side, 0, 0, false);
        note();
        return (is_server ? server : client)->ok;
    };
    auto settle = [&](auto&& run_round) -> bool {  // after a restart: rounds until linked, at most 60 (3 s of clock)
        for (int i = 0; i < 60 && !rec.linked; ++i) if (!run_round()) return false;
        return true;
    };
    auto round = [&]() -> bool {
        clock.advance(50);
        if (!tick(*client)) return false;
        while (!path.c2s.empty()) if (!deliver(true)) return false;
        if (!tick(*server)) return false;
        while (!path.s2c.empty()) if (!deliver(false)) return false;
        drain(*client);
        drain(*server);
        return true;
    };

    // Whatever the seed: traffic, a server restart, and a replay to the new server of a packet the old one took.
    write(*client, "hello;");
    for (int i = 0; i < 6; ++i) if (!round()) return 1;
    if (path.taken_by_server.empty()) return 1;
    const Packet before_restart = path.taken_by_server.back();
    if (!restart(true)) return 1;
    if (!server->offer(before_restart)) return 1;
    note();
    if (!settle(round)) return 1;
    // Whatever the seed: the client's epoch file deleted under its used key, after traffic.
    write(*client, "again;");
    for (int i = 0; i < 6; ++i) if (!round()) return 1;
    if (!store_fault(false, false) || !settle(round)) return 1;

    int restarts_left = 4, faults_left = 2;
    // Steps until the trace has at least args.steps records (a step may write none), at most 50 steps a record.
    for (int s = 0; s < args.steps * 50 && rec.lines.size() <= static_cast<std::size_t>(args.steps); ++s) {
        const unsigned act = rng.below(13);
        if (act < 2) {
            write(*client, "c" + std::to_string(s) + ";");
        } else if (act == 2) {
            write(*server, "s" + std::to_string(s) + ";");
        } else if (act < 5) {
            if (!deliver(true)) return 1;
        } else if (act < 7) {
            if (!deliver(false)) return 1;
        } else if (act < 9) {
            clock.advance(60);
            if (!tick(*client) || !tick(*server)) return 1;
            drain(*client);
            drain(*server);
        } else if (act == 9 && restarts_left > 0) {
            --restarts_left;
            if (!restart(rng.below(2) == 0) || !settle(round)) return 1;
        } else if (act == 12 && faults_left > 0) {
            --faults_left;
            if (!store_fault(rng.below(2) == 0, rng.below(2) == 0) || !settle(round)) return 1;
        } else if (act == 10) {
            const bool to_server = rng.below(2) == 0;
            auto& taken = to_server ? path.taken_by_server : path.taken_by_client;
            if (!taken.empty()) {
                const Packet p = taken[rng.below(static_cast<unsigned>(taken.size()))];
                if (!(to_server ? *server : *client).offer(p)) return 1;
                note();
            }
        } else {
            auto& qd = rng.below(2) == 0 ? path.c2s : path.s2c;
            if (!qd.empty()) qd.pop_front();
        }
    }
    for (int i = 0; i < 400 && !rec.linked; ++i) if (!round()) return 1;
    for (int i = 0; i < 3; ++i) if (!round()) return 1;  // and stays linked
    rec.add("end", "", 0, 0, false);
    return walk::write(args.out, "CoreLinkEpochTraceData", rec.lines, "") ? 0 : 1;
}
