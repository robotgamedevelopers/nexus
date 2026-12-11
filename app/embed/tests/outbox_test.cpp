// Unit tests of the decision outbox (src/outbox.h): ordering, capacity full and empty, frame stamps, close, wrap of
// the counters past the ring, and a producer and a consumer on two threads. No clock, no sockets, no files.

#include "outbox.h"
#include "test_check.h"

#include <cstring>
#include <thread>
#include <vector>

using nexus::embed::Outbox;
using R = Outbox::Result;

namespace {

nxe_decision dec(std::uint32_t kind, std::int64_t a0 = 0) {
    nxe_decision d{};
    d.kind = kind;
    d.args[0] = a0;
    std::strncpy(d.tag, "move", sizeof d.tag - 1);
    return d;
}

void test_capacity_rule() {
    CHECK(Outbox::valid_capacity(1));
    CHECK(Outbox::valid_capacity(256));
    CHECK(Outbox::valid_capacity(65536));
    CHECK(!Outbox::valid_capacity(0));
    CHECK(!Outbox::valid_capacity(3));
    CHECK(!Outbox::valid_capacity(131072));
}

void test_empty_and_bad_args() {
    Outbox ob(4);
    nxe_decision out[4];
    std::uint32_t n = 99;
    CHECK(ob.poll(out, 4, &n) == R::Empty && n == 0);
    CHECK(ob.poll(nullptr, 4, &n) == R::BadArg);
    CHECK(ob.poll(out, 0, &n) == R::BadArg);
    CHECK(ob.poll(out, 4, nullptr) == R::BadArg);
}

void test_order_and_seq() {
    Outbox ob(8);
    for (std::uint32_t k = 1; k <= 5; ++k) {
        std::uint64_t seq = 0;
        CHECK(ob.post(dec(k, k * 10), &seq) == R::Ok);
        CHECK(seq == k);
    }
    nxe_decision out[8];
    std::uint32_t n = 0;
    CHECK(ob.poll(out, 2, &n) == R::Ok && n == 2);
    CHECK(out[0].seq == 1 && out[0].kind == 1 && out[0].args[0] == 10);
    CHECK(out[1].seq == 2 && out[1].kind == 2);
    CHECK(std::strcmp(out[0].tag, "move") == 0);
    CHECK(ob.poll(out, 8, &n) == R::Ok && n == 3);
    CHECK(out[0].seq == 3 && out[2].seq == 5 && out[2].kind == 5);
    CHECK(ob.poll(out, 8, &n) == R::Empty);
}

void test_full_and_drain() {
    Outbox ob(4);
    for (int i = 0; i < 4; ++i) CHECK(ob.post(dec(1)) == R::Ok);
    CHECK(ob.post(dec(9)) == R::Full);
    CHECK(ob.head() - ob.tail() == 4);
    CHECK(ob.last_seq() == 4); // a refused post takes no seq
    nxe_decision out[4];
    std::uint32_t n = 0;
    CHECK(ob.poll(out, 1, &n) == R::Ok && n == 1 && out[0].seq == 1);
    std::uint64_t seq = 0;
    CHECK(ob.post(dec(2), &seq) == R::Ok && seq == 5);
    CHECK(ob.poll(out, 4, &n) == R::Ok && n == 4);
    CHECK(out[0].seq == 2 && out[3].seq == 5 && out[3].kind == 2);
}

void test_capacity_one() {
    Outbox ob(1);
    CHECK(ob.post(dec(1)) == R::Ok);
    CHECK(ob.post(dec(2)) == R::Full);
    nxe_decision out[1];
    std::uint32_t n = 0;
    CHECK(ob.poll(out, 1, &n) == R::Ok && out[0].kind == 1);
    CHECK(ob.post(dec(3)) == R::Ok);
    CHECK(ob.poll(out, 1, &n) == R::Ok && out[0].kind == 3 && out[0].seq == 2);
}

void test_wrap_many_laps() {
    // Counters run far past the ring: slot = counter & mask must keep order on every lap.
    Outbox ob(4);
    std::uint64_t expect = 1;
    nxe_decision out[3];
    for (int lap = 0; lap < 1000; ++lap) {
        CHECK(ob.post(dec(static_cast<std::uint32_t>(lap))) == R::Ok);
        CHECK(ob.post(dec(static_cast<std::uint32_t>(lap))) == R::Ok);
        CHECK(ob.post(dec(static_cast<std::uint32_t>(lap))) == R::Ok);
        std::uint32_t n = 0;
        CHECK(ob.poll(out, 3, &n) == R::Ok && n == 3);
        for (std::uint32_t i = 0; i < n; ++i) CHECK(out[i].seq == expect++);
    }
    CHECK(ob.head() == 3000 && ob.tail() == 3000);
}

void test_frame_stamps() {
    Outbox ob(8);
    CHECK(ob.post(dec(1)) == R::Ok); // before any frame: 0
    CHECK(ob.note_frame(100) == R::Ok);
    std::int64_t f = -1;
    CHECK(ob.post(dec(2), nullptr, &f) == R::Ok && f == 100);
    CHECK(ob.note_frame(100) == R::Ok); // the same frame again is fine
    CHECK(ob.note_frame(99) == R::BadArg);
    CHECK(ob.frame() == 100);
    CHECK(ob.note_frame(250) == R::Ok);
    // The record's own seq and frame are the library's: whatever the decide callback wrote is replaced.
    nxe_decision forged = dec(3);
    forged.seq = 777;
    forged.observed_frame = 5;
    CHECK(ob.post(forged) == R::Ok);
    nxe_decision out[8];
    std::uint32_t n = 0;
    CHECK(ob.poll(out, 8, &n) == R::Ok && n == 3);
    CHECK(out[0].observed_frame == 0 && out[1].observed_frame == 100 && out[2].observed_frame == 250);
    CHECK(out[2].seq == 3);
}

void test_close() {
    Outbox ob(4);
    CHECK(ob.post(dec(1)) == R::Ok);
    CHECK(ob.post(dec(2)) == R::Ok);
    ob.close();
    CHECK(ob.closed());
    CHECK(ob.post(dec(3)) == R::Closed);
    nxe_decision out[4];
    std::uint32_t n = 0;
    CHECK(ob.poll(out, 1, &n) == R::Ok && out[0].seq == 1); // what was queued is still polled
    CHECK(ob.poll(out, 4, &n) == R::Ok && n == 1 && out[0].seq == 2);
    CHECK(ob.poll(out, 4, &n) == R::Closed && n == 0);
}

void test_two_threads() {
    // One producer, one consumer, a small ring: every record arrives once, in order. Ends by count, not by time.
    constexpr std::uint64_t kTotal = 200000;
    Outbox ob(8);
    std::thread producer([&] {
        std::uint64_t posted = 0;
        while (posted < kTotal) {
            if (ob.post(dec(1, static_cast<std::int64_t>(posted))) == R::Ok) ++posted;
            else std::this_thread::yield();
        }
    });
    std::uint64_t expect = 1;
    bool ok = true;
    nxe_decision out[5];
    while (expect <= kTotal) {
        std::uint32_t n = 0;
        if (ob.poll(out, 5, &n) != R::Ok) {
            std::this_thread::yield();
            continue;
        }
        for (std::uint32_t i = 0; i < n; ++i) {
            ok = ok && out[i].seq == expect && out[i].args[0] == static_cast<std::int64_t>(expect - 1);
            ++expect;
        }
    }
    producer.join();
    CHECK(ok);
    CHECK(ob.head() == kTotal && ob.tail() == kTotal);
}

} // namespace

int main() {
    test_capacity_rule();
    test_empty_and_bad_args();
    test_order_and_seq();
    test_full_and_drain();
    test_capacity_one();
    test_wrap_many_laps();
    test_frame_stamps();
    test_close();
    test_two_threads();
    return test_check_report("outbox_test");
}
