// What the person asked of the dashboard's page (v1.0.80: src/view.h Board home and reload), as counts: the page's
// element (app/window_prax/elements/html_page.h) carries out each one more. Counts and not commands, so that what draws
// the page needs no call of its own from the shell, and an ask made before the page is there is not lost.
#pragma once

#include <cstdint>

namespace nexus::app::window {

struct DashboardPageAsks {
    std::uint64_t home = 0;     // back to the dashboard's own address, if the page left it
    std::uint64_t reload = 0;   // its document and all it loads, fetched again
};

}  // namespace nexus::app::window
