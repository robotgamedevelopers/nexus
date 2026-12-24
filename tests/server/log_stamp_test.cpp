// Unit tests of the time at the start of every line of server.log (src/server/log_stamp.h): the stamp's one format for
// given times, the stamper's one stamp per line however the bytes arrive, and whole lines per write. Time is an
// argument; no files, no processes. The separate inherited group uses one pipe to model a swap.

#include "server/log_stamp.h"
#include "server/swap.h"

#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <string>
#include <vector>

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

// The writer sees each complete line together even when the stream gives fragments or batches.
void whole() {
    {
        std::vector<std::string> calls;
        const auto append = [&](std::string_view line) {
            calls.emplace_back(line);
            return true;
        };
        CHECK(appendLines("one\n\ntwo\ntail", append));
        CHECK((calls == std::vector<std::string>{"one\n", "\n", "two\n", "tail"}));
        unsigned count = 0;
        CHECK(!appendLines("one\ntwo\n", [&](std::string_view) { ++count; return false; }));
        CHECK(count == 1);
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
        CHECK(w.take("done\nno end") == "done\n");
        CHECK(w.rest() == "no end");
        CHECK(w.rest().empty());
        // A failed exec leaves the stream in service, with the drained tail already written.
        CHECK(w.take(" again\n") == " again\n");
    }
    {
        // A line past kMaxHeld goes out as it is, not held without bound.
        WholeLines w;
        const std::string big(WholeLines::kMaxHeld, 'x');
        CHECK(w.take(big) == big);
        CHECK(w.rest().empty());
    }
}

// A separate invocation. A swap leaves descriptor 2 on the pipe that the driver still writes.
// Split stdio halfway through a hash, with the driver's direct write exactly between the pieces.
// The relay must receive two intact lines, both still unstamped.
int inherited() {
    int ends[2];
    if (::pipe(ends) != 0 || ::dup2(ends[1], STDERR_FILENO) < 0) return 1;
    ::close(ends[1]);
    useInheritedRelay();
    const std::string retired = "nexus-server: session 7: driver 42 retired at idle: it runs build " +
        std::string(64, 'a') + ", the server " + std::string(64, 'b') + "\n";
    const std::string driver = "fake driver read: hello\n";
    const auto cut = retired.size() - 33;
    if (std::fwrite(retired.data(), 1, cut, stderr) != cut || std::fflush(stderr) != 0) return 1;
    if (::write(STDERR_FILENO, driver.data(), driver.size()) != static_cast<ssize_t>(driver.size())) return 1;
    if (std::fputs(retired.c_str() + cut, stderr) < 0 || std::fflush(stderr) != 0) return 1;
    // An empty executable path makes execve fail. Observe the actual swap and rollback boundary
    // before atexit, with a driver line immediately following each partial server line.
    // A separate buffered stream must also reach the pipe before exec.
    std::FILE* buffered = ::fdopen(::dup(STDERR_FILENO), "w");
    if (buffered == nullptr || std::setvbuf(buffered, nullptr, _IOFBF, BUFSIZ) != 0) return 1;
    std::string expected = driver + retired;
    for (bool back : {false, true}) {
        const std::string tail = back ? "partial rollback" : "partial swap";
        if (std::fputs("buffered\n", buffered) < 0 || std::fputs(tail.c_str(), stderr) < 0) return 1;
        std::string why;
        nexus::server::execSwap(nexus::server::swapArgv("", "dir", 42, back), &why);
        if (why.empty()) return 1;
        if (::write(STDERR_FILENO, driver.data(), driver.size()) != static_cast<ssize_t>(driver.size())) return 1;
        expected += "buffered\n" + tail + "\n" + driver;
    }
    if (std::fclose(buffered) != 0) return 1;
    ::close(STDERR_FILENO);
    std::string observed;
    char bytes[512];
    for (;;) {
        const ssize_t n = ::read(ends[0], bytes, sizeof bytes);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return 1;
        if (n == 0) break;
        observed.append(bytes, static_cast<std::size_t>(n));
    }
    ::close(ends[0]);
    if (observed == expected) return 0;
    std::printf("expected:\n%sgot:\n%s", expected.c_str(), observed.c_str());
    return 1;
}

} // namespace

int main(int argc, char** argv) {
    const std::string group = argc > 1 ? argv[1] : "";
    if (group == "inherited") return inherited();
    if (group.empty() || group == "format") format();
    if (group.empty() || group == "lines") lines();
    if (group.empty() || group == "whole") whole();
    std::printf("log_stamp_test %s: %s\n", group.c_str(), failures == 0 ? "ok" : "FAILED");
    return failures == 0 ? 0 : 1;
}
