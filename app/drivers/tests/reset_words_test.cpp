// When a limit resets, from Claude's words (reset_words.h): v1.0.80's own cases (drivers/claude/test/unit/
// reset_text.test.ts), each read on a machine in the zone it names, which is the one Claude writes.
#include "reset_words.h"

#include <cstdio>
#include <cstdlib>
#include <ctime>

using namespace nexus::app::drivers;

namespace {

int g_checks = 0, g_failed = 0;

std::int64_t utc(int y, int mo, int d, int h, int mi = 0) {
    std::tm t{};
    t.tm_year = y - 1900;
    t.tm_mon = mo - 1;
    t.tm_mday = d;
    t.tm_hour = h;
    t.tm_min = mi;
#if defined(_WIN32)
    return static_cast<std::int64_t>(::_mkgmtime(&t));
#else
    return static_cast<std::int64_t>(::timegm(&t));
#endif
}

// 0: no time.
void reads(const char* said, std::int64_t now, const char* zone, std::int64_t want) {
#if !defined(_WIN32)
    ::setenv("TZ", zone, 1);
    ::tzset();
#endif
    const auto got = reset_from_words(said, static_cast<std::uint64_t>(now) * 1000, zone);
    ++g_checks;
    if (static_cast<std::int64_t>(got.value_or(0)) == want) return;
    ++g_failed;
    std::fprintf(stderr, "FAILED in %s: \"%s\": %lld, not %lld\n", zone, said, static_cast<long long>(got.value_or(0)),
                 static_cast<long long>(want));
}

}  // namespace

int main() {
    const char* ny = "America/New_York";
    const auto now = utc(2026, 12, 1, 15);
#if !defined(_WIN32)
    reads("You've hit your weekly limit \xc2\xb7 resets Dec 3 at 12am (America/New_York)", now, ny, utc(2026, 12, 3, 5));
    reads("resets Dec 5 at 4am (America/New_York)", now, ny, utc(2026, 12, 5, 9));
    reads("resets Dec 3, 4:30pm (Europe/London)", now, "Europe/London", utc(2026, 12, 3, 16, 30));
    reads("resets December 3 at 12pm (Asia/Tokyo)", now, "Asia/Tokyo", utc(2026, 12, 3, 3));
    reads("resets Dec 3 at 12am", now, ny, utc(2026, 12, 3, 5));
    // An hour alone is the next time the clock reads it.
    reads("5-hour limit reached \xe2\x88\x99 resets 3pm (America/New_York)", now, ny, utc(2026, 12, 1, 20));
    reads("resets 9am (America/New_York)", now, ny, utc(2026, 12, 2, 14));
    // New Year.
    reads("resets Jan 2 at 4am (America/New_York)", utc(2026, 12, 30, 12), ny, utc(2027, 1, 2, 9));
    reads("resets Dec 31 at 11pm (America/New_York)", utc(2027, 1, 1, 3), ny, utc(2027, 1, 1, 4));
    // The clocks change on 1 November and 8 March 2026.
    reads("resets Oct 31 at 12am (America/New_York)", utc(2026, 10, 30, 12), ny, utc(2026, 10, 31, 4));
    reads("resets Nov 2 at 12am (America/New_York)", utc(2026, 10, 30, 12), ny, utc(2026, 11, 2, 5));
    reads("resets 5pm (America/New_York)", utc(2026, 11, 1, 3), ny, utc(2026, 11, 1, 22));
    reads("resets Mar 8 at 3am (America/New_York)", utc(2026, 3, 7, 0), ny, utc(2026, 3, 8, 7));
    // Another machine's zone is not read: this one's clock says nothing of it.
    reads("resets Dec 3 at 12am (Asia/Tokyo)", now, ny, 0);
#endif
    reads("resets Sept 3 at 1am", utc(2026, 8, 30, 0), "UTC", utc(2026, 9, 3, 1));
    reads("resets Dec 3 at 12am", now, "UTC", utc(2026, 12, 3, 0));
    reads("resets Dec 31 at 11pm (UTC)", utc(2027, 1, 1, 2), ny, utc(2026, 12, 31, 23));
    reads("resets 1am (UTC)", utc(2026, 12, 31, 23), ny, utc(2027, 1, 1, 1));
    // Refused again just after the time it named: a minute from now, not tomorrow, and past ten minutes tomorrow.
    reads("resets 11am (UTC)", utc(2026, 12, 1, 11) + 4, ny, utc(2026, 12, 1, 11, 1) + 4);
    reads("resets 11am (UTC)", utc(2026, 12, 1, 11, 9), ny, utc(2026, 12, 1, 11, 10));
    reads("resets 11am (UTC)", utc(2026, 12, 1, 11, 10), ny, utc(2026, 12, 2, 11));
    reads("resets 11:59pm (UTC)", utc(2026, 12, 2, 0, 2), ny, utc(2026, 12, 2, 0, 3));
    reads("resets Dec 1 at 11am (UTC)", utc(2026, 12, 1, 11) + 4, ny, utc(2026, 12, 1, 11, 1) + 4);
    for (const char* said : {"You've hit your weekly limit", "resets soon", "resets Foo 3 at 12am", "resets Dec 3 at 13am",
                             "resets Dec 3 at 0am", "resets Dec 3 at 12:61am", "resets Dec 32 at 12am", "resets Feb 30 at 12am",
                             "resets Dec 3 at 12am (Mars/Olympus_Mons)", "resets Jun 3 at 12am", "resets Nov 20 at 12am",
                             "resets", "resets ", "resets 5", "resets 5p", "resets Dec", "resets Dec 3 at", "resets in 2h", "presets 5pm"}) {
        reads(said, now, ny, 0);
    }
    if (g_failed != 0) return 1;
    std::printf("reset_words_test: %d checks passed\n", g_checks);
    return 0;
}
