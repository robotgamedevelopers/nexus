// Tests of the window host's one scratch buffer (core/window/shared_scratch.h; WindowScratch.tla):
//   unit  one holder at a time (another slot is refused busy, then takes it once it is released), the bound (past it
//         refused too_long and nothing kept), the bytes kept (the largest size given, never past the bound), and a
//         race of two slots on two threads that must see each order: slot A holds while B is refused, and B holds
//         while A is refused. No real time: every wait is a bounded spin.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <thread>

#include "check.h"
#include "window/shared_scratch.h"

using nexus::core::platform::Code;
using nexus::core::platform::Status;
using nexus::core::window::SharedScratch;

namespace {

void test_one_holder_at_a_time() {
    SharedScratch scratch(64);
    CHECK(scratch.holder() == SharedScratch::kFree);
    SharedScratch::Lease a, b;
    CHECK_OK(scratch.acquire(1, 16, a));
    CHECK(a.held() && a.data() != nullptr);
    CHECK(scratch.holder() == 1);
    CHECK_REFUSED(scratch.acquire(2, 16, b), Code::busy);
    CHECK(!b.held() && b.data() == nullptr);
    // The holder itself cannot take it twice.
    SharedScratch::Lease again;
    CHECK_REFUSED(scratch.acquire(1, 16, again), Code::busy);
    CHECK(scratch.holder() == 1);
    a.release();
    CHECK(!a.held());
    CHECK(scratch.holder() == SharedScratch::kFree);
    CHECK_OK(scratch.acquire(2, 16, b));
    CHECK(scratch.holder() == 2);
    // A held lease cannot be given again, and kFree is no slot.
    CHECK_REFUSED(scratch.acquire(3, 16, b), Code::invalid);
    SharedScratch::Lease c;
    b.release();
    CHECK_REFUSED(scratch.acquire(SharedScratch::kFree, 16, c), Code::invalid);
    CHECK(scratch.holder() == SharedScratch::kFree);
    {
        SharedScratch::Lease scoped;
        CHECK_OK(scratch.acquire(3, 8, scoped));
        CHECK(scratch.holder() == 3);
    }
    CHECK(scratch.holder() == SharedScratch::kFree);  // the lease's end releases it
}

void test_bound_and_bytes_kept() {
    SharedScratch scratch(64);
    SharedScratch::Lease l;
    CHECK_REFUSED(scratch.acquire(1, 65, l), Code::too_long);
    CHECK(scratch.holder() == SharedScratch::kFree);
    CHECK(scratch.capacity() == 0);
    CHECK_OK(scratch.acquire(1, 40, l));
    CHECK(scratch.capacity() == 40);
    l.release();
    CHECK_OK(scratch.acquire(2, 8, l));
    CHECK(scratch.capacity() == 40);  // kept, not shrunk
    l.release();
    CHECK_OK(scratch.acquire(3, 64, l));
    CHECK(scratch.capacity() == 64);
    l.release();
    CHECK(scratch.capacity() <= scratch.limit());
    // The default bound is the largest frame the display takes: kMaxSurfaceDimension a side, four bytes a pixel.
    CHECK(SharedScratch().limit() == nexus::core::window::kSharedScratchLimit);
    CHECK(nexus::core::window::kSharedScratchLimit == std::size_t{16384} * 16384u * 4u);
}

// Two threads, two slots, many rounds. Each round both meet at a barrier and ask at once; the one that wins holds
// the buffer, writes its slot into it, and keeps it until the other has asked (and must have been refused busy),
// then checks its bytes are still its own and releases. The test passes only when each slot has won at least once.
class Race {
public:
    static constexpr std::uint64_t kSpinBound = std::uint64_t{1} << 28;
    static constexpr int kMaxRounds = 200000;
    static constexpr int kEnough = 3;

    void run() {
        std::thread t0([this] { side(0); });
        std::thread t1([this] { side(1); });
        t0.join();
        t1.join();
        std::printf("race: %d rounds, slot 1 won %d, slot 2 won %d\n", rounds_, wins_[0].load(), wins_[1].load());
        CHECK(!aborted_.load());
        CHECK(bad_.load() == 0);
        CHECK(wins_[0].load() + wins_[1].load() == rounds_);
        CHECK(wins_[0].load() > 0);  // slot 1 held while slot 2 was refused
        CHECK(wins_[1].load() > 0);  // slot 2 held while slot 1 was refused
        CHECK(scratch_.holder() == SharedScratch::kFree);
    }

private:
    template <typename Pred>
    bool spin_until(Pred pred) {
        for (std::uint64_t i = 0; i < kSpinBound; ++i) {
            if (pred()) return true;
            if (aborted_.load(std::memory_order_acquire)) return false;
            std::this_thread::yield();
        }
        aborted_.store(true, std::memory_order_release);
        return false;
    }

    // A two-thread sense-reversing barrier.
    bool barrier(bool& sense) {
        sense = !sense;
        if (arrived_.fetch_add(1, std::memory_order_acq_rel) == 1) {
            arrived_.store(0, std::memory_order_relaxed);
            phase_.store(sense, std::memory_order_release);
            return true;
        }
        const bool want = sense;
        return spin_until([&] { return phase_.load(std::memory_order_acquire) == want; });
    }

    void side(int me) {
        const SharedScratch::SlotId slot = static_cast<SharedScratch::SlotId>(me + 1);
        bool sense = false;
        for (int round = 0; round < kMaxRounds; ++round) {
            if (!barrier(sense)) return;
            if (stop_.load(std::memory_order_acquire)) return;
            // The last to reach the barrier goes on first, and on one processor that is the same thread every time. So a
            // slot that has won often enough lets the other hold it first, until that one has too.
            if (wins_[me].load() >= kEnough && wins_[1 - me].load() < kEnough &&
                !spin_until([&] { return scratch_.holder() != SharedScratch::kFree; })) return;
            SharedScratch::Lease lease;
            const Status st = scratch_.acquire(slot, 64, lease);
            if (st.ok()) {
                for (int i = 0; i < 64; ++i) lease.data()[i] = static_cast<std::uint8_t>(slot);
                asked_.fetch_add(1, std::memory_order_acq_rel);
                if (!spin_until([&] { return asked_.load(std::memory_order_acquire) == 2; })) return;
                for (int i = 0; i < 64; ++i) {
                    if (lease.data()[i] != static_cast<std::uint8_t>(slot)) bad_.fetch_add(1);
                }
                if (scratch_.holder() != slot) bad_.fetch_add(1);
                wins_[me].fetch_add(1);
                lease.release();
            } else {
                if (st.code != Code::busy) bad_.fetch_add(1);
                asked_.fetch_add(1, std::memory_order_acq_rel);
            }
            if (!barrier(sense)) return;
            if (me == 0) {
                asked_.store(0, std::memory_order_relaxed);
                rounds_ = round + 1;
                if ((wins_[0].load() >= kEnough && wins_[1].load() >= kEnough) || bad_.load() != 0) stop_.store(true, std::memory_order_release);
            }
            if (!barrier(sense)) return;
        }
    }

    SharedScratch scratch_{64};
    std::atomic<int> arrived_{0};
    std::atomic<bool> phase_{false};
    std::atomic<int> asked_{0};
    std::atomic<int> wins_[2]{{0}, {0}};
    std::atomic<int> bad_{0};
    std::atomic<bool> stop_{false};
    std::atomic<bool> aborted_{false};
    int rounds_ = 0;
};

void test_race_sees_both_orders() {
    Race race;
    race.run();
}

}  // namespace

int main() {
    test_one_holder_at_a_time();
    test_bound_and_bytes_kept();
    test_race_sees_both_orders();
    return check::finish("window_scratch");
}
