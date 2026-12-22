// The handoff's walk for CoreHandoffTrace.tla: the real handoff code (platform/handoff.h: the frame, the object
// names, the sender's settle and the receiver's take) run over a fake of the OS that holds what Windows would: the
// sender's handle table (three slots, a closed one reused by the next staging, as Windows reuses handle values), the
// named objects (a name lookup, a one-shot claim, an ACK), and the receiving process's life. A seeded walk stages
// handles, has the receiver take frames (the newest, or any written before: replays and stale frames), settles the
// sender's entries (its wait saw the ACK, or its deadline passed), and, at its end on odd seeds, kills the receiver
// after it took a claim and before its duplicate.
// Between the receiver's calls it lets the sender settle, so the take and the sender's withdrawal interleave as two
// processes would. After each step it records what the fake OS holds.
//
// --faulty-closesource: the fake duplicate closes the sender's slot (DUPLICATE_CLOSE_SOURCE), which the trace check
// must reject (Matches). --faulty-nononce: the objects are named without the nonce, so a stale frame opens another
// handoff's objects, a step the spec does not allow (deadlock).
//
// What the walk does not reach: the Windows calls themselves and the threadpool wait (win32.cpp), which the Windows
// functional tests in local_test.cpp exercise (pass_to_child, pass_nonce_bound, pass_withdrawn, pass_refusals).
#include <map>

#include "platform/handoff.h"
#include "walk.h"

namespace handoff = nexus::core::platform::handoff;

namespace {

constexpr int kSlots = 3;
constexpr int kMaxNonce = 40;  // CoreHandoffTrace.cfg MaxNonce; the last is kept for the walk's end
constexpr std::uint32_t kSenderPid = 4242;

struct Died {};

struct World {
    explicit World(walk::Random& r) : random(r) {}
    walk::Random& random;
    bool closesource = false, nononce = false;
    bool die_in_dup = false;  // the walk's end: the receiver dies after taking the claim, before its duplicate
    std::vector<std::string> records;

    int table[kSlots + 1] = {};  // table[s]: the handoff staged in slot s, 0 when free
    struct Handoff {
        int slot = 0;
        handoff::Frame frame;
        const char* phase = "none";
        int claim = 0;  // 0 free, 1 receiver, 2 sender
        bool acked = false;
        int closes = 0;
    };
    Handoff h[kMaxNonce + 1];
    int next = 1;
    std::map<std::string, int> named;  // object name -> handoff
    std::vector<int> sent;              // the handoffs whose frames were written, in order
    bool alive = true;
    const char* rxst = "idle";

    std::string name(handoff::Object object, const handoff::Frame& frame) const {
        handoff::Frame f = frame;
        if (nononce) f.nonce.fill(0);
        return handoff::object_name(object, kSenderPid, f);
    }

    void emit(const std::string& op, const std::string& fields) {
        static const char* claims[] = {"\"free\"", "\"receiver\"", "\"sender\""};
        std::string table_s, phase_s, claim_s, acked_s, closes_s;
        for (int s = 1; s <= kSlots; ++s) table_s += (s > 1 ? ", " : "") + std::to_string(table[s]);
        for (int n = 1; n <= kMaxNonce; ++n) {
            const char* sep = n > 1 ? ", " : "";
            phase_s += sep + std::string("\"") + h[n].phase + "\"";
            claim_s += sep + std::string(claims[h[n].claim]);
            acked_s += sep + walk::boolean(h[n].acked);
            closes_s += sep + std::to_string(h[n].closes);
        }
        records.push_back("[op |-> \"" + op + "\"" + fields + ", table |-> <<" + table_s + ">>, phase |-> <<" + phase_s +
                          ">>, claim |-> <<" + claim_s + ">>, acked |-> <<" + acked_s + ">>, closes |-> <<" + closes_s +
                          ">>, rxst |-> \"" + rxst + "\", alive |-> " + walk::boolean(alive) + "]");
    }
    static std::string plain(int s = 0, int n = 0, bool d = false, int fs = 0, int fn = 0, int t = 0) {
        return ", s |-> " + std::to_string(s) + ", n |-> " + std::to_string(n) + ", d |-> " + walk::boolean(d) +
               ", f |-> <<" + std::to_string(fs) + ", " + std::to_string(fn) + ">>, t |-> " + std::to_string(t);
    }

    // send_handle: a fresh duplicate in a free slot (handle value 4 * slot), its two objects, the frame written.
    bool stage(int last = kMaxNonce - 1) {
        if (!alive || next > last) return false;
        int free_slots[kSlots], count = 0;
        for (int s = 1; s <= kSlots; ++s) {
            if (table[s] == 0) free_slots[count++] = s;
        }
        if (count == 0) return false;
        const int s = free_slots[random.below(static_cast<unsigned>(count))];
        const int n = next++;
        Handoff& x = h[n];
        x.slot = s;
        x.frame.handle = static_cast<std::uint64_t>(4 * s);
        for (auto& b : x.frame.nonce) b = static_cast<unsigned char>(random.below(256));
        x.phase = "staged";
        table[s] = n;
        named[name(handoff::Object::claim, x.frame)] = n;
        named[name(handoff::Object::ack, x.frame)] = n;
        sent.push_back(n);
        emit("stage", plain(s));
        return true;
    }

    // The sender closes its own staged value (whatever the slot holds now) and its objects.
    void close_staged(int n) {
        Handoff& x = h[n];
        const int o = table[x.slot];
        if (o != 0) ++h[o].closes;
        table[x.slot] = 0;
        x.phase = "closed";
        for (handoff::Object object : {handoff::Object::claim, handoff::Object::ack}) {
            auto it = named.find(name(object, x.frame));
            if (it != named.end() && it->second == n) named.erase(it);
        }
    }

    struct SenderOs {
        World& w;
        int n;
        bool acked() { return w.h[n].acked; }
        bool take_claim() {
            if (w.h[n].claim != 0) return false;
            w.h[n].claim = 2;
            return true;
        }
        bool receiver_alive() { return w.alive; }
    };

    // The sender's wait for handoff n ended: the ACK (only when it is set), or its deadline.
    void settle(int n, bool deadline) {
        SenderOs os{*this, n};
        if (handoff::settle(os, deadline) != handoff::Settle::keep) close_staged(n);
        emit("settle", plain(0, n, deadline));
    }

    std::vector<int> staged() const {
        std::vector<int> out;
        for (int n = 1; n < next; ++n) {
            if (std::string(h[n].phase) == "staged") out.push_back(n);
        }
        return out;
    }

    // What another process may do between two of the receiver's calls: the sender settles an entry.
    void interleave() {
        while (random.below(3) == 0) {
            const std::vector<int> live = staged();
            if (live.empty()) break;
            const int n = live[random.below(static_cast<unsigned>(live.size()))];
            settle(n, h[n].acked ? random.below(2) == 0 : true);
        }
    }
    void die() {
        alive = false;
        rxst = "idle";
        emit("die", plain());
        throw Died{};
    }

    struct ReceiverOs {
        World& w;
        handoff::Frame frame;
        int fs, fn;  // the frame as the model names it: <<slot, nonce>>
        int target = 0;
        bool open() {
            w.interleave();
            auto it = w.named.find(w.name(handoff::Object::claim, frame));
            target = it == w.named.end() ? 0 : it->second;
            if (target != 0 && w.named.count(w.name(handoff::Object::ack, frame)) == 0) target = 0;
            w.rxst = target != 0 ? "opened" : "idle";
            w.emit("open", plain(0, 0, false, fs, fn, target));
            return target != 0;
        }
        bool take_claim() {
            w.interleave();
            const bool won = w.h[target].claim == 0;
            if (won) w.h[target].claim = 1;
            w.rxst = won ? "claimed" : "idle";
            w.emit("claim", plain());
            return won;
        }
        bool duplicate() {
            if (w.die_in_dup) w.die();
            w.interleave();
            const int s = static_cast<int>(frame.handle / 4);
            const int o = s >= 1 && s <= kSlots ? w.table[s] : 0;
            if (w.closesource && o != 0) {
                ++w.h[o].closes;
                w.table[s] = 0;
            }
            w.rxst = "duped";
            w.emit("dup", plain());
            return o != 0;
        }
        void set_ack() {
            w.interleave();
            w.h[target].acked = true;
            w.rxst = "idle";
            w.emit("ack", plain());
        }
        void close() {}
    };

    // recv_handle: read a frame (the newest, or any written before) and take it.
    bool receive(bool newest = false) {
        if (!alive || sent.empty()) return false;
        const int n = newest || random.below(2) == 0 ? sent.back() : sent[random.below(static_cast<unsigned>(sent.size()))];
        unsigned char bytes[handoff::frame_bytes];
        handoff::encode(h[n].frame, bytes);
        handoff::Frame frame;
        if (!handoff::decode(bytes, frame)) return false;
        ReceiverOs os{*this, frame, h[n].slot, n, 0};
        try {
            (void)handoff::take(os);
        } catch (const Died&) {
        }
        return true;
    }
};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "closesource" && args.faulty != "nononce") return 2;
    walk::Random random(args.seed);
    World w(random);
    w.closesource = args.faulty == "closesource";
    w.nononce = args.faulty == "nononce";
    w.emit("start", World::plain());
    // The frame's own checks, as the code reads it: another tag, or no handle, is no frame.
    {
        unsigned char bytes[handoff::frame_bytes] = {};
        handoff::Frame f;
        if (handoff::decode(bytes, f)) return 3;
        bytes[0] = handoff::frame_tag;
        if (handoff::decode(bytes, f)) return 3;
    }
    int idle = 0;
    while (static_cast<int>(w.records.size()) <= args.steps && idle < 1000) {
        const std::size_t before = w.records.size();
        const unsigned choice = random.below(10);
        if (choice < 3) {
            (void)w.stage();
        } else if (choice < 7) {
            (void)w.receive();
        } else {
            const std::vector<int> live = w.staged();
            if (!live.empty()) {
                const int n = live[random.below(static_cast<unsigned>(live.size()))];
                w.settle(n, w.h[n].acked ? random.below(2) == 0 : true);
            }
        }
        idle = w.records.size() == before ? idle + 1 : 0;
    }
    // The end, on odd seeds: a last handle staged, and the receiver dies holding its claim, before its duplicate (the
    // sender settles it as orphaned). Then every entry still staged meets its deadline, as the sender's waits would.
    if (args.seed % 2 == 1 && w.stage(kMaxNonce)) {
        w.die_in_dup = true;
        (void)w.receive(true);
    }
    for (int round = 0; round < 4; ++round) {
        for (int n : w.staged()) w.settle(n, true);
        if (w.alive) {
            for (int n : w.staged()) {
                if (w.h[n].claim == 1) return 4;  // a claim held by a receiver that is not mid-take: the walk is wrong
            }
        }
    }
    return walk::write(args.out, "CoreHandoffTraceData", w.records, "") ? 0 : 1;
}
