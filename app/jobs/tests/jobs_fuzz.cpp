// LibFuzzer + standalone smoke target for Engine Layer A6 (app/jobs/).
// Fuzzes parse_until_spec, next_timer_due, TimerWheel::post, ReservePool::execute/check_slot,
// OwnedLedger::declare, and LogRing::append.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

#include "jobs/jobs.h"

using namespace nexus::app::jobs;

namespace {

std::int64_t read_i64(const std::uint8_t* p, std::size_t n) {
    std::uint64_t u = 0;
    for (std::size_t i = 0; i < 8 && i < n; ++i) {
        u |= static_cast<std::uint64_t>(p[i]) << (i * 8);
    }
    return static_cast<std::int64_t>(u);
}

void fuzz_one(const std::uint8_t* data, std::size_t size) {
    if (size > 4096) return;
    const std::int64_t ts1 = read_i64(data, size);
    const std::int64_t ts2 = size >= 8 ? read_i64(data + 8, size - 8) : 1700000000;
    const std::int64_t per = size >= 16 ? read_i64(data + 16, size - 16) : 300;
    const std::string text(reinterpret_cast<const char*>(data), size);

    std::int64_t out_until = 0;
    (void)parse_until_spec(text, ts1, out_until);
    (void)next_timer_due(ts1, per, ts2);

    ManualClock clk(ts2 > 0 ? ts2 : 1700000000);
    AuditLog audit(clk);

    TimerWheel tw(clk, audit);
    (void)tw.load();
    TimerSpec tspec;
    tspec.owner = "emma";
    tspec.key = text.substr(0, 32);
    tspec.message = text.empty() ? "m" : text;
    tspec.in_seconds = ts1;
    tspec.every_seconds = (size % 2 == 0) ? 0 : per;
    TimerEntry te;
    (void)tw.post(tspec, te);

    ReservePool pool(clk, audit);
    (void)pool.load();
    ReserveRequest rreq;
    static const char* const kActs[] = {"status", "acquire", "renew", "release", "set"};
    rreq.action = (size % 7 == 0) ? text : kActs[size % 5];
    rreq.owner = "emma";
    rreq.has_slots = (size % 2 == 0);
    rreq.slots = static_cast<int>(ts1 & 0xfff);
    rreq.has_minutes = (size % 3 == 0);
    rreq.minutes = static_cast<int>((ts2 & 0xff) - 10);
    rreq.lease = text.substr(0, 40);
    ReserveReply rrep;
    (void)pool.execute(rreq, rrep);
    int avail = 0;
    (void)pool.check_slot("emma", 1, false, avail);

    OwnedLedger ol(clk, audit);
    (void)ol.load();
    OwnedEntry oe;
    (void)ol.declare("emma", text, "+15m", text, oe);

    LogRing ring(256);
    ring.append(text);
    ring.append(text);
}

}  // namespace

#if defined(NEXUS_LIBFUZZER)
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    fuzz_one(data, size);
    return 0;
}
#else
#include "check.h"
int main() {
    static const char* const kSeeds[] = {
        "+15m",
        "+24h",
        "2026-12-06T20:00:00Z",
        "2024-02-29T23:59:59Z",
        "9999-99-99T99:99:99Z",
        "\xff\xff\xff\xff\xff\xff\xff\x7f\x01\x00\x00\x00\x00\x00\x00\x00\x2c\x01\x00\x00\x00\x00\x00\x00",
    };
    for (const char* s : kSeeds) {
        fuzz_one(reinterpret_cast<const std::uint8_t*>(s), std::strlen(s));
    }
    CHECK(true);
    return check::finish("app_jobs_fuzz_smoke");
}
#endif
