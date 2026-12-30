#include "file_edit.h"

namespace nexus::app::drivers {

std::optional<FileEdit> claude_file_edit(std::string_view tool, const JsonValue* input) {
    if (input == nullptr || (tool != "Edit" && tool != "MultiEdit" && tool != "Write")) return std::nullopt;
    FileEdit edit;
    edit.path = input->get_str("file_path").value_or("");
    constexpr std::string_view kScript = ".star";
    if (edit.path.size() < kScript.size() || edit.path.compare(edit.path.size() - kScript.size(), kScript.size(), kScript) != 0) return std::nullopt;
    if (tool == "Write") {
        edit.whole = input->get_str("content");
        return edit.whole ? std::optional(std::move(edit)) : std::nullopt;
    }
    const auto part = [&](const JsonValue& of) {
        const auto from = of.get_str("old_string"), to = of.get_str("new_string");
        if (from && to) edit.parts.push_back({*from, *to, of.get_bool("replace_all").value_or(false)});
        return from && to;
    };
    if (tool == "Edit") return part(*input) ? std::optional(std::move(edit)) : std::nullopt;
    const JsonValue* edits = input->get("edits");
    if (edits == nullptr || !edits->as_array() || edits->as_array()->empty()) return std::nullopt;
    for (const auto& one : *edits->as_array())
        if (!part(one)) return std::nullopt;
    return edit;
}

}  // namespace nexus::app::drivers
