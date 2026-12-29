#include "muse_spawns.h"

#include <cctype>
#include <utility>

namespace nexus::app::drivers {

namespace {

// Muse's control statuses of a child it admitted and has not started.
bool waits(std::string_view status) { return status == "accepted" || status == "starting"; }

// The task name of `path` when it is main/<task>/<n>: the item a call of that task name made, never a child's own
// child (main/<task>/<n>/...). Else "".
std::string own_task(std::string_view path) {
    constexpr std::string_view kMain = "main/";
    if (path.size() <= kMain.size() || path.compare(0, kMain.size(), kMain) != 0) return {};
    const std::size_t slash = path.rfind('/');
    if (slash <= kMain.size() || slash + 1 >= path.size()) return {};
    const std::string_view task = path.substr(kMain.size(), slash - kMain.size());
    if (task.find('/') != std::string_view::npos) return {};
    for (std::size_t i = slash + 1; i < path.size(); ++i) {
        if (path[i] < '0' || path[i] > '9') return {};
    }
    return std::string(task);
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

namespace {

// v1 spawn_slots._says_missing: whether Muse's answer says target_missing: a whole value of its JSON (its status,
// code or reason), never a part of one, or, with words (a failure's reason, which is Muse's own text), a word of a
// text that is no JSON.
bool says_missing(const JsonValue& value, int depth, bool words) {
    if (value.is_object()) {
        if (depth >= 4) return false;
        for (const auto& [_, nested] : *value.as_object()) {
            if (says_missing(nested, depth + 1, false)) return true;
        }
        return false;
    }
    if (value.is_array()) {
        if (depth >= 4) return false;
        for (const auto& nested : *value.as_array()) {
            if (says_missing(nested, depth + 1, false)) return true;
        }
        return false;
    }
    const std::string* text = value.as_string();
    if (!text) return false;
    if (*text == "target_missing") return true;
    if (depth != 0) return false;
    JsonValue doc;
    if (parse_json(*text, doc).is_ok()) return says_missing(doc, 1, false);
    if (!words) return false;
    constexpr std::string_view kMissing = "target_missing";
    std::size_t pos = 0;
    while ((pos = text->find(kMissing, pos)) != std::string::npos) {
        const char left = pos == 0 ? '\0' : (*text)[pos - 1];
        const std::size_t end = pos + kMissing.size();
        const char right = end >= text->size() ? '\0' : (*text)[end];
        const auto bound = [](char c) {
            return c == '\0' || (!std::isalnum(static_cast<unsigned char>(c)) && c != '_');
        };
        if (bound(left) && bound(right)) return true;
        pos = end;
    }
    return false;
}

}  // namespace

bool muse_disowned_child(std::string_view method, const JsonValue& item, std::string* child) {
    // v1 spawn_slots.disowned: any sub-agent tool call but a spawn, answered with a failure naming the child.
    if (method != "item/completed" || !item.is_object()) return false;
    if (item.get_str("kind") != "toolCall") return false;
    const auto tool = item.get_str("tool");
    if (!tool || tool->rfind("subagent_", 0) != 0 || *tool == "subagent_spawn") return false;
    if (item.get_str("status") != "failed") return false;
    const auto args = item.get_str("args");
    if (!args || args->empty()) return false;
    JsonValue doc;
    if (!parse_json(*args, doc).is_ok() || !doc.is_object()) return false;
    const auto id = doc.get_str("subagent_id");
    if (!id || id->empty()) return false;
    const JsonValue* output = item.get("visibleOutput");
    const JsonValue* reason = item.get("failureReason");
    if (!(output && says_missing(*output, 0, false)) && !(reason && says_missing(*reason, 0, true))) return false;
    if (child) *child = *id;
    return true;
}

bool muse_spawn_conflicted(std::string_view method, const JsonValue& item) {
    if (method != "item/completed" || !item.is_object() || !is_spawn_call(item)) return false;
    if (item.get_str("status") != "failed") return false;
    auto said = item.get_str("failureReason");
    if (!said || said->empty()) said = item.get_str("visibleOutput");
    return said && said->find(kMuseAdmissionConflict) != std::string::npos;
}

MuseSpawns::MuseSpawns(Faults faults) : faults_(faults), stuck_(faults.owed_at_start ? Stuck::Owed : Stuck::No) {}

bool MuseSpawns::child_seen(const std::string& id, std::string_view path, bool first, bool started,
                            std::string_view status) {
    // A live sighting holds it again (v1 re-adds a holder on any non-ended item): gone is only for children Muse
    // sends nothing more for.
    gone_.erase(id);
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
    // A spawn's item, its first report (models/MuseSpawns.tla ReadAgent): it joins the window of every open call of
    // its name, and is one more item of that name seen on this host.
    if (first && started) {
        const std::string task = own_task(path);
        if (!task.empty()) {
            owe(task, -1);
            for (auto& [_, call] : calls_) {
                if (call.task == task) call.items.insert(id);
            }
        }
    }
    return changed;
}

bool MuseSpawns::child_gone(const std::string& id) {
    status_.erase(id);
    waiting_.erase(id);
    return stalled_.erase(id) > 0;
}

bool MuseSpawns::disown(const std::string& id) {
    const bool counted = status_.count(id) != 0;
    status_.erase(id);
    waiting_.erase(id);
    stalled_.erase(id);
    if (counted) gone_.insert(id);
    return counted;
}

bool MuseSpawns::tie(const std::string& task) const {
    bool open = false;
    for (const auto& [_, call] : calls_) open = open || call.task == task;
    switch (faults_.ties) {
        case Ties::Count: {
            const auto it = owing_.find(task);
            return open || (it != owing_.end() && it->second > 0);
        }
        case Ties::Turn:
            return named_.count(task) != 0;
        case Ties::Open:
            return open;
        case Ties::None:
            return false;
    }
    return false;
}

void MuseSpawns::owe(const std::string& task, long by) {
    const long n = (owing_[task] += by);
    if (n == 0) owing_.erase(task);
}

bool MuseSpawns::call_seen(std::string_view method, const JsonValue& item) {
    if (!item.is_object() || !is_spawn_call(item)) return false;
    // The one trigger of the stuck line (models/MuseSpawns.tla ReadCallEnd): the first such failure on this host,
    // whether or not the call can be told apart from another (it needs no itemId).
    if (muse_spawn_conflicted(method, item) && (stuck_ == Stuck::No || faults_.every_conflict)) stuck_ = Stuck::Owed;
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
    const auto it = calls_.find(*key);
    if (it == calls_.end()) return false;  // dropped at its turn's end, or never seen open: nothing to stall
    const Call call = std::move(it->second);
    calls_.erase(it);
    const bool was_tied = tied_.erase(*key) > 0;
    if (call.task.empty()) return false;
    owe(call.task, 1);
    if (was_tied || call.items.size() != 1 || item.get_str("status") != "failed") return false;
    const std::string& child = *call.items.begin();
    if (waiting_.count(child) == 0) return false;
    return stalled_.insert(child).second;
}

void MuseSpawns::turn_ended() {
    for (const auto& [_, call] : calls_) {
        if (!call.task.empty()) owe(call.task, 1);
    }
    calls_.clear();
    tied_.clear();
    named_.clear();
}

void MuseSpawns::stuck_sent() {
    if (stuck_ == Stuck::Owed) stuck_ = faults_.said_when_written ? Stuck::Said : Stuck::Sent;
}

void MuseSpawns::stuck_said() {
    if (stuck_ == Stuck::Sent) stuck_ = Stuck::Said;
}

void MuseSpawns::stuck_refused() {
    if (stuck_ == Stuck::Sent) stuck_ = Stuck::Owed;
}

} // namespace nexus::app::drivers
