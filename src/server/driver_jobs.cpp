// Driver jobs (server/driver_jobs.h). Pure.

#include "server/driver_jobs.h"

#include <algorithm>
#include <map>
#include <set>

namespace nexus::server {

Tracked track(const Tracked& before, const std::vector<ProcRow>& table, pid_t root) {
    std::map<pid_t, const ProcRow*> rows;
    for (const ProcRow& r : table) rows[r.pid] = &r;
    std::map<pid_t, ProcRow> kept;
    for (const ProcRow& b : before) {
        const auto it = rows.find(b.pid);
        if (it != rows.end() && it->second->start == b.start && b.pid != root) kept[b.pid] = *it->second;
    }
    // Descendants of the driver, or of a process already followed (an orphan's own children), to a fixed point.
    std::set<pid_t> parents{root};
    for (const auto& [pid, row] : kept) parents.insert(pid);
    for (bool grew = true; grew;) {
        grew = false;
        for (const ProcRow& r : table) {
            if (r.pid == root || r.pid <= 1 || kept.contains(r.pid) || !parents.contains(r.ppid)) continue;
            kept[r.pid] = r;
            parents.insert(r.pid);
            grew = true;
        }
    }
    Tracked out;
    for (auto& [pid, row] : kept) out.push_back(row);
    return out;
}

EndPlan planEnd(const Tracked& tracked, pid_t root) {
    EndPlan plan;
    for (const ProcRow& r : tracked) {
        plan.pids.push_back(r.pid);
        // A group is signalled only through a leader seen here: never a group nexus did not see this driver start.
        if (r.pgid == r.pid && r.pgid != root && r.pgid > 1) plan.groups.push_back(r.pgid);
    }
    return plan;
}

std::string describeEnded(const Tracked& ended) {
    if (ended.empty()) return {};
    std::map<std::string, int> counts;
    for (const ProcRow& r : ended) ++counts[r.name.empty() ? std::string("?") : r.name];
    std::vector<std::pair<std::string, int>> order(counts.begin(), counts.end());
    std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    std::string text = std::to_string(ended.size()) + (ended.size() == 1 ? " process: " : " processes: ");
    for (std::size_t i = 0; i < order.size(); ++i) {
        if (i != 0) text += ", ";
        text += order[i].first;
        if (order[i].second > 1) text += " (" + std::to_string(order[i].second) + ")";
    }
    return text;
}

bool holdsWork(const WorkSeen& w) {
    return w.openTurn || w.starting || w.backgroundTasks != 0 || w.harnessBusy;
}

} // namespace nexus::server
