#include "codex_agents.h"

#include "harness_wake.h"

#include <algorithm>

namespace nexus::app::drivers {

CodexAgents::Change CodexAgents::on_notification(const std::string& root, std::string_view method,
                                                 const JsonValue& params, bool root_item_stale) {
    Change out;
    const std::string thread = params.get_str("threadId").value_or("");
    if (root.empty() || thread.empty() || (thread != root && family_.count(thread) == 0)) return out;
    const auto mark = [&](const std::string& agent, bool running, const JsonValue* item) {
        if (agent.empty() || agent == root) return;
        family_.insert(agent);
        Change::Mark m;
        m.agent = agent;
        m.running = running;
        Known& known = known_[agent];
        // Only a started or interacted subAgentActivity assigns work. A wait can
        // still report the stopped agent running while its interrupt lands.
        if (item && running && thread == root && !root_item_stale) known.stopped = false;
        const auto keep = [item](std::string& have, const char* key) {
            if (auto said = item ? item->get_str(key) : std::nullopt; said && !said->empty()) have = std::move(*said);
        };
        keep(known.path, "agentPath");
        keep(known.model, "model");
        keep(known.effort, "reasoningEffort");
        m.path = known.path;
        m.model = known.model;
        m.effort = known.effort;
        out.marks.push_back(std::move(m));
    };
    const JsonValue* item = method == "item/completed" ? params.get("item") : nullptr;
    const std::string type = item && item->is_object() ? item->get_str("type").value_or("") : std::string();
    if (type == "subAgentActivity") {
        out.taken = true;
        const std::string kind = item->get_str("kind").value_or("");
        const bool starts = kind == "started" || kind == "interacted";
        if (starts && thread == root && root_item_stale) return out;
        if (starts || kind == "completed" || kind == "interrupted")
            mark(item->get_str("agentThreadId").value_or(""), starts, item);
    } else if (type == "collabAgentToolCall") {
        out.taken = true;
        const JsonValue* states = item->get("agentsStates");
        if (const auto* by_agent = states ? states->as_object() : nullptr) {
            for (const auto& [agent, state] : *by_agent) {
                const std::string status = state.get_str("status").value_or("");
                if (!status.empty()) mark(agent, status == "pendingInit" || status == "running", nullptr);
            }
        }
        // The AI's own wait has the results of what ended before it (v1 codex_turn; models/RpcWake.tla, Taken).
        if (thread == root && !root_item_stale && item->get_str("tool") == "wait") results_.clear();
    } else if (thread != root && method == "turn/started") {
        out.taken = true;
        mark(thread, true, nullptr);
    } else if (thread != root && (method == "turn/completed" || method == "thread/closed")) {
        out.taken = true;
        mark(thread, false, nullptr);
        if (const JsonValue* turn = params.get("turn");
            method == "turn/completed" && turn && turn->is_object() && !known_.at(thread).stopped)
            gather(thread, *turn);
    }
    return out;
}

void CodexAgents::gather(const std::string& thread, const JsonValue& turn) {
    std::string said;
    const JsonValue* items = turn.get("items");
    if (const auto* list = items ? items->as_array() : nullptr) {
        bool first = true;
        for (const auto& item : *list) {
            if (!item.is_object() || item.get_str("type") != "agentMessage") continue;
            const auto text = item.get_str("text");
            if (!text) continue;
            if (!std::exchange(first, false)) said += '\n';
            said += *text;
        }
    }
    if (said.empty()) said = "no result text (status " + turn.get_str("status").value_or("unknown") + ")";
    const auto named = known_.find(thread);
    const std::string path = named == known_.end() || named->second.path.empty() ? thread : named->second.path;
    const auto was = std::find_if(results_.begin(), results_.end(), [&](const auto& r) { return r.first == path; });
    if (was != results_.end()) was->second = std::move(said);
    else results_.emplace_back(path, std::move(said));
}

std::string CodexAgents::summary() const {
    std::vector<std::string> lines;
    lines.reserve(results_.size());
    for (const auto& [path, text] : results_) lines.push_back(path + ": " + text);
    return wake_summary(lines, lines.size());
}

std::string CodexAgents::in_full() const {
    static constexpr std::size_t kMaxResultChars = 65536;
    std::string given;
    for (const auto& [path, text] : results_) {
        if (!given.empty()) given += "\n\n";
        given += "Sub-agent " + path + " finished. Its result:\n" + text;
    }
    return "[nexus: your sub-agents finished while no turn was open. Their results follow.]\n\n" +
           wake_sentence_cut(given, kMaxResultChars);
}

}  // namespace nexus::app::drivers
