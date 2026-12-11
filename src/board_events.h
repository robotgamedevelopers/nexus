// App-thread locale and timezone event dispatch for PraxBoard, shared by the desktop (src/main.cpp), iOS
// (src/main_ios.cpp), and Android (src/main_android.cpp) client mains.

#pragma once

#include "pr/app.h"

namespace nexus {

// Dispatches locale and timezone change event kinds to the board on the app thread. Returns true when `kind` was a
// locale or timezone change event.
template <typename EventKind, typename Board>
inline bool dispatchBoardLocaleOrTimeZoneEvent(EventKind kind, EventKind localeChanged, EventKind timeZoneChanged,
                                               Board* board) {
    if (kind == localeChanged) {
        if (board != nullptr) board->refreshLanguages();
        return true;
    }
    if (kind == timeZoneChanged) {
        if (board != nullptr) board->refreshTimeZone();
        return true;
    }
    return false;
}

// Handles upstream Prax locale/timezone app events for `board`. On the fork pin (NEXUS_PRAX_IS_UPSTREAM == 0) those
// event kinds do not exist yet, so this is a no-op returning false.
template <typename Board>
inline bool handleBoardLocaleOrTimeZoneEvent(const PrAppEvent& e, Board* board) {
#if defined(NEXUS_PRAX_UPSTREAM) && NEXUS_PRAX_UPSTREAM
    return dispatchBoardLocaleOrTimeZoneEvent(
        e.kind, static_cast<PrAppEventKind>(PrAppEventKind_LocaleChanged),
        static_cast<PrAppEventKind>(PrAppEventKind_TimeZoneChanged), board);
#else
    (void)e;
    (void)board;
    return false;
#endif
}

}  // namespace nexus
