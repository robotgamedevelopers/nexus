#pragma once

#include "app/drivers/json.h"

#include <string>
#include <vector>

// One background Claude task per seat. Each entry is one stdout line, without
// a newline. The completion reports the task only, leaving the parent turn alone.
inline std::vector<std::string> day_child(const std::string &seat, bool done) {
    using nexus::app::drivers::JsonValue;
    JsonValue::Object event{
        {"type", "system"},
        {"subtype", done ? "task_notification" : "task_started"},
        {"task_id", "day-task-" + seat},
        {"run_id", "day-run-" + seat},
    };
    if (done) {
        event["status"] = "completed";
        event["summary"] = "Checked the notes for " + seat;
    } else {
        event["task_type"] = "local_agent";
        event["is_backgrounded"] = true;
        event["description"] = "Check the notes for " + seat;
    }
    return {JsonValue(event).dump()};
}
