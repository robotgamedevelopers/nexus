#include "terminal_history.h"

#include <algorithm>
#include <memory>
#include <string>

namespace nexus::app::terminals {

void KeptLines::follow(const TerminalScreen& screen) {
    const auto now = screen.history();
    bool changed = false;
    if (now.first != first_) {
        const std::uint64_t gone = now.first > first_ ? now.first - first_ : kept_.size();
        kept_.erase(kept_.begin(),
                    kept_.begin() + static_cast<std::ptrdiff_t>(std::min<std::uint64_t>(gone, kept_.size())));
        first_ = now.first;
        changed = true;
    }
    // A number taken back may since have been given to another line: only the revision tells.
    while (!kept_.empty() &&
           (kept_.size() > now.count ||
            kept_.back().first != screen.history_revision(static_cast<std::uint32_t>(kept_.size() - 1)))) {
        kept_.pop_back();
        changed = true;
    }
    while (kept_.size() < now.count) {
        const auto at = static_cast<std::uint32_t>(kept_.size());
        kept_.emplace_back(screen.history_revision(at), std::make_shared<const std::string>(screen.history_row(at)));
        changed = true;
    }
    if (!changed) return;
    auto lines = std::make_shared<std::vector<LineRef>>();
    lines->reserve(kept_.size());
    for (const auto& [revision, line] : kept_) lines->push_back(line);
    shared_ = std::move(lines);
}

}  // namespace nexus::app::terminals
