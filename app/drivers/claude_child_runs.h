#pragma once

// What a Claude child runs on and what it is called, as v1.0.80's Claude driver worked them out
// (drivers/claude/src/driver.ts:615-640, 2145-2170, 2295-2302, 2343-2365; swap row 2.11):
// - the model: the one an Agent (or Task) call named in its input ("sonnet"), until the sub-agent's own messages
//   (an assistant message whose parent_tool_use_id is that call) say which it runs, which then wins;
// - the effort: the one an Agent or Task call named; Claude Code reports none of a sub-agent's own, "" where the call
//   named none;
// - a task reaches its call through the tool_use_id its task_started gave;
// - the label: an agent's description is its own; a shell's only where its call named a description of its own,
//   never the command (a command can hold a secret), else "" (who then says what it is).
// Each map keeps at most 256 entries, the oldest going first, as v1's do.

#include "json.h"

#include <cstddef>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace nexus::app::drivers {

class ClaudeChildRuns {
public:
    static constexpr std::size_t kRemembered = 256;

    // An assistant tool_use block of the main thread: its id, tool name and input.
    void tool_call(const std::string& tool_use_id, std::string_view name, const JsonValue* input);
    // A sub-agent's own assistant message names its model. True when that changes what is known.
    bool subagent_model(const std::string& parent_tool_use_id, std::string_view model);
    // task_started named the call that started the task.
    void task_started(const std::string& task_id, const std::string& tool_use_id);
    // The task ended: what tied it to its call goes.
    void task_ended(const std::string& task_id);
    // The task's label for when it moves to the background (a foreground shell's, from its task_started).
    void keep_label(const std::string& task_id, std::string label);
    std::string kept_label(const std::string& task_id) const;

    // The call's (or the task's call's) {model, effort}; a child counted by its tool_use id is its own call.
    std::pair<std::string, std::string> run(const std::string& child_id) const;
    // The call named a description of its own (a shell's label only then).
    bool explicit_call(const std::string& tool_use_id) const { return explicit_.count(tool_use_id) > 0; }
    // Some call named these words as its description (background_tasks_changed carries no tool_use_id).
    bool explicit_words(const std::string& words) const { return explicit_words_.count(words) > 0; }

private:
    template <class V>
    struct Bounded {
        std::map<std::string, V> map;
        std::deque<std::string> order;
        void put(const std::string& k, V v) {
            if (map.find(k) == map.end()) {
                order.push_back(k);
                if (order.size() > kRemembered) {
                    map.erase(order.front());
                    order.pop_front();
                }
            }
            map[k] = std::move(v);
        }
        void erase(const std::string& k) {
            if (map.erase(k) == 0) return;
            for (auto it = order.begin(); it != order.end(); ++it) {
                if (*it == k) {
                    order.erase(it);
                    break;
                }
            }
        }
        const V* find(const std::string& k) const {
            auto it = map.find(k);
            return it == map.end() ? nullptr : &it->second;
        }
    };
    struct BoundedSet {
        std::set<std::string> set;
        std::deque<std::string> order;
        void insert(const std::string& k) {
            if (!set.insert(k).second) return;
            order.push_back(k);
            if (order.size() > kRemembered) {
                set.erase(order.front());
                order.pop_front();
            }
        }
        std::size_t count(const std::string& k) const { return set.count(k); }
    };

    Bounded<std::string> tool_models_;
    Bounded<std::string> tool_efforts_;
    Bounded<std::string> task_tools_;
    Bounded<std::string> labels_;
    BoundedSet explicit_;
    BoundedSet explicit_words_;
};

} // namespace nexus::app::drivers
