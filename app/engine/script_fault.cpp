// An edit of the game's scripts that is refused: the last good version stays in use, the log says why once, and of the AIs
// only the one whose edit it was hears it, in the answer of its next nexus tool call (Glenn, 2026-12-05: "this goes to the AI
// who did the request only"; v1.0.80 docs/ui-configuration.md, "Changing the UI live": whoever applied the edit is told, and
// "a refusal no one applied is in the client log alone").
//
// v2 has no apply: a file saved is live. So the author is the AI whose own edit tool wrote a script since the scripts were
// last good, as its harness reported the call. A refusal that no such edit explains (the person's, git's, a shell command's)
// is in the log alone.
#include "app/engine/engine.h"
#include "app/drivers/tool_link.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace nexus::app::engine {
namespace {

namespace fs = std::filesystem;

// The script a tool line of the transcript wrote ("Edit: <path>"), as the game names it ("scripts/views/window.star").
std::string script_written(const std::string& line, const fs::path& root) {
    for (const std::string_view tool : {"Edit: ", "MultiEdit: ", "Write: "}) {
        if (line.rfind(tool, 0) != 0) continue;
        const fs::path file = line.substr(tool.size());
        if (!file.is_absolute() || file.extension() != ".star") return {};
        std::error_code ec;
        const std::string name = fs::weakly_canonical(file, ec).lexically_relative(root).generic_string();
        return !ec && name.rfind("scripts/", 0) == 0 ? name : std::string();
    }
    return {};
}

}  // namespace

std::vector<std::string> UnifiedServerEngine::scripts_written_by(const drivers::SessionSnapshot& snap) const {
    std::error_code ec;
    const fs::path root = fs::weakly_canonical(cfg_.game_root(), ec);
    std::vector<std::string> names;
    if (ec) return names;
    const auto good = scripts_good_at_.find(snap.config.session_id);
    std::size_t at = good != scripts_good_at_.end() && good->second <= snap.transcript.size() ? good->second : 0;
    // An edit is often a turn's last act, and the next call the first of the next turn. An older one is not looked for.
    for (; at < snap.transcript.size(); ++at) {
        const auto& item = snap.transcript[at];
        if (item.kind != drivers::SessionSnapshot::TranscriptItem::Kind::Tool || item.turn + 1 < snap.open_turn) continue;
        if (auto name = script_written(item.text, root); !name.empty()) names.push_back(std::move(name));
    }
    return names;
}

void UnifiedServerEngine::tell_script_author(std::string& reply, const std::string& ai, const std::string& sid) {
    if (reply.empty() || !starlark_ || !drivers_ || cfg_.game_root().empty()) return;
    const auto* snap = drivers_->session(sid);
    if (snap == nullptr) return;
    const auto wrote = scripts_written_by(*snap);
    if (wrote.empty()) return;
    (void)reload_starlark_if_changed();
    const std::string why = starlark_last_error();
    if (why.empty()) {
        for (const auto& id : drivers_->session_ids()) scripts_good_at_[id] = drivers_->session(id)->transcript.size();
        script_fault_told_.clear();
        return;
    }
    if (const auto told = script_fault_told_.find(ai); told != script_fault_told_.end() && told->second == why) return;
    const bool named = std::any_of(wrote.begin(), wrote.end(), [&](const auto& name) { return why.find(name) != std::string::npos; });
    if (!named) {   // a script of another's that this one's edit broke, unless another AI wrote one too
        for (const auto& id : drivers_->session_ids()) {
            const auto* other = drivers_->session(id);
            if (other->config.ai_name != ai && !scripts_written_by(*other).empty()) return;
        }
    }
    if (drivers::join_tool_note(reply, "[nexus: your edit of nexus's scripts was refused and the last good version stays in use: " +
                                           why + ". Fix the edit.]")) {
        script_fault_told_[ai] = why;
    }
}

}  // namespace nexus::app::engine
