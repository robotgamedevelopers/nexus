#include "sync/problem_lines.h"

#include <utility>

namespace nexus::sync {

void followProblem(std::string& shown, ProblemLines& lines, std::size_t showing) {
    if (showing == lines.tab) return;
    if (lines.tab != kNoProblemTab) {
        if (!shown.empty()) lines.away[lines.tab] = std::move(shown);
        shown.clear();
        if (const auto it = lines.away.find(showing); it != lines.away.end()) {
            shown = std::move(it->second);
            lines.away.erase(it);
        }
    }
    lines.tab = showing;
}

void problemFor(std::string& shown, ProblemLines& lines, std::size_t tab, std::string text) {
    if (tab == lines.tab) shown = std::move(text);
    else if (text.empty()) lines.away.erase(tab);
    else lines.away[tab] = std::move(text);
}

void dropProblems(ProblemLines& lines, const std::function<bool(std::size_t)>& stands) {
    std::erase_if(lines.away, [&](const auto& away) { return !stands(away.first); });
}

} // namespace nexus::sync
