#include "muse_spawns.h"

#include <utility>

namespace nexus::app::drivers {

namespace {

// Muse's control statuses of a child it admitted and has not started.
bool waits(std::string_view status) { return status == "accepted" || status == "starting"; }

// Whether `path` is main/<task>/<n>: the item a call of that task name made, never a child's own child
// (main/<task>/<n>/...).
bool own_path(std::string_view path, const std::string& task) {
    const std::string prefix = "main/" + task + "/";
    if (path.size() <= prefix.size() || path.compare(0, prefix.size(), prefix) != 0) return false;
    for (std::size_t i = prefix.size(); i < path.size(); ++i) {
        if (path[i] < '0' || path[i] > '9') return false;
    }
    return true;
}

// The task name of a subagent_spawn call's args (a JSON text), when the driver can use it: a non-empty name holding
// no "/", which could name a grandchild's path. Else "".
std::string task_of(const JsonValue& item) {
    const auto args = item.get_str("args");
    if (!args) return {};
    JsonValue doc;
    if (!parse_json(*args, doc).is_ok() || !doc.is_object()) return {};
    const auto task = doc.get_str("task_name");
    if (!task || task->empty() || task->find('/') != std::string::npos) return {};
    return *task;
}

bool is_spawn_call(const JsonValue& item) {
    return item.get_str("kind") == "toolCall" && item.get_str("tool") == "subagent_spawn";
}

} // namespace

bool muse_spawn_conflicted(std::string_view method, const JsonValue& item) {
    if (method != "item/completed" || !item.is_object() || !is_spawn_call(item)) return false;
    if (item.get_str("status") != "failed") return false;
    auto said = item.get_str("failureReason");
    if (!said || said->empty()) said = item.get_str("visibleOutput");
    return said && said->find(kMuseAdmissionConflict) != std::string::npos;
}

MuseSpawns::MuseSpawns(Faults faults) : faults_(faults), stuck_(faults.owed_at_start ? Stuck::Owed : Stuck::No) {}

bool MuseSpawns::child_seen(const std::string& id, std::string_view path, bool first, std::string_view status) {
    bool changed = false;
    const auto it = status_.find(id);
    // Only a controlStatus that changed is a step: Muse sends an item again unchanged, and that brings no stalled
    // child back (models/MuseSpawns.tla ReadAgent).
    if (first || it == status_.end() || it->second != status) {
        changed = stalled_.erase(id) > 0;
        if (waits(status)) {
            waiting_.insert(id);
        } else {
            waiting_.erase(id);
        }
    }
    status_[id] = std::string(status);
    if (first) {
        for (auto& [_, call] : calls_) {
            if (!call.task.empty() && own_path(path, call.task)) call.items.push_back(id);
        }
    }
    return changed;
}

bool MuseSpawns::child_gone(const std::string& id) {
    status_.erase(id);
    waiting_.erase(id);
    return stalled_.erase(id) > 0;
}

bool MuseSpawns::tie(const std::string& task) const {
    bool open = false;
    for (const auto& [_, call] : calls_) open = open || call.task == task;
    switch (faults_.ties) {
        case Ties::Host:
            return open || pending_.count(task) != 0;
        case Ties::Turn:
            return named_.count(task) != 0;
        case Ties::Open:
            return open;
        case Ties::None:
            return false;
    }
    return false;
}

bool MuseSpawns::call_seen(std::string_view method, const JsonValue& item) {
    if (!item.is_object() || !is_spawn_call(item)) return false;
    const auto key = item.get_str("itemId");
    if (!key || key->empty()) return false;
    if (method == "item/started") {
        if (calls_.count(*key) != 0) return false;  // sent again: the call is open already, and keeps its window
        const std::string task = task_of(item);
        if (!task.empty()) {
            if (tie(task)) {
                tied_.insert(*key);
                for (const auto& [other, call] : calls_) {
                    if (call.task == task) tied_.insert(other);
                }
            }
            named_.insert(task);
        }
        calls_[*key] = Call{task, {}};
        return false;
    }
    if (method != "item/completed") return false;
    // The one trigger of the stuck line (models/MuseSpawns.tla ReadCallEnd): the first such failure on this host.
    if (muse_spawn_conflicted(method, item) && (stuck_ == Stuck::No || faults_.every_conflict)) stuck_ = Stuck::Owed;
    const auto it = calls_.find(*key);
    if (it == calls_.end()) return false;  // dropped at its turn's end, or never seen open: nothing to stall
    const Call call = std::move(it->second);
    calls_.erase(it);
    const bool was_tied = tied_.erase(*key) > 0;
    if (call.task.empty()) return false;
    if (was_tied || call.items.size() != 1) pending_.insert(call.task);
    if (was_tied || call.items.size() != 1 || item.get_str("status") != "failed") return false;
    const std::string& child = call.items.front();
    if (waiting_.count(child) == 0) return false;
    return stalled_.insert(child).second;
}

void MuseSpawns::turn_ended() {
    for (const auto& [_, call] : calls_) {
        if (!call.task.empty()) pending_.insert(call.task);
    }
    calls_.clear();
    tied_.clear();
    named_.clear();
}

void MuseSpawns::stuck_said() {
    if (stuck_ == Stuck::Owed) stuck_ = Stuck::Said;
}

} // namespace nexus::app::drivers
