// An edit of the game's scripts that is refused: the last good version stays in use, the log says why once, and of the AIs
// only the one whose edit it was hears it, in the answer of its next nexus tool call (Glenn, 2026-12-05: "this goes to the AI
// who did the request only"; v1.0.80 docs/ui-configuration.md, "Changing the UI live": whoever applied the edit is told, and
// "a refusal no one applied is in the client log alone").
//
// v2 has no apply: a file saved is live. So an author is known only where all of it is sure: one AI, an edit its harness said
// was done, and this very version, every script that differs from the last good ones being, to the byte, what that AI's edits
// make of them. Anything else (a hand's edit, git's, a shell's, two AIs') is in the log alone.
#include "app/engine/engine.h"
#include "app/drivers/tool_link.h"

#include <filesystem>
#include <optional>
#include <string>
#include <system_error>

namespace nexus::app::engine {
namespace {

namespace fs = std::filesystem;
// What the edit makes of `text` (none: a file that was not there); none when it does not fit it.
std::optional<std::string> edited(const drivers::FileEdit& edit, std::optional<std::string> text) {
    if (edit.whole) return edit.whole;
    if (!text) return std::nullopt;
    for (const auto& part : edit.parts) {
        auto at = part.from.empty() ? std::string::npos : text->find(part.from);
        if (at == std::string::npos) return std::nullopt;
        do {
            text->replace(at, part.from.size(), part.to);
            at = text->find(part.from, at + part.to.size());
        } while (part.all && at != std::string::npos);
    }
    return text;
}

}  // namespace

void UnifiedServerEngine::script_edited(const std::string& ai, const drivers::FileEdit& edit) {
    if (!starlark_ || cfg_.game_root().empty()) return;
    std::error_code ec, root_ec;
    const std::string name = fs::weakly_canonical(edit.path, ec).lexically_relative(fs::weakly_canonical(cfg_.game_root(), root_ec)).generic_string();
    if (ec || root_ec || name.rfind("scripts/", 0) != 0) return;
    const auto trees = starlark_->game_trees();
    const auto before = scripts_edited_.find(name);
    const auto good = trees.in_use.find(name);
    const bool others = before != scripts_edited_.end() && before->second.ai != ai && !edit.whole;
    auto text = edited(edit, before != scripts_edited_.end() ? std::optional(before->second.text)
                             : good != trees.in_use.end()    ? std::optional(good->second)
                                                             : std::nullopt);
    scripts_edited_[name] = {text && !others ? ai : std::string(), text.value_or(std::string())};
    (void)reload_starlark_if_changed();     // now, so that a good edit is no part of the next one's version
}

void UnifiedServerEngine::tell_script_author(std::string& reply, const std::string& ai) {
    bool wrote = false;
    for (const auto& [name, by] : scripts_edited_) wrote = wrote || by.ai == ai;
    if (reply.empty() || !wrote) return;
    (void)reload_starlark_if_changed();
    const std::string why = starlark_last_error();
    // The very texts that were refused, not what the disk has by now.
    const auto trees = starlark_->game_trees();
    if (why.empty() || trees.in_use.empty() || trees.refused.empty()) return;
    for (const auto& [name, text] : trees.in_use)
        if (trees.refused.count(name) == 0) return;
    for (const auto& [name, text] : trees.refused) {
        const auto good = trees.in_use.find(name);
        if (good != trees.in_use.end() && good->second == text) continue;
        const auto by = scripts_edited_.find(name);
        if (by == scripts_edited_.end() || by->second.ai != ai || by->second.text != text) return;
    }
    if (script_fault_told_ && script_fault_told_->first == ai && script_fault_told_->second == trees.refused) return;
    if (drivers::join_tool_note(reply, "[nexus: your edit of nexus's scripts was refused and the last good version stays in use: " +
                                           why + ". Fix the edit.]")) {
        script_fault_told_.emplace(ai, trees.refused);
    }
}

}  // namespace nexus::app::engine
