// The accounts out of credits, kept across a server's start (src/server/credits_book.h; Studio, 2026-12-03): the
// book's text both ways, an entry whose reset time has come dropped, a line that does not read skipped, and the file
// written whole and read back. The file is in the test's working directory; no clock (the time now is an argument).

#include <cstdio>
#include <fstream>
#include <string>

#include "server/credits_book.h"

namespace {

using nexus::server::CreditsBook;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

constexpr std::uint64_t kNow = 1796090000;

void text() {
    CreditsBook book;
    CHECK(book.out("antigravity-main", 1796450687));   // emma's: "Resets in 116h20m48s" from 09:43:59 UTC
    CHECK(!book.out("antigravity-main", 1796450687));  // the same again changes nothing
    CHECK(book.out("muse-main", kNow + 60));
    CHECK(book.text() == "antigravity-main\t1796450687\nmuse-main\t1796090060\n");
    CHECK(book.until("antigravity-main", kNow) == 1796450687 && book.until("grok-main", kNow) == 0);
    // Read back as written, as of a later time: an entry whose reset time has come is dropped.
    const CreditsBook later = CreditsBook::parse(book.text(), kNow + 60);
    CHECK(later.entries().size() == 1 && later.until("antigravity-main", kNow + 60) == 1796450687);
    // A newer reset time replaces the old; back takes the account out.
    CHECK(book.out("muse-main", kNow + 120) && book.until("muse-main", kNow) == kNow + 120);
    CHECK(book.back("muse-main") && !book.back("muse-main") && book.until("muse-main", kNow) == 0);
    // No reset time, past the bound, or a name that is not one: nothing kept.
    CHECK(!book.out("grok-main", 0) && !book.out("grok-main", (std::uint64_t{1} << 53) + 1));
    CHECK(!book.out("bad\tname", kNow + 1) && !book.out("", kNow + 1));
    // Expire drops what has come by then.
    CHECK(!book.expire(kNow) && book.expire(1796450687) && book.entries().empty());
}

void parsing() {
    const CreditsBook book = CreditsBook::parse("a\t1796090001\n\nno tab\nb\tx12\nc\t\nd\t1796089999\n"
                                                "e\t99999999999999999\nf\t1796090002", kNow);
    CHECK(book.text() == "a\t1796090001\nf\t1796090002\n");
}

void file() {
    const std::string path = "credits_book_test.credits";
    std::remove(path.c_str());
    CHECK(nexus::server::loadCreditsBook(path, kNow).entries().empty());   // not there: empty
    CreditsBook book;
    book.out("antigravity-main", 1796450687);
    CHECK(nexus::server::saveCreditsBook(path, book));
    CHECK(nexus::server::loadCreditsBook(path, kNow).text() == book.text());
    std::ifstream leftover(path + ".new");
    CHECK(!leftover);   // the file beside it was renamed over it
    // A directory that is not there: not written, and said false.
    CHECK(!nexus::server::saveCreditsBook("credits_book_test.missing/credits", book));
    std::remove(path.c_str());
}

} // namespace

int main() {
    text();
    parsing();
    file();
    if (failures != 0) {
        std::fprintf(stderr, "credits_book_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("credits_book_test: ok\n");
    return 0;
}
