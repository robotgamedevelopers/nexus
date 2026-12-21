#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::agents_table {

inline std::string short_agent_model_name(std::string_view model) {
    if (model.size() >= 4u && model.substr(model.size() - 4u) == "[1m]") {
        model.remove_suffix(4u);
    }
    constexpr std::string_view kClaudePfx = "claude-";
    if (model.size() <= kClaudePfx.size() || model.substr(0, kClaudePfx.size()) != kClaudePfx) {
        return std::string(model);
    }
    std::string_view rest = model.substr(kClaudePfx.size());
    std::vector<std::string> words;
    std::vector<std::string> nums;
    while (!rest.empty()) {
        const std::size_t dash = rest.find('-');
        const std::string_view part = (dash == std::string_view::npos) ? rest : rest.substr(0, dash);
        if (!part.empty()) {
            const bool all_digit = std::all_of(part.begin(), part.end(), [](unsigned char ch) {
                return std::isdigit(ch) != 0;
            });
            if (all_digit) {
                if (part.size() < 8u) nums.emplace_back(part);
            } else {
                std::string w(part);
                w[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(w[0])));
                words.push_back(std::move(w));
            }
        }
        if (dash == std::string_view::npos) break;
        rest.remove_prefix(dash + 1u);
    }
    std::string out;
    for (const std::string& w : words) {
        if (!out.empty()) out.push_back(' ');
        out += w;
    }
    if (!nums.empty()) {
        if (!out.empty()) out.push_back(' ');
        for (std::size_t i = 0; i < nums.size(); ++i) {
            if (i > 0) out.push_back('.');
            out += nums[i];
        }
    }
    return out;
}

// Both the server command and the local session view use this report.
// Keep the child count independent of the bounded model/effort metadata.
struct Run {
    std::string_view model;
    std::string_view effort;
};

inline std::string format(std::string_view harness, Run parent, std::uint32_t parents,
                          std::uint32_t child_count, const std::vector<Run>& children,
                          const std::map<std::string, std::string>& default_efforts,
                          const std::vector<std::string>& catalog_order) {
    constexpr std::string_view kUnknown = "\xE2\x80\x94";  // "—"
    const std::uint32_t total = parents + child_count;
    if (total == 0u) return "No agents at work";

    const auto clean_choice = [](std::string_view v) -> std::string {
        return (v == "default" || v == "selected") ? std::string{} : std::string(v);
    };

    std::vector<std::string> order;
    order.reserve(catalog_order.size());
    for (const std::string& m : catalog_order) {
        if (!m.empty() && m != "default") order.push_back(m);
    }

    std::string parent_model = clean_choice(parent.model);
    std::string parent_effort = clean_choice(parent.effort);
    if (parent_model.empty() && !order.empty()) {
        parent_model = order.front();
    }
    if (!parent_model.empty() && !order.empty() &&
        std::find(order.begin(), order.end(), parent_model) == order.end() &&
        std::all_of(parent_model.begin(), parent_model.end(),
                    [](unsigned char ch) { return std::isalpha(ch) != 0; })) {
        const std::string prefix = parent_model + "-";
        for (const std::string& cand : order) {
            if (cand.rfind(prefix, 0) == 0) {
                parent_model = cand;
                break;
            }
        }
    }
    if (parent_effort.empty() && !parent_model.empty()) {
        const auto dit = default_efforts.find(parent_model);
        if (dit != default_efforts.end()) {
            parent_effort = clean_choice(dit->second);
        }
        if (parent_effort.empty() && harness == "muse" && parent_model.rfind("muse-", 0) == 0) {
            parent_effort = "high";
        }
    }

    std::map<std::string, std::map<std::string, std::uint32_t>> rows;
    std::set<std::string> seen_levels;
    const auto add_agent = [&](std::string_view raw_model, std::string_view raw_effort) {
        std::string model(raw_model);
        if (model == "default" && !order.empty()) model = order.front();
        std::string effort(raw_effort);
        if (!model.empty() && effort.empty()) {
            const auto dit = default_efforts.find(model);
            if (dit != default_efforts.end()) effort = dit->second;
        }
        const std::string name = model.empty() ? std::string(kUnknown) : short_agent_model_name(model);
        const std::string level = effort.empty() ? std::string(kUnknown) : effort;
        rows[name][level] += 1u;
        seen_levels.insert(level);
    };

    for (std::uint32_t i = 0; i < parents; ++i) {
        add_agent(parent_model, parent_effort);
    }
    for (std::uint32_t i = 0; i < child_count; ++i) {
        if (i < children.size()) {
            add_agent(children[i].model, children[i].effort);
        } else {
            add_agent(std::string{}, std::string{});
        }
    }

    static const char* const kEffortOrder[] = {"none", "minimal", "low", "medium", "high", "xhigh", "max"};
    std::vector<std::string> columns;
    bool any_known = false;
    for (const std::string& lv : seen_levels) {
        if (lv != kUnknown) {
            any_known = true;
            break;
        }
    }
    if (any_known) {
        for (const char* std_lv : kEffortOrder) {
            if (seen_levels.count(std_lv) > 0) columns.emplace_back(std_lv);
        }
        for (const std::string& lv : seen_levels) {
            if (lv == kUnknown) continue;
            if (std::find(columns.begin(), columns.end(), lv) == columns.end()) {
                columns.push_back(lv);
            }
        }
        if (seen_levels.count(std::string(kUnknown)) > 0) {
            columns.emplace_back(kUnknown);
        }
    }

    struct RowOut {
        std::string name;
        std::uint32_t count = 0;
        const std::map<std::string, std::uint32_t>* levels = nullptr;
    };
    std::vector<RowOut> sorted;
    sorted.reserve(rows.size());
    for (const auto& kv : rows) {
        std::uint32_t sum = 0;
        for (const auto& lk : kv.second) sum += lk.second;
        sorted.push_back(RowOut{kv.first, sum, &kv.second});
    }
    std::sort(sorted.begin(), sorted.end(), [](const RowOut& a, const RowOut& b) {
        if (a.count != b.count) return a.count > b.count;
        return a.name < b.name;
    });

    std::string out = "| Model | Agents";
    for (const std::string& col : columns) {
        out += " | " + col;
    }
    out += " |\n|:--|:-:";
    for (std::size_t i = 0; i < columns.size(); ++i) {
        out += "|:-:";
    }
    out += "|";
    for (const RowOut& r : sorted) {
        // v1 conversation.star _text escapes model names before rendering Markdown.
        out += "\n| ";
        for (char ch : r.name) {
            if (std::string_view("\\`*_[]<>").find(ch) != std::string_view::npos) out.push_back('\\');
            out.push_back(ch);
        }
        out += " | " + std::to_string(r.count);
        for (const std::string& col : columns) {
            const auto it = r.levels->find(col);
            out += " | ";
            if (it != r.levels->end() && it->second > 0u) out += std::to_string(it->second);
        }
        out += " |";
    }
    out += "\n| **Total** | ==**" + std::to_string(total) + "**==";
    for (const std::string& col : columns) {
        std::uint32_t col_sum = 0;
        for (const RowOut& r : sorted) {
            const auto it = r.levels->find(col);
            if (it != r.levels->end()) col_sum += it->second;
        }
        out += " | ";
        if (col_sum > 0u) out += "**" + std::to_string(col_sum) + "**";
    }
    out += " |";
    return out;
}

}  // namespace nexus::app::agents_table
