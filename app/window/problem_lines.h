// The window's own line, per tab: why a prompt was not sent, what is wrong with a command, what failed (v1.0.80:
// src/sync/problem_lines.h, src/view.h `problem`; models/ProblemLines.tla). It belongs to the tab it was written for: it is
// never drawn under another, and waits until its own shows again.
//
// It goes at the person's next key in that tab, before the key is handled, so that one the key itself writes still shows
// (v1.0.80: src/frame_host.cpp route; Glenn, 2026-12-01: notices never stick). Nothing else takes it away: a command that
// waited for an upload goes by itself, right behind the line that says the upload failed.
#pragma once

#include <cstdint>
#include <iterator>
#include <map>
#include <string>
#include <utility>

namespace nexus::app::window {

class ProblemLines {
public:
    void write(std::uint64_t tab, std::string text) { lines_[tab] = std::move(text); }
    void person_acted(std::uint64_t tab) { lines_.erase(tab); }

    // The line of a tab that no longer stands goes with it.
    template <class Stands>
    void keep(const Stands& stands) {
        for (auto it = lines_.begin(); it != lines_.end();) it = stands(it->first) ? std::next(it) : lines_.erase(it);
    }

    // Empty for none.
    const std::string& of(std::uint64_t tab) const noexcept {
        static const std::string kNone;
        const auto at = lines_.find(tab);
        return at == lines_.end() ? kNone : at->second;
    }

private:
    std::map<std::uint64_t, std::string> lines_;
};

}  // namespace nexus::app::window
