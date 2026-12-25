#include "claude_child_runs.h"

namespace nexus::app::drivers {

namespace {

// v1 oneLine: each run of control characters becomes one space, ends trimmed.
std::string one_line(std::string_view s) {
    std::string out;
    bool gap = false;
    for (unsigned char c : s) {
        if (c < 0x20 || c == 0x7f) {
            gap = true;
            continue;
        }
        if (gap && !out.empty()) out += ' ';
        gap = false;
        out += static_cast<char>(c);
    }
    const auto first = out.find_first_not_of(' ');
    if (first == std::string::npos) return {};
    const auto last = out.find_last_not_of(' ');
    return out.substr(first, last - first + 1);
}

} // namespace

void ClaudeChildRuns::tool_call(const std::string& tool_use_id, std::string_view name, const JsonValue* input) {
    if (tool_use_id.empty() || input == nullptr || !input->is_object()) return;
    // The model an Agent call names, until the agent's own messages say which it runs.
    if (auto m = input->get_str("model"); m && !m->empty() && tool_models_.find(tool_use_id) == nullptr) {
        tool_models_.put(tool_use_id, *m);
    }
    // The effort an Agent call names: Claude Code reports none of a sub-agent's own.
    if (name == "Agent" || name == "Task") {
        if (auto e = input->get_str("effort"); e && !e->empty()) tool_efforts_.put(tool_use_id, *e);
    }
    if (auto d = input->get_str("description"); d) {
        const std::string words = one_line(*d);
        if (!words.empty()) {
            explicit_.insert(tool_use_id);
            explicit_words_.insert(words);
        }
    }
}

bool ClaudeChildRuns::subagent_model(const std::string& parent_tool_use_id, std::string_view model) {
    if (parent_tool_use_id.empty() || model.empty()) return false;
    const std::string* known = tool_models_.find(parent_tool_use_id);
    if (known != nullptr && *known == model) return false;
    tool_models_.put(parent_tool_use_id, std::string(model));
    return true;
}

void ClaudeChildRuns::task_started(const std::string& task_id, const std::string& tool_use_id) {
    if (task_id.empty() || tool_use_id.empty()) return;
    task_tools_.put(task_id, tool_use_id);
}

void ClaudeChildRuns::task_ended(const std::string& task_id) {
    task_tools_.erase(task_id);
    labels_.erase(task_id);
}

void ClaudeChildRuns::keep_label(const std::string& task_id, std::string label) {
    if (!task_id.empty()) labels_.put(task_id, std::move(label));
}

std::string ClaudeChildRuns::kept_label(const std::string& task_id) const {
    const std::string* l = labels_.find(task_id);
    return l ? *l : std::string();
}

std::pair<std::string, std::string> ClaudeChildRuns::run(const std::string& child_id) const {
    const std::string* tool = task_tools_.find(child_id);
    const std::string& call = tool ? *tool : child_id;
    const std::string* m = tool_models_.find(call);
    const std::string* e = tool_efforts_.find(call);
    return {m ? *m : std::string(), e ? *e : std::string()};
}

} // namespace nexus::app::drivers
