// Locale and timezone event dispatch for PraxBoard (src/board_events.h) and wiring parity across the desktop, iOS,
// and Android client mains (src/main.cpp, src/main_ios.cpp, src/main_android.cpp). Pure unit test: no window, no GPU,
// no real time, no network.

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

#include "board_events.h"

namespace {

int failures = 0;

void check(bool ok, const std::string& what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what.c_str());
        ++failures;
    }
}

#define CHECK(x) check((x), #x, __LINE__)

struct BoardSpy {
    int languagesRefreshes = 0;
    int timeZoneRefreshes = 0;
    void refreshLanguages() { ++languagesRefreshes; }
    void refreshTimeZone() { ++timeZoneRefreshes; }
};

enum class FakeEventKind { Timer, LocaleChanged, TimeZoneChanged };

std::string readCodeLines(const std::string& path) {
    std::ifstream in(std::string(NEXUS_SRC_ROOT) + "/" + path);
    std::ostringstream out;
    std::string line;
    while (std::getline(in, line)) {
        const auto first = line.find_first_not_of(" \t");
        if (first == std::string::npos || line.compare(first, 2, "//") == 0) continue;
        out << line << '\n';
    }
    return out.str();
}

void dispatchCallsBoardRefreshHooks() {
    BoardSpy spy;
    CHECK(nexus::dispatchBoardLocaleOrTimeZoneEvent(
        FakeEventKind::LocaleChanged, FakeEventKind::LocaleChanged, FakeEventKind::TimeZoneChanged, &spy));
    CHECK(spy.languagesRefreshes == 1 && spy.timeZoneRefreshes == 0);

    CHECK(nexus::dispatchBoardLocaleOrTimeZoneEvent(
        FakeEventKind::TimeZoneChanged, FakeEventKind::LocaleChanged, FakeEventKind::TimeZoneChanged, &spy));
    CHECK(spy.languagesRefreshes == 1 && spy.timeZoneRefreshes == 1);

    CHECK(!nexus::dispatchBoardLocaleOrTimeZoneEvent(
        FakeEventKind::Timer, FakeEventKind::LocaleChanged, FakeEventKind::TimeZoneChanged, &spy));
    CHECK(spy.languagesRefreshes == 1 && spy.timeZoneRefreshes == 1);

    BoardSpy* nullBoard = nullptr;
    CHECK(nexus::dispatchBoardLocaleOrTimeZoneEvent(
        FakeEventKind::LocaleChanged, FakeEventKind::LocaleChanged, FakeEventKind::TimeZoneChanged, nullBoard));
    CHECK(nexus::dispatchBoardLocaleOrTimeZoneEvent(
        FakeEventKind::TimeZoneChanged, FakeEventKind::LocaleChanged, FakeEventKind::TimeZoneChanged, nullBoard));
}

void prAppEventDispatchMatchesPraxPin() {
    BoardSpy spy;
    PrAppEvent timer{};
    timer.kind = PrAppEventKind_Timer;
    CHECK(!nexus::handleBoardLocaleOrTimeZoneEvent(timer, &spy));
    CHECK(spy.languagesRefreshes == 0 && spy.timeZoneRefreshes == 0);

#if defined(NEXUS_PRAX_UPSTREAM) && NEXUS_PRAX_UPSTREAM
    PrAppEvent locale{};
    locale.kind = PrAppEventKind_LocaleChanged;
    CHECK(nexus::handleBoardLocaleOrTimeZoneEvent(locale, &spy));
    CHECK(spy.languagesRefreshes == 1 && spy.timeZoneRefreshes == 0);

    PrAppEvent tz{};
    tz.kind = PrAppEventKind_TimeZoneChanged;
    CHECK(nexus::handleBoardLocaleOrTimeZoneEvent(tz, &spy));
    CHECK(spy.languagesRefreshes == 1 && spy.timeZoneRefreshes == 1);

    BoardSpy* nullBoard = nullptr;
    CHECK(nexus::handleBoardLocaleOrTimeZoneEvent(locale, nullBoard));
    CHECK(nexus::handleBoardLocaleOrTimeZoneEvent(tz, nullBoard));
#else
    BoardSpy* nullBoard = nullptr;
    CHECK(!nexus::handleBoardLocaleOrTimeZoneEvent(timer, nullBoard));
#endif
}

void allClientMainsWireLocaleAndTimeZoneHooks() {
    const std::string boardH = readCodeLines("src/board.h");
    CHECK(boardH.find("void refreshLanguages();") != std::string::npos);
    CHECK(boardH.find("void refreshTimeZone();") != std::string::npos);

    const std::string boardEventsH = readCodeLines("src/board_events.h");
    CHECK(boardEventsH.find("PrAppEventKind_LocaleChanged") != std::string::npos);
    CHECK(boardEventsH.find("PrAppEventKind_TimeZoneChanged") != std::string::npos);

    for (const char* mainFile : {"src/main.cpp", "src/main_ios.cpp", "src/main_android.cpp"}) {
        const std::string code = readCodeLines(mainFile);
        check(code.find("#include \"board_events.h\"") != std::string::npos,
              std::string(mainFile) + " does not include board_events.h", __LINE__);
        check(code.find("handleBoardLocaleOrTimeZoneEvent(*e, a.board.get())") != std::string::npos,
              std::string(mainFile) + " does not wire handleBoardLocaleOrTimeZoneEvent(*e, a.board.get())", __LINE__);
    }
}

}  // namespace

int main() {
    dispatchCallsBoardRefreshHooks();
    prAppEventDispatchMatchesPraxPin();
    allClientMainsWireLocaleAndTimeZoneHooks();
    if (failures != 0) return 1;
    std::puts("board locale events: ok");
    return 0;
}
