// Unit tests of the time at the start of every line of server.log (src/server/log_stamp.h): the stamp's one format for
// given times, the stamper's one stamp per line however the bytes arrive, and whole lines per write. Time is an
// argument; no files, no processes. The process wiring (stderr, the relay) is server_log_functional's.

#include "server/log_stamp.h"

#include <cstdio>
#include <string>

namespace {

using namespace nexus::server::logstamp;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

void format() {
    CHECK(stamp(0) == "1970-01-01T00:00:00.000Z ");
    CHECK(stamp(1) == "1970-01-01T00:00:00.001Z ");
    CHECK(stamp(86399999) == "1970-01-01T23:59:59.999Z ");
    // 2026-12-01T01:00:55.123Z
    CHECK(stamp(1796086855123) == "2026-12-01T01:00:55.123Z ");
    // A leap day, and the day after it.
    CHECK(stamp(951782400000) == "2000-02-29T00:00:00.000Z ");
    CHECK(stamp(951868800000) == "2000-03-01T00:00:00.000Z ");
    CHECK(stamp(1709164800000) == "2024-02-29T00:00:00.000Z ");
    CHECK(stamp(4107542400000) == "2100-03-01T00:00:00.000Z ");   // 2100 is no leap year
    // Out of range: clamped, never wider.
    CHECK(stamp(-5) == "1970-01-01T00:00:00.000Z ");
    CHECK(stamp(253402300799999) == "9999-12-31T23:59:59.999Z ");
    CHECK(stamp(9000000000000000) == "9999-12-31T23:59:59.999Z ");
    for (const long long ms : {0LL, 1796086855123LL, 253402300799999LL}) {
        CHECK(stamp(ms).size() == kStampSize);
        CHECK(isStamped(stamp(ms) + "text"));
    }
    CHECK(!isStamped("nexus-server: serving on /x"));
    CHECK(!isStamped("2026-12-01 01:00:55.123Z x"));
    CHECK(!isStamped("2026-12-01T01:00:55.123Z"));   // no space after
}

void lines() {
    const std::string a = stamp(1000);
    const std::string b = stamp(2000);
    const std::string c = stamp(3000);
    {
        LineStamper s;
        CHECK(s.atLineStart());
        CHECK(s.feed("one\ntwo\n", 1000) == a + "one\n" + a + "two\n");
        CHECK(s.atLineStart());
        CHECK(s.feed("", 2000).empty());
    }
    {
        // A line in pieces: one stamp, the time its first piece came.
        LineStamper s;
        CHECK(s.feed("par", 1000) == a + "par");
        CHECK(!s.atLineStart());
        CHECK(s.feed("tial\nnext", 2000) == "tial\n" + b + "next");
        CHECK(s.feed("\n", 3000) == "\n");
        CHECK(s.feed("x\n", 3000) == c + "x\n");
    }
    {
        // An empty line is a line, and gets its stamp.
        LineStamper s;
        CHECK(s.feed("\n\n", 1000) == a + "\n" + a + "\n");
    }
}

// Each write is whole lines: a line's start is held until its end comes, so the other writer of server.log (the
// relay, or the server) never puts its line in the middle of one.
void whole() {
    // One shared allowance, including stamps. Report only the input bytes dropped.
    {
        RelayBudget budget;
        const auto full = std::string(RelayBudget::kBytes - kStampSize - 1, 'x') + "\n";
        CHECK(budget.take(full, 100) == stamp(100) + full);
        CHECK(budget.take("extra\n", 101).empty());
        CHECK(budget.take("extra again\n", 60099).empty());
        CHECK(budget.waitMs(60099) == 1);
        CHECK(budget.waitMs(60100) == 0);
        CHECK(budget.take({}, 60100) == stamp(60100) +
            "nexus-server: driver and helper log limit reached, dropped 2 lines, 18 input bytes\n");
        CHECK(budget.waitMs(60100) == -1);
        CHECK(budget.take("after\n", 60101) == stamp(60101) + "after\n");
        CHECK(budget.take(full, 60102).empty());
        CHECK(budget.waitMs(0) == 0);
        CHECK(budget.take("after clock reset\n", 0) == stamp(0) +
            "nexus-server: driver and helper log limit reached, dropped 1 line, 1048551 input bytes\n" +
            stamp(0) + "after clock reset\n");
        CHECK(budget.take({}, 1, true).empty());
    }
    {
        RelayBudget budget;
        CHECK(budget.take("good\npartial", 10) == stamp(10) + "good\n");
        CHECK(budget.take(std::string(RelayBudget::kBytes, 'x'), 11).empty());
        CHECK(budget.take("\ny", 12).empty());
        CHECK(budget.take({}, 13, true) == stamp(13) +
            "nexus-server: driver and helper log limit reached, dropped 2 lines, 1048585 input bytes\n");
        CHECK(budget.take({}, 14, true).empty());
    }
    {
        RelayBudget budget;
        CHECK(budget.take(std::string(RelayBudget::kBytes, 'x'), 10).empty());
        CHECK(budget.take("tail\nok\n", 60010) == stamp(60010) +
            "nexus-server: driver and helper log limit reached, dropped 1 line, 1048576 input bytes\n" +
            stamp(60010) + "ok\n");
        CHECK(budget.take("partial", 60011).empty());
        CHECK(budget.take({}, 60012, true) == stamp(60011) + "partial\n" + stamp(60012) +
            "nexus-server: driver and helper log limit reached, dropped 0 lines, 5 input bytes\n");
    }
    {
        WholeLines w;
        CHECK(w.take("2026 nexus-server: process 4462").empty());
        CHECK(w.take("8; done\n") == "2026 nexus-server: process 44628; done\n");
        CHECK(w.rest().empty());
    }
    {
        WholeLines w;
        CHECK(w.take("one\ntwo\nthr") == "one\ntwo\n");
        CHECK(w.take("ee\n") == "three\n");
        CHECK(w.take("").empty());
    }
    {
        // What is held when the writing ends is given whole by rest.
        WholeLines w;
        CHECK(w.take("no end").empty());
        CHECK(w.rest() == "no end");
        CHECK(w.rest().empty());
    }
    {
        // A line past kMaxHeld goes out as it is, not held without bound.
        WholeLines w;
        const std::string big(WholeLines::kMaxHeld, 'x');
        CHECK(w.take(big) == big);
        CHECK(w.rest().empty());
    }
}

} // namespace

int main(int argc, char** argv) {
    const std::string group = argc > 1 ? argv[1] : "";
    if (group.empty() || group == "format") format();
    if (group.empty() || group == "lines") lines();
    if (group.empty() || group == "whole") whole();
    std::printf("log_stamp_test %s: %s\n", group.c_str(), failures == 0 ? "ok" : "FAILED");
    return failures == 0 ? 0 : 1;
}
