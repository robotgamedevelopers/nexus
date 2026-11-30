// The window's problem line, per tab (models/ProblemLines.tla): why a prompt was not sent, or what failed, belongs to
// the tab it was written for, as that tab's session's errors do. The line drawn is the one of the tab showing; another
// tab's waits until its tab shows again, and is never drawn on another tab. No OS, no time, no Prax: src/view.h keeps
// one and src/view.cpp follows the tab showing each round.

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>

namespace nexus::sync {

constexpr std::size_t kNoProblemTab = SIZE_MAX;

struct ProblemLines {
    // The tab (Tab::id) whose problem the line drawn holds: the tab showing as of the last follow; kNoProblemTab
    // before the first.
    std::size_t tab = kNoProblemTab;
    // The other tabs' problems, by Tab::id, none empty.
    std::map<std::size_t, std::string> away;
};

// The tab `showing` shows now: `shown` (the line drawn) is put away under the tab that showed before, and the one put
// away for `showing`, if any, becomes `shown`. The first follow adopts what `shown` holds for `showing`.
void followProblem(std::string& shown, ProblemLines& lines, std::size_t showing);

// A problem written for tab `tab` (from outside the tab's own round: an upload that ended, say): `shown` when that tab
// is the one showing, otherwise put away for it. An empty `text` clears it.
void problemFor(std::string& shown, ProblemLines& lines, std::size_t tab, std::string text);

// The problems of the tabs `stands` no longer holds go with them.
void dropProblems(ProblemLines& lines, const std::function<bool(std::size_t)>& stands);

} // namespace nexus::sync
