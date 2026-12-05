// Driver jobs (server/driver_jobs.h). Pure.

#include "server/driver_jobs.h"

#include <algorithm>
#include <map>
#include <set>

namespace nexus::server {

Tracked track(const Tracked& before, const std::vector<ProcRow>& table, pid_t root) {
    std::map<pid_t, const ProcRow*> rows;
    for (const ProcRow& r : table) rows[r.pid] = &r;
    // A job: a group of its own, its parent the driver or in the driver's group (the harness). Asked at every look, not
    // only at the first: a shell is started in the driver's group and leaves it (setsid) a moment later, and a look in
    // that moment once marked it no job for good, so the driver's end passed over it and it ran on (CI, 2026-12-03,
    // drivers_functional_jobs_end; models/DriverEnd.tla Lead, witness WDriverEndFirstSight). Once a job, a job while
    // it lives: an orphan's parent is init.
    const auto leads = [&](const ProcRow& r) {
        const auto parent = rows.find(r.ppid);
        return r.pgid == r.pid && r.pgid != root &&
               (r.ppid == root || (parent != rows.end() && parent->second->pgid == root));
    };
    std::map<pid_t, ProcRow> kept;
    for (const ProcRow& b : before) {
        const auto it = rows.find(b.pid);
        if (it != rows.end() && it->second->start == b.start && b.pid != root) {
            kept[b.pid] = *it->second;
            kept[b.pid].job = b.job || leads(*it->second);
        }
    }
    // Descendants of the driver, or of a process already followed (an orphan's own children), to a fixed point.
    std::set<pid_t> parents{root};
    for (const auto& [pid, row] : kept) parents.insert(pid);
    for (bool grew = true; grew;) {
        grew = false;
        for (const ProcRow& r : table) {
            if (r.pid == root || r.pid <= 1 || kept.contains(r.pid) || !parents.contains(r.ppid)) continue;
            kept[r.pid] = r;
            kept[r.pid].job = leads(r);
            parents.insert(r.pid);
            grew = true;
        }
    }
    Tracked out;
    for (auto& [pid, row] : kept) out.push_back(row);
    return out;
}

bool nexusProgram(const ProcRow& r) {
    return r.name == "nexus" || r.name == "Nexus" || r.name.starts_with("nexus-server");
}

EndPlan planEnd(const Tracked& tracked, pid_t root) {
    // Spared: nexus's own programs, and every process below one (the server an install starts), to a fixed point.
    std::set<pid_t> spared;
    for (bool grew = true; grew;) {
        grew = false;
        for (const ProcRow& r : tracked)
            if (!spared.contains(r.pid) && (nexusProgram(r) || spared.contains(r.ppid)) && spared.insert(r.pid).second)
                grew = true;
    }
    EndPlan plan;
    for (const ProcRow& lead : tracked) {
        // A group is signalled only through a job's leader seen here: never a group nexus did not see the harness start.
        if (!lead.job || lead.pgid != lead.pid || lead.pgid == root || lead.pgid <= 1) continue;
        bool holdsSpared = false;
        for (const ProcRow& r : tracked) holdsSpared = holdsSpared || (r.pgid == lead.pgid && spared.contains(r.pid));
        if (!holdsSpared) plan.groups.push_back(lead.pgid);
        for (const ProcRow& r : tracked) {
            if (r.pgid != lead.pgid || spared.contains(r.pid)) continue;
            if (holdsSpared) plan.pids.push_back(r.pid);
            plan.targets.push_back(r);
        }
    }
    return plan;
}

Tracked stillRunning(const Tracked& targets, const std::vector<ProcRow>& table) {
    Tracked out;
    for (const ProcRow& t : targets)
        for (const ProcRow& r : table)
            if (r.pid == t.pid && r.start == t.start) out.push_back(r);
    return out;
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

namespace {

// "zsh (2 processes, pid 41, 42)" for rows of one name: at most 4 pids named.
std::string handles(const std::string& name, const std::vector<pid_t>& pids) {
    std::string text = name + " (";
    if (pids.size() > 1) text += std::to_string(pids.size()) + " processes, ";
    text += pids.size() > 1 ? "pids " : "pid ";
    for (std::size_t i = 0; i < pids.size() && i < 4; ++i) text += (i ? ", " : "") + std::to_string(pids[i]);
    if (pids.size() > 4) text += ", ...";
    return text + ")";
}

void byName(const Tracked& rows, const std::string& how, std::vector<std::string>& out) {
    std::map<std::string, std::vector<pid_t>> names;
    for (const ProcRow& r : rows) names[r.name.empty() ? std::string("?") : r.name].push_back(r.pid);
    for (const auto& [name, pids] : names) out.push_back(handles(name, pids) + ": " + how);
}

} // namespace

std::vector<std::string> endedWorkLines(const Tracked& before, const Tracked& after, const EndPlan& plan, pid_t root,
                                        const std::string& at) {
    const auto same = [](const ProcRow& a, const ProcRow& b) { return a.pid == b.pid && a.start == b.start; };
    const auto in = [&](const Tracked& rows, const ProcRow& r) {
        return std::any_of(rows.begin(), rows.end(), [&](const ProcRow& x) { return same(x, r); });
    };
    Tracked finished, left;
    for (const ProcRow& r : before)
        if (r.job && !in(after, r)) finished.push_back(r);
    for (const ProcRow& r : after)
        if (r.pgid != root && !in(plan.targets, r)) left.push_back(r);
    std::vector<std::string> out;
    byName(plan.targets, "ended by nexus at " + at, out);
    byName(finished, "finished on its own before " + at, out);
    byName(left, "unknown: still running at " + at + ", left running by nexus (it left its job's group, or is "
           "nexus's own); check it before starting it again", out);
    return out;
}

bool holdsWork(const WorkSeen& w) {
    return w.openTurn || w.starting || w.backgroundTasks != 0 || w.harnessBusy;
}

} // namespace nexus::server
