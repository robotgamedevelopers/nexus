// Unit tests of the wire version (src/sync/formats.h, t-wire-version, models/Hello.tla): the Hello each end of this
// build states, each end's decision on the other's, which end a refusal says to update, the line a window reads a
// server's refusal from, and the build versions of schema both log. Logic only: nothing runs, no time, no socket.
// Each test names the plant that turns it red.

#include <cstdint>
#include <cstdio>
#include <string>

#include "sync/formats.h"

namespace {

using namespace nexus::sync;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)
// The wire version (t-wire-version, models/Hello.tla): a window of this build names the format it speaks and the oldest
// server that carries out what it sends (kOldestServer), and schema's build version of the tables; a server of 5,
// which reads the action kinds added within 5 as unknown and drops them, is refused by the window and by such a server
// itself (its refusalOfWindow, unchanged since Hello), in the one line that says to update nexus-server. Plant:
// kOldestServer = 1 (a server of 5 linked, its drops silent), or sideToUpdate naming the window.
void wire_version_floors() {
    CHECK(kWindowHello.proto == kStateFormat && kWindowHello.minPeer == kActsFormat && kActsFormat == 6);
    CHECK(kWindowHello.schema == kSchemaBuild && kHello.schema == kSchemaBuild && kHello.minPeer == kMinPeer);
    CHECK(kMinPeer == kActsFormat);
    const Hello format5Server{5, 1, 0};
    const std::string fromWindow = refusalOfServer(format5Server, kWindowHello);
    const std::string fromServer = refusalOfWindow(kWindowHello, format5Server);
    CHECK(fromWindow.find("nexus-server is too old for this window") == 0 && fromWindow == fromServer);
    CHECK(fromWindow.find("update nexus-server") != std::string::npos && fromWindow.find('\n') == std::string::npos);
    CHECK(sideToUpdate(kWindowHello, format5Server) == UpdateSide::Server);
    // Every older server is refused alike; this build's is served.
    for (std::uint32_t s = 1; s < kActsFormat; ++s) {
        CHECK(!refusalOfServer(Hello{s, 1, 0}, kWindowHello).empty());
        CHECK(sideToUpdate(kWindowHello, Hello{s, 1, 0}) == UpdateSide::Server);
    }
    CHECK(refusalOfServer(kHello, kWindowHello).empty() && refusalOfWindow(kWindowHello, kHello).empty());
    CHECK(sideToUpdate(kWindowHello, kHello) == UpdateSide::None);
    // A server of 6 from before Hello.schema (every one carries out every kind, TakeQueue the last) is served at 6 and
    // logs no schema difference; a window of 6 from before it (min_peer 1) links to this build's server alike.
    const Hello format6Server{6, 1, 0};
    CHECK(refusalOfServer(format6Server, kWindowHello).empty() && refusalOfWindow(kWindowHello, format6Server).empty());
    CHECK(linkFormat(kWindowHello.proto, format6Server.proto) == 6);
    CHECK(schemaDifference(kWindowHello, format6Server).empty());
    const Hello format6Window{6, 1, 0};
    CHECK(refusalOfWindow(format6Window, kHello).empty() && refusalOfServer(kHello, format6Window).empty());
    // Windows of 6 on this build's server: served, at 6 (the neighbouring version a swap leaves linked).
    for (std::uint32_t w = kMinPeer; w < kStateFormat; ++w) {
        const Hello window{w, 1, 0};
        CHECK(refusalOfWindow(window, kHello).empty() && refusalOfServer(kHello, window).empty());
        CHECK(linkFormat(w, kHello.proto) == w);
    }
    // A server whose floor is above this window: the window is the one to update.
    const Hello strict{kStateFormat + 1, kStateFormat + 1, 0};
    CHECK(sideToUpdate(kWindowHello, strict) == UpdateSide::Window);
    CHECK(refusalOfWindow(kWindowHello, strict).find("This window is too old for nexus-server") == 0);
}

// A window below the server's floor (kMinPeer, 6; formats 1 to 5 are gone, 2026-12-01) is refused by this build's
// server in one plain line that names the window as the end to update, whether it stated a Hello (4 and 5) or only a
// format (1 to 3, statedFormat) or nothing at all (a window from before formats). Plant: kMinPeer = 1 (every old
// window served, through codecs this build no longer has).
void wire_version_old_window_refused() {
    CHECK(kMinPeer == 6 && kHello.minPeer == 6);
    const std::string expected = "This window is too old for nexus-server (it reads state format 5, and the server "
        "sends 6 or later): update nexus.";
    CHECK(refusalOfWindow(Hello{5, 1, 0}) == expected);
    CHECK(refusalOfWindow(Hello{5, 1, 0}) == windowRefusal(5));
    for (std::uint32_t w = 1; w < kMinPeer; ++w) {
        const Hello withHello{w, 1, 0x1122334455667788ull};
        for (const Hello& window : {withHello, statedFormat(w)}) {
            const std::string line = refusalOfWindow(window);
            CHECK(line.find("This window is too old for nexus-server") == 0 && line.find('\n') == std::string::npos);
            CHECK(line.find("update nexus.") != std::string::npos);
            CHECK(sideToUpdate(window, kHello) == UpdateSide::Window);
            CHECK(schemaDifference(window, kHello).empty());     // refused, never called compatible
            CHECK(refusalIn("nexus-server: " + line) == line);   // the line the window shows, read back whole
        }
    }
    CHECK(!refusalOfWindow(statedFormat(0)).empty());          // a window that stated no format reads format 1
    CHECK(refusalOfWindow(Hello{kMinPeer, 1, 0}).empty());
}

// Two ends of formats that link and different schema build versions: compatible, and the line both log names both;
// the same build version, or an end that stated none, logs nothing. A refusal is never called compatible. Plant:
// schemaDifference returning a line for equal versions.
void wire_version_schema_difference() {
    const Hello mine = kWindowHello;
    Hello other = kHello;
    CHECK(schemaDifference(mine, other).empty());
    other.schema = 0x1122334455667788ull;
    const std::string line = schemaDifference(mine, other);
    CHECK(line.find("0x1122334455667788") != std::string::npos && line.find("compatible") != std::string::npos);
    CHECK(line.find('\n') == std::string::npos);
    other.schema = 0;
    CHECK(schemaDifference(mine, other).empty());
    CHECK(schemaDifference(mine, Hello{5, 1, 0x1122334455667788ull}).empty());   // refused, not compatible
    // The Hello as text carries the build version and Nexus version both ways; pre-1.0.27 Hellos keep version empty.
    CHECK(!kWindowHello.version.empty() && kWindowHello.version == kHello.version);
    Hello read;
    std::string why;
    CHECK(readHello(helloText(kWindowHello), &read, &why) && read == kWindowHello);
    const Hello withoutVersion{kStateFormat, kMinPeer, kSchemaBuild};
    CHECK(withoutVersion.version.empty());
    CHECK(readHello(helloText(withoutVersion), &read, &why) && read == withoutVersion);
}

// The refusal in a failed bootstrap's line: nexus-server new's "nexus-server: <ERROR text>" after the command that
// ran it, as link/bootstrap.cpp says it. Plant: refusalIn matching only the window's own sentence.
void wire_version_refusal_in_a_bootstrap_line() {
    const std::string sentence = serverRefusal(5, kActsFormat);
    const std::string line = "`ssh studio nexus-server new` exited 1 without a CONNECT line: nexus-server: " + sentence;
    CHECK(refusalIn(line) == sentence);
    const std::string old = windowRefusal(1, 2);
    CHECK(refusalIn("x: nexus-server: " + old) == old);
    CHECK(refusalIn("`ssh studio nexus-server new` exited 255 without a CONNECT line: Connection refused").empty());
}
} // namespace

int main() {
    wire_version_floors();
    wire_version_old_window_refused();
    wire_version_schema_difference();
    wire_version_refusal_in_a_bootstrap_line();
    if (failures) {
        std::fprintf(stderr, "formats tests: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("formats tests: all passed\n");
    return 0;
}
