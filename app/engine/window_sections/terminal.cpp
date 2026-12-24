#include "app/engine/window_state.h"
#include "app/engine/window_terminals.h"
#include "app/starlark/json_lite.h"

namespace nexus::app::engine::window_sections {

// What a terminal's tab has to say in words, as codes: why it shows no shell, and how its shell ended. Its screen is not
// here: its element reads that (WindowFacts::terminal).
std::string terminal(const WindowStateInput& in) {
    namespace jl = nexus::starlark::detail;
    const std::uint64_t before = in.terminals != nullptr ? in.terminals->shown_before(in.shell) : 0;
    std::string out = std::string("{\"served\":") + (in.terminals != nullptr && in.terminals->served() ? "true" : "false") +
                      ",\"before\":\"" + (before != 0 ? std::to_string(before) : std::string()) + "\",\"tabs\":{";
    if (in.terminals != nullptr) {
        bool first = true;
        for (const auto& [id, t] : in.terminals->tabs()) {
            out += first ? "" : ",";
            first = false;
            out += "\"" + std::to_string(id) + "\":{\"problem\":" + jl::json_escape(t.problem) +
                   ",\"ended\":" + jl::json_escape(t.view ? t.view->ended : std::string()) + "}";
        }
    }
    return out + "}}";
}

}  // namespace nexus::app::engine::window_sections
