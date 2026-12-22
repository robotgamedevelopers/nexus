// Unit tests of the handle handoff's portable part (core/platform/handoff.h), on every platform: the frame as written
// and read, the object names (bound to the pid, the handle value and the nonce), the sender's settle and the receiver's
// take over a fake of the OS. No OS call, no time. The Windows calls are core_local_test's (pass_to_child,
// pass_nonce_bound, pass_withdrawn, pass_refusals); the state machine is models/CoreHandoff.tla, bound by
// handoff_walk.cpp.
#include <string>
#include <vector>

#include "check.h"
#include "platform/handoff.h"

namespace handoff = nexus::core::platform::handoff;

namespace {

void phase(const char* name) {
    std::printf("-- %s\n", name);
    std::fflush(stdout);
}

handoff::Frame sample(std::uint64_t handle, unsigned char fill) {
    handoff::Frame f;
    f.handle = handle;
    f.nonce.fill(fill);
    return f;
}

void frame_round_trip() {
    handoff::Frame f = sample(0x1234, 0);
    for (std::size_t i = 0; i < f.nonce.size(); ++i) f.nonce[i] = static_cast<unsigned char>(i * 17 + 3);
    unsigned char bytes[handoff::frame_bytes] = {};
    handoff::encode(f, bytes);
    CHECK(bytes[0] == 'H');
    handoff::Frame back;
    CHECK(handoff::decode(bytes, back));
    CHECK(back.handle == f.handle);
    CHECK(back.nonce == f.nonce);
    CHECK(handoff::frame_bytes == 25);
}

// Another tag, a zero handle and a pseudo-handle (negative as a signed value) are no frame.
void frame_refusals() {
    unsigned char bytes[handoff::frame_bytes] = {};
    handoff::Frame f;
    CHECK(!handoff::decode(bytes, f));
    handoff::encode(sample(0, 1), bytes);
    CHECK(!handoff::decode(bytes, f));
    handoff::encode(sample(~std::uint64_t{0}, 1), bytes);  // INVALID_HANDLE_VALUE
    CHECK(!handoff::decode(bytes, f));
    handoff::encode(sample(8, 1), bytes);
    bytes[0] = 'X';
    CHECK(!handoff::decode(bytes, f));
    bytes[0] = 'H';
    CHECK(handoff::decode(bytes, f) && f.handle == 8);
}

// Each name differs with the object, the pid, the handle value and every byte of the nonce.
void names_bind_the_nonce() {
    const handoff::Frame f = sample(8, 0xab);
    const std::string claim = handoff::object_name(handoff::Object::claim, 77, f);
    CHECK(claim == "nx-hc-77-8-abababababababababababababababab");
    CHECK(handoff::object_name(handoff::Object::ack, 77, f) == "nx-ha-77-8-abababababababababababababababab");
    CHECK(handoff::object_name(handoff::Object::claim, 78, f) != claim);
    CHECK(handoff::object_name(handoff::Object::claim, 77, sample(12, 0xab)) != claim);
    for (std::size_t i = 0; i < handoff::nonce_bytes; ++i) {
        handoff::Frame g = f;
        g.nonce[i] ^= 0x01;
        CHECK(handoff::object_name(handoff::Object::claim, 77, g) != claim);
    }
}

// The sender's view: a claim taken by whichever side asks first, the ACK, the receiver's life; what settle asked.
struct Sender {
    bool ack = false, claim_free = true, alive = true;
    std::vector<std::string> calls;
    bool acked() { calls.push_back("acked"); return ack; }
    bool take_claim() {
        calls.push_back("claim");
        const bool won = claim_free;
        claim_free = false;
        return won;
    }
    bool receiver_alive() { calls.push_back("alive"); return alive; }
};

void settle_cases() {
    {  // the ACK set: close, without touching the claim
        Sender s;
        s.ack = true;
        CHECK(handoff::settle(s, false) == handoff::Settle::acked);
        CHECK(s.calls == std::vector<std::string>{"acked"});
        CHECK(s.claim_free);
    }
    {  // woken without the ACK and no deadline: keep, the claim untouched
        Sender s;
        CHECK(handoff::settle(s, false) == handoff::Settle::keep);
        CHECK(s.claim_free);
    }
    {  // the deadline, nobody took it: the sender takes the claim and closes
        Sender s;
        CHECK(handoff::settle(s, true) == handoff::Settle::expired);
        CHECK(!s.claim_free);
        CHECK(s.calls == (std::vector<std::string>{"acked", "claim"}));
    }
    {  // the deadline, the receiver holds the claim and lives: keep (it is between its duplicate and its ACK)
        Sender s;
        s.claim_free = false;
        CHECK(handoff::settle(s, true) == handoff::Settle::keep);
    }
    {  // the deadline, the receiver took the claim and died: close
        Sender s;
        s.claim_free = false;
        s.alive = false;
        CHECK(handoff::settle(s, true) == handoff::Settle::orphaned);
    }
}

// The receiver's view; `log` is the order of its calls.
struct Receiver {
    bool named = true, claim_free = true, dup_ok = true;
    std::vector<std::string> log;
    bool open() { log.push_back("open"); return named; }
    bool take_claim() {
        log.push_back("claim");
        const bool won = claim_free;
        claim_free = false;
        return won;
    }
    bool duplicate() { log.push_back("dup"); return dup_ok; }
    void set_ack() { log.push_back("ack"); }
    void close() { log.push_back("close"); }
};

void take_cases() {
    {
        Receiver r;
        CHECK(handoff::take(r) == handoff::Take::taken);
        CHECK(r.log == (std::vector<std::string>{"open", "claim", "dup", "ack", "close"}));
    }
    {  // nothing named so (forged, stale, replayed after the sender closed): nothing else is done
        Receiver r;
        r.named = false;
        CHECK(handoff::take(r) == handoff::Take::unknown);
        CHECK(r.log == std::vector<std::string>{"open"});
    }
    {  // the claim taken already (a replay while the sender still holds it, or withdrawn): no duplicate, no ACK
        Receiver r;
        r.claim_free = false;
        CHECK(handoff::take(r) == handoff::Take::claimed);
        CHECK(r.log == (std::vector<std::string>{"open", "claim", "close"}));
    }
    {  // the duplicate failed: the ACK is set all the same, so the sender closes its own copy
        Receiver r;
        r.dup_ok = false;
        CHECK(handoff::take(r) == handoff::Take::failed);
        CHECK(r.log == (std::vector<std::string>{"open", "claim", "dup", "ack", "close"}));
    }
    {  // one claim, two takes: the second is refused
        Receiver r;
        CHECK(handoff::take(r) == handoff::Take::taken);
        CHECK(handoff::take(r) == handoff::Take::claimed);
    }
}

}  // namespace

int main() {
    phase("frame_round_trip");
    frame_round_trip();
    phase("frame_refusals");
    frame_refusals();
    phase("names_bind_the_nonce");
    names_bind_the_nonce();
    phase("settle_cases");
    settle_cases();
    phase("take_cases");
    take_cases();
    return check::finish("core_handoff_test");
}
