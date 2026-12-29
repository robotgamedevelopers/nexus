#pragma once

// Each running child agent of a session, as the broker's `who` and /agents read it (swap row 2.11): what it works on
// (the label its harness gave it), the model it runs and its effort, "" for any the harness did not say.
//
// v1.0.80 Hub::setChildren (src/sync/hub.cpp:5435-5455): the count as the driver said it, at most 1024 rows; each
// row's label, model and effort by its place in the driver's child-agents lists, "" past a list's end. A count of 0
// is no rows. The rows are the driver's, in memory, as v1's were: a restart's driver says them again.

#include "sessions.h"

#include <cstdint>
#include <string>
#include <vector>

namespace nexus::app::drivers {

struct ChildRow {
    std::string label;
    std::string model;
    std::string effort;
    bool operator==(const ChildRow& o) const { return label == o.label && model == o.model && effort == o.effort; }
};

// The one limit on children (protocol.h kMaxChildLabels): no more rows than that.
inline constexpr std::size_t kMaxChildRows = proto::kMaxChildLabels;

std::vector<ChildRow> child_rows(std::uint32_t count, const std::vector<std::string>& labels,
                                 const std::vector<std::string>& models, const std::vector<std::string>& efforts);

// A session's children as its driver last said them (SessionSnapshot child_count, child_labels, child_models,
// child_efforts).
std::vector<ChildRow> child_rows(const SessionSnapshot& snap);

} // namespace nexus::app::drivers
