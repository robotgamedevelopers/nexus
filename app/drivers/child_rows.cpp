#include "child_rows.h"

#include <algorithm>

namespace nexus::app::drivers {

std::vector<ChildRow> child_rows(std::uint32_t count, const std::vector<std::string>& labels,
                                 const std::vector<std::string>& models, const std::vector<std::string>& efforts) {
    const std::size_t n = std::min<std::size_t>(count, kMaxChildRows);
    std::vector<ChildRow> rows(n);
    for (std::size_t i = 0; i < n; ++i) {
        if (i < labels.size()) rows[i].label = labels[i];
        if (i < models.size()) rows[i].model = models[i];
        if (i < efforts.size()) rows[i].effort = efforts[i];
    }
    return rows;
}

std::vector<ChildRow> child_rows(const SessionSnapshot& snap) {
    return child_rows(snap.child_count, snap.child_labels, snap.child_models, snap.child_efforts);
}

} // namespace nexus::app::drivers
