// The client profile chooses page presentation by stable dashboard ID (the tab name on old links). An absent entry is a plain web page.
#pragma once

#include <string>

namespace nexus {

struct DashboardStyle {
    std::string style;          // CSS, or @sprint for nova-sprint's bundled sheet and labels
    std::string script;         // JavaScript, or @sprint for its bundled prelude
    std::string fitSelector;    // one panel to stretch to the viewport, if any

    std::string origin{};      // optional exact serialized web origin, without a trailing slash

    bool operator==(const DashboardStyle&) const = default;
};

} // namespace nexus
