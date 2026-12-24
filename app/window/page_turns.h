// The turns a dashboard page's own thread takes at what the window's thread hands it (app/window_prax/page/page_view.h):
// what was handed over, counted; what the page's thread has taken up, and finished; and whether a script that runs now is
// to end, because the window needs the thread. Every call is made under the page's lock; `stop` alone is read without it,
// by the script engine as it runs. Its model is models/AppPageTurns.tla.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>

namespace nexus::app::window {

struct PageTurns {
    std::uint64_t posted = 0, taken = 0, done = 0;
    std::uint64_t navigated = 0;      // the turn that takes up the last navigation the window asked for
    std::uint64_t refresh = 0;        // the turn that prepares the page for its tab's choice; 0 for none
    bool ending = false;              // the window closes: the thread ends
    std::atomic<bool> stop{false};    // a script now running ends

    // Hands something over: the turn that takes it. A navigation ends a script that would keep it waiting; its flag is
    // set with the count, so that the thread cannot clear it before the turn that owes it something.
    std::uint64_t post(bool navigates = false) {
        ++posted;
        if (navigates) {
            navigated = posted;
            stop = true;
        }
        return posted;
    }
    bool waiting() const { return taken != posted; }
    // The page's thread takes up everything handed over so far: the turn to finish.
    std::uint64_t take() {
        taken = posted;
        stop = ending;
        return taken;
    }
    void finish(std::uint64_t turn) { done = turn; }
    void end() {
        ending = true;
        stop = true;
    }
    // Whether what the page last said of itself is of the page the window last asked for.
    bool current() const { return done >= navigated; }
};

}  // namespace nexus::app::window
