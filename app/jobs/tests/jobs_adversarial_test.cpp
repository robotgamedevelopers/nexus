#include "jobs/jobs.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace {

using namespace nexus::app::jobs;

int g_checks = 0;
int g_failed = 0;

#define CHECK(expr)                                                               \
    do {                                                                          \
        ++g_checks;                                                               \
        if (!(expr)) {                                                            \
            ++g_failed;                                                           \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr);          \
        }                                                                         \
    } while (0)

struct TempDir {
    std::filesystem::path path;
    TempDir() {
#if !defined(_WIN32)
        std::string tmpl = (std::filesystem::temp_directory_path() / "nexus_jobs_adv_XXXXXX").string();
        char* made = ::mkdtemp(tmpl.data());
        if (made != nullptr) path = made;
#else
        path = std::filesystem::temp_directory_path() / "nexus_jobs_adv_win";
        std::filesystem::create_directories(path);
#endif
    }
    ~TempDir() {
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

struct FixedClock final : public Clock {
    std::int64_t now = 1000;
    std::int64_t now_seconds() override { return now; }
};

struct AllowAllCaps final : public CapabilityChecker {
    bool granted(const std::string&, const std::string&) const override { return true; }
};

struct CorruptOverflowReserveStore final : public ReserveStore {
    bool fail_save = false;
    int cap = 4;
    std::vector<ReserveLease> leases;

    Status load(int& capacity, std::vector<ReserveLease>& out) override {
        capacity = cap;
        out = leases;
        return Status{};
    }
    Status save(int capacity, const std::vector<ReserveLease>& in) override {
        if (fail_save) return Status{Code::os, 0, "simulated save failure"};
        cap = capacity;
        leases = in;
        return Status{};
    }
};

void test_timers_overflow_and_edges() {
    const std::int64_t imin = std::numeric_limits<std::int64_t>::min();
    const std::int64_t imax = std::numeric_limits<std::int64_t>::max();

    // Exact wrap-to-zero regression: INT64_MIN -> INT64_MAX with period 1 must saturate at INT64_MAX!
    CHECK(next_timer_due(imin, 1, imax) == imax);
    CHECK(next_timer_due(0, 0, 100) == 0);
    CHECK(next_timer_due(0, -10, 100) == 0);
    CHECK(next_timer_due(500, 60, 100) == 500);
    CHECK(next_timer_due(imax - 10, 60, imax - 5) == imax);
    CHECK(next_timer_due(100, imax, 200) == imax);

    FixedClock clk;
    AuditLog audit(clk);
    TimerWheel wheel(clk, audit);
    TimerEntry out;

    // Invalid specs rejected cleanly
    CHECK(!wheel.post(TimerSpec{}, out).ok());
    TimerSpec both;
    both.owner = "emma";
    both.message = "hi";
    both.at_unix = 2000;
    both.in_seconds = 60;
    CHECK(!wheel.post(both, out).ok());

    // Overflow in_seconds near INT64_MAX
    clk.now = imax - 10;
    TimerSpec ov;
    ov.owner = "emma";
    ov.message = "hi";
    ov.in_seconds = 100;
    CHECK(!wheel.post(ov, out).ok());

    // Period out of range
    clk.now = 1000;
    TimerSpec bad_per;
    bad_per.owner = "emma";
    bad_per.message = "hi";
    bad_per.every_seconds = 1;  // below 5m min
    CHECK(!wheel.post(bad_per, out).ok());
    bad_per.every_seconds = kMaxTimerPeriodSeconds + 1;
    CHECK(!wheel.post(bad_per, out).ok());

    // Key replacement: second post with same key replaces first without stacking
    TimerSpec k1;
    k1.owner = "emma";
    k1.key = "heartbeat";
    k1.message = "v1";
    k1.in_seconds = 60;
    TimerEntry e1, e2;
    CHECK(wheel.post(k1, e1).ok());
    k1.message = "v2";
    k1.in_seconds = 120;
    CHECK(wheel.post(k1, e2).ok());
    CHECK(e2.id != e1.id);

    std::vector<TimerEntry> due1, due2, due3;
    clk.now = 1060;
    CHECK(wheel.step("emma", false, due1).ok());
    CHECK(due1.empty());  // e1 was replaced!
    clk.now = 1120;
    CHECK(wheel.step("emma", false, due2).ok());
    CHECK(due2.size() == 1u && due2[0].message == "v2");
    // Second step at same time does NOT double-fire (receipt dedup)
    CHECK(wheel.step("emma", false, due3).ok());
    CHECK(due3.empty());
}

void test_reserve_overflow_rollback_and_edges() {
    FixedClock clk;
    AuditLog audit(clk);
    AllowAllCaps caps;
    CorruptOverflowReserveStore store;

    // Load two leases with INT_MAX slots -> used_slots() must saturate without signed overflow UB!
    ReserveLease l1;
    l1.owner = "a";
    l1.token = "t1";
    l1.expires_unix = 9999;
    l1.slots = std::numeric_limits<int>::max();
    ReserveLease l2 = l1;
    l2.owner = "b";
    l2.token = "t2";
    store.leases = {l1, l2};

    ReservePool pool(clk, audit, &store, &caps);
    CHECK(pool.load().ok());
    int avail = -1;
    CHECK(!pool.check_slot("c", 1, false, avail));
    CHECK(avail == 0);

    // Clear leases, test set-capacity rollback when store->save() fails!
    store.leases.clear();
    CHECK(pool.load().ok());
    CHECK(pool.capacity() == 4);
    store.fail_save = true;
    ReserveRequest set_req;
    set_req.action = "set";
    set_req.principal = "glenn";
    set_req.has_slots = true;
    set_req.slots = 16;
    ReserveReply rep;
    CHECK(!pool.execute(set_req, rep).ok());
    CHECK(pool.capacity() == 4);  // Rolled back!

    // Valid set succeeds once store is healthy
    store.fail_save = false;
    CHECK(pool.execute(set_req, rep).ok());
    CHECK(pool.capacity() == 16);

    // Out-of-range capacity / minutes / timestamp overflow refused
    set_req.slots = 0;
    CHECK(!pool.execute(set_req, rep).ok());
    set_req.slots = kMaxReserveCapacity + 1;
    CHECK(!pool.execute(set_req, rep).ok());

    clk.now = std::numeric_limits<std::int64_t>::max() - 10;
    ReserveRequest acq;
    acq.action = "acquire";
    acq.owner = "emma";
    acq.has_minutes = true;
    acq.minutes = 5;
    CHECK(!pool.execute(acq, rep).ok());

    clk.now = 1000;
    acq.minutes = 0;
    CHECK(!pool.execute(acq, rep).ok());
    acq.minutes = 121;
    CHECK(!pool.execute(acq, rep).ok());
    acq.minutes = 15;
    CHECK(pool.execute(acq, rep).ok());
    CHECK(rep.state == "held" && rep.has_lease && rep.available == 15);
}

void test_until_spec_ledger_and_file_audit() {
    std::int64_t out = 0;
    const std::int64_t imax = std::numeric_limits<std::int64_t>::max();

    // Relative spec edges & overflow
    CHECK(parse_until_spec("", 1000, out).ok() && out == 0);
    CHECK(!parse_until_spec("+0m", 1000, out).ok());
    CHECK(!parse_until_spec("+-5m", 1000, out).ok());
    CHECK(!parse_until_spec("+1000001m", 1000, out).ok());
    CHECK(!parse_until_spec("+5s", 1000, out).ok());
    CHECK(!parse_until_spec("+10h", imax - 100, out).ok());
    CHECK(parse_until_spec("+10m", 1000, out).ok() && out == 1600);

    // Calendar edges (leap year vs non-leap year, pre-1970, out-of-range month/hour)
    CHECK(parse_until_spec("2024-02-29T23:59:59Z", 0, out).ok() && out > 0);
    CHECK(!parse_until_spec("2025-02-29T00:00:00Z", 0, out).ok());
    CHECK(!parse_until_spec("1969-12-31T23:59:59Z", 0, out).ok());
    CHECK(!parse_until_spec("2026-13-01T00:00:00Z", 0, out).ok());
    CHECK(!parse_until_spec("2026-01-01T24:00:00Z", 0, out).ok());

    // FileAuditSink in unique mkdtemp RAII dir + OwnedLedger newline/NUL rejection
    TempDir td;
    CHECK(!td.path.empty());
    FixedClock clk;
    FileAuditSink sink((td.path / "audit.log").string());
    AuditLog audit(clk, &sink);
    CHECK(audit.record(AuditKind::reserve_set, "emma", "pool", "ok", "line1\nline2").ok());

    OwnedLedger ledger(clk, audit);
    OwnedEntry oe;
    CHECK(!ledger.declare("emma", "bad\nline", "", "", oe).ok());
    CHECK(!ledger.declare("emma", std::string("bad\0nul", 7), "", "", oe).ok());
    CHECK(ledger.declare("emma", "clean ownership", "+15m", "", oe).ok());
    CHECK(ledger.release("emma", oe.id).ok());
}

}  // namespace

int main() {
    test_timers_overflow_and_edges();
    test_reserve_overflow_rollback_and_edges();
    test_until_spec_ledger_and_file_audit();
    if (g_failed != 0) {
        std::fprintf(stderr, "app_jobs_adversarial_test: %d/%d FAILED\n", g_failed, g_checks);
        return 1;
    }
    std::printf("app_jobs_adversarial_test: %d/%d passed\n", g_checks, g_checks);
    return 0;
}
