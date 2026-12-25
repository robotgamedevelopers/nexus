// What a driver started, and what became of it (ended_work.h). Pure. The words are v1.0.80's.
#include "ended_work.h"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <set>
#include <string_view>

namespace nexus::app::drivers {

namespace {

constexpr std::string_view kEarlier = " more, earlier: in nexus-server's log";
constexpr std::string_view kUpdate = " (an update: newer evidence than an earlier notice gave)";

bool same(const JobRow& a, const JobRow& b) { return a.pid == b.pid && a.start == b.start; }

bool in(const Tracked& rows, const JobRow& r) {
    return std::any_of(rows.begin(), rows.end(), [&](const JobRow& x) { return same(x, r); });
}

bool starts_with(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }

// v1 sync::supersedeEndedWork: each update takes the place of the line about the same process, or goes after them.
void supersede(std::vector<std::string>& lines, const std::vector<std::string>& later) {
    for (const auto& update : later) {
        std::string line = update + std::string(kUpdate);
        const auto end = update.find("): ");
        const std::string key = end == std::string::npos ? std::string() : update.substr(0, end + 3);
        const auto it = key.empty() ? lines.end() : std::find_if(lines.begin(), lines.end(), [&](const std::string& l) {
            return starts_with(l, key);
        });
        if (it != lines.end()) *it = std::move(line);
        else lines.push_back(std::move(line));
    }
}

}  // namespace

Tracked track(const Tracked& before, const std::vector<JobRow>& table, std::int64_t root, bool root_held) {
    std::map<std::int64_t, const JobRow*> rows;
    for (const JobRow& r : table) rows[r.pid] = &r;
    // Asked at every look, not only the first: a shell starts in the driver's group and leaves it a moment later.
    const auto leads = [&](const JobRow& r) {
        if (!root_held) return false;  // its group's id is no evidence any more; one seen to be a job stays one
        const auto parent = rows.find(r.ppid);
        return r.pgid == r.pid && r.pgid != root &&
               (r.ppid == root || (parent != rows.end() && parent->second->pgid == root));
    };
    std::map<std::int64_t, JobRow> kept;
    for (const JobRow& b : before) {
        const auto it = rows.find(b.pid);
        if (it == rows.end() || it->second->start != b.start || b.pid == root) continue;
        JobRow row = *it->second;
        row.job = b.job || leads(row);
        kept[b.pid] = std::move(row);
    }
    std::set<std::int64_t> parents;
    if (root_held) parents.insert(root);
    for (const auto& [pid, row] : kept) parents.insert(pid);
    for (bool grew = true; grew;) {
        grew = false;
        for (const JobRow& r : table) {
            if (r.pid == root || r.pid <= 1 || kept.count(r.pid) != 0 || parents.count(r.ppid) == 0) continue;
            JobRow row = r;
            row.job = leads(r);
            kept[r.pid] = std::move(row);
            parents.insert(r.pid);
            grew = true;
        }
    }
    Tracked out;
    for (auto& [pid, row] : kept) out.push_back(std::move(row));
    return out;
}

bool nexus_program(const JobRow& r) {
    // v1's programs, and v2's: the kernel as it is installed (core, and boot, which starts it), its command, and the
    // engine. Not nexus-wall-exec, which becomes the walled program it starts.
    return r.name == "nexus" || r.name == "Nexus" || starts_with(r.name, "nexus-server") || r.name == "nexus-core" ||
           r.name == "core" || r.name == "boot" ||
           r.name == "nexus-engine";
}

EndPlan plan_end(const Tracked& tracked, std::int64_t root) {
    std::set<std::int64_t> spared;
    for (bool grew = true; grew;) {
        grew = false;
        for (const JobRow& r : tracked) {
            if (spared.count(r.pid) == 0 && (nexus_program(r) || spared.count(r.ppid) != 0)) {
                spared.insert(r.pid);
                grew = true;
            }
        }
    }
    EndPlan plan;
    for (const JobRow& lead : tracked) {
        // Only through a job's leader seen here: never a group the harness was not seen to start.
        if (!lead.job || lead.pgid != lead.pid || lead.pgid == root || lead.pgid <= 1) continue;
        bool holds_spared = false;
        for (const JobRow& r : tracked) {
            holds_spared = holds_spared || (r.pgid == lead.pgid && spared.count(r.pid) != 0);
        }
        if (!holds_spared) plan.groups.push_back(lead.pgid);
        for (const JobRow& r : tracked) {
            if (r.pgid != lead.pgid || spared.count(r.pid) != 0) continue;
            if (holds_spared) plan.pids.push_back(r.pid);
            plan.targets.push_back(r);
        }
    }
    return plan;
}

EndPlan plan_late(const Tracked& tracked, std::int64_t root, const Tracked& known) {
    EndPlan plan = plan_end(tracked, root);
    const auto is_known = [&](std::int64_t pid) {
        return std::any_of(known.begin(), known.end(), [&](const JobRow& k) {
            return k.pid == pid && std::any_of(tracked.begin(), tracked.end(), [&](const JobRow& t) { return same(t, k); });
        });
    };
    // A group whose leader was asked before is not asked again; one that joined it since goes with it at the sweep.
    plan.groups.erase(std::remove_if(plan.groups.begin(), plan.groups.end(), is_known), plan.groups.end());
    plan.pids.erase(std::remove_if(plan.pids.begin(), plan.pids.end(), is_known), plan.pids.end());
    plan.targets.erase(std::remove_if(plan.targets.begin(), plan.targets.end(),
                                      [&](const JobRow& r) { return is_known(r.pid) || is_known(r.pgid); }),
                       plan.targets.end());
    return plan;
}

Tracked still_running(const Tracked& targets, const std::vector<JobRow>& table) {
    Tracked out;
    for (const JobRow& t : targets) {
        for (const JobRow& r : table) {
            if (same(r, t)) out.push_back(r);
        }
    }
    return out;
}

std::string describe_ended(const Tracked& ended) {
    if (ended.empty()) return {};
    std::map<std::string, int> counts;
    for (const JobRow& r : ended) ++counts[r.name.empty() ? std::string("?") : r.name];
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

std::string job_key(const JobRow& r) {
    return (r.name.empty() ? std::string("?") : r.name) + " (pid " + std::to_string(r.pid) + ")";
}

std::vector<std::string> ended_work_lines(const Tracked& before, const Tracked& after, const EndPlan& plan,
                                          std::int64_t root, const std::string& at) {
    std::vector<std::string> out;
    for (const JobRow& r : plan.targets) {
        out.push_back(job_key(r) + ": nexus asked it to stop at " + at + " (SIGTERM); outcome unknown");
    }
    for (const JobRow& r : before) {
        if (r.job && !in(after, r)) out.push_back(job_key(r) + ": finished on its own before " + at);
    }
    for (const JobRow& r : after) {
        if (r.pgid != root && !in(plan.targets, r)) {
            out.push_back(job_key(r) + ": unknown: still running at " + at +
                          ", left running by nexus (it left its job's group, or is nexus's own); check it before "
                          "starting it again");
        }
    }
    return out;
}

std::string gone_line(const std::string& key, const std::string& asked, const std::string& at) {
    return key + ": ended: nexus asked it to stop at " + asked + ", and it was gone at " + at;
}

std::string stuck_line(const std::string& key, const std::string& asked, const std::string& at) {
    return key + ": unknown: still running at " + at + ", after nexus asked it to stop at " + asked +
           " and then killed it (SIGKILL)";
}

std::string unseen_end_line() {
    return "your previous driver, and the background programs and sub-agents it ran: unknown. nexus did not see that "
           "driver end (the server ended without ending it: a crash, a kill, a power loss or a failed swap), so it cannot "
           "say whether any of it still runs, or how it ended; check before starting anything again";
}

std::vector<std::string> child_lines(const std::vector<std::string>& labels, std::size_t count, bool by_nexus,
                                     const std::string& at) {
    std::vector<std::string> out;
    if (count == 0) return out;
    const std::string fate =
        (by_nexus ? "nexus ended its driver at " : "its driver exited by itself at ") + at + "; outcome unknown";
    for (const auto& label : labels) out.push_back("sub-agent or task \"" + label + "\" of your harness: " + fate);
    if (count > labels.size()) {
        const std::size_t unnamed = count - labels.size();
        out.push_back(std::to_string(unnamed) +
                      (unnamed == 1 ? " unnamed sub-agent or task" : " unnamed sub-agents or tasks") +
                      " of your harness: " + fate);
    }
    return out;
}

void EndedWorkNotice::note(std::vector<std::string> added, std::uint64_t next_turn) {
    if (added.empty()) return;
    if (id == 0) id = next_turn;
    if (turn != 0) resend(2);
    std::size_t earlier = 0;
    if (!lines.empty() && lines.front().size() > kEarlier.size() &&
        lines.front().compare(lines.front().size() - kEarlier.size(), kEarlier.size(), kEarlier) == 0) {
        earlier = std::strtoull(lines.front().c_str(), nullptr, 10);
        lines.erase(lines.begin());
    }
    for (auto& line : added) lines.push_back(std::move(line));
    if (lines.size() > (earlier != 0 ? kMaxEndedWork - 1 : kMaxEndedWork)) {
        const std::size_t drop = lines.size() - (kMaxEndedWork - 1);
        earlier += drop;
        lines.erase(lines.begin(), lines.begin() + static_cast<std::ptrdiff_t>(drop));
    }
    if (earlier != 0) lines.insert(lines.begin(), std::to_string(earlier) + std::string(kEarlier));
}

void EndedWorkNotice::resend(std::uint8_t why) {
    turn = 0;
    repeat = why;
    supersede(lines, std::exchange(later, {}));
}

void EndedWorkNotice::seen(std::vector<std::pair<std::string, std::string>> evidence, std::uint64_t next_turn) {
    if (turn != 0) {
        for (auto& e : evidence) later.push_back(std::move(e.second));
        return;
    }
    std::vector<std::string> added;
    for (auto& [key, line] : evidence) {
        const std::string head = key + ": ";
        const auto it = std::find_if(lines.begin(), lines.end(),
                                     [&](const std::string& l) { return starts_with(l, head); });
        if (it != lines.end()) *it = std::move(line);
        else added.push_back(std::move(line));  // told already: what is seen now is a line of its own
    }
    note(std::move(added), next_turn);
}

void EndedWorkNotice::confirm(std::uint64_t next_turn) {
    lines.clear();
    id = 0;
    turn = 0;
    repeat = 0;
    std::vector<std::string> next;
    supersede(next, std::exchange(later, {}));
    note(std::move(next), next_turn);
}

bool EndedWorkNotice::release(std::uint64_t notice, std::vector<std::string>& carried, std::uint64_t next_turn) {
    if (notice == 0 || id != notice || lines.empty()) return false;
    for (const auto& line : lines) carried.push_back(line);
    confirm(next_turn);
    return true;
}

std::vector<std::string> EndedWorkNotice::shown() const {
    std::vector<std::string> out = lines;
    supersede(out, later);
    return out;
}

std::vector<std::string> EndedWorkNotice::listed(const std::string& conversation) const {
    if (empty()) return {};
    std::vector<std::string> out{"- notice ended-work-" + std::to_string(id) + ", conversation " + conversation + ":"};
    for (const auto& line : shown()) out.push_back("  - " + line);
    return out;
}

std::string EndedWorkNotice::released(const std::string& number, const std::string& conversation,
                                      const std::vector<std::string>& carried) {
    std::string out = "Released ended-work-" + number + ", conversation " + conversation +
                      ". What it said, now off your ledger:";
    for (const auto& line : carried) out += "\n- " + line;
    return out;
}

std::string EndedWorkNotice::none_waits(const std::string& number) {
    return "No notice ended-work-" + number + " of yours waits. nexus_own list shows what does.";
}

std::uint64_t EndedWorkNotice::number_of(const std::string& number) {
    if (number.empty() || number.size() > 19 || number[0] == '0' ||
        number.find_first_not_of("0123456789") != std::string::npos) {
        return 0;
    }
    return std::strtoull(number.c_str(), nullptr, 10);
}

std::string EndedWorkNotice::block() const {
    if (!owed()) return {};
    std::string text = "[nexus: notice ended-work-" + std::to_string(id) +
                       ", what became of your previous driver's background work";
    if (repeat == 1) text += "; possibly repeated (nexus restarted before it was confirmed)";
    if (repeat == 2) text += "; possibly repeated (its driver ended before it was confirmed)";
    text += ". nexus started none of it again for you, and reading this starts nothing; start again only what you still "
            "need, after checking that it is not still running:";
    for (const auto& line : lines) text += "\n- " + line;
    return text + "]\n\n";
}

void DriverJobs::look(const std::vector<JobRow>& table, std::int64_t root, bool root_held) {
    Tracked next = track(tracked, table, root, root_held);
    for (const JobRow& r : tracked) {
        if (r.job && finished.size() < kMaxEndedWork && !in(next, r)) finished.push_back(r);
    }
    tracked = std::move(next);
}

}  // namespace nexus::app::drivers
