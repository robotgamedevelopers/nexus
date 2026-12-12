// The touch forms of keys that open or change something (docs/policy.md "Touch forms of the keys"): on a touch screen
// with no keyboard, Command-H's hide mode and Command-M's and Command-E's model and effort pickers are rows of the
// session and account menus, and run what the key runs. A row's action names the key's window command; the shortcut it runs is the
// one the client policy binds to the key (policy/rules/client/window.star), found among the window's bindings, so a
// row does exactly what its key does, and is offered only while that key is bound. Pure: no Prax, no window.
#pragma once

#include <algorithm>
#include <optional>
#include <string_view>
#include <vector>

#include "window_app.h"

namespace nexus {

// A row's action, and the window command (with its argument) of the key it stands for.
struct TouchKey {
    std::string_view action;    // AccountMenuRow::action
    WindowCommand command;
    std::string_view type;      // the command's argument, as the policy binds it
};

// Command-H, Command-M and Command-E, in the order the menu shows them.
inline constexpr TouchKey kTouchMenuKeys[] = {
    {"hide_mode", WindowCommand::HideMode, ""},
    {"picker:model", WindowCommand::AccountAction, "picker:model"},
    {"picker:effort", WindowCommand::AccountAction, "picker:effort"},
};

// The shortcut a touch row with `action` runs: the binding the policy gives the row's key now; none for an action
// that is not a row's, or while no key is bound to it (a fork that unbinds the key takes its row away too).
inline std::optional<Shortcut> touchShortcut(const std::vector<Shortcut>& bindings, std::string_view action) {
    const auto row = std::find_if(std::begin(kTouchMenuKeys), std::end(kTouchMenuKeys),
                                  [&](const TouchKey& k) { return k.action == action; });
    if (row == std::end(kTouchMenuKeys)) return std::nullopt;
    const auto bound = std::find_if(bindings.begin(), bindings.end(), [&](const Shortcut& s) {
        return s.command == row->command && s.type == row->type;
    });
    if (bound == bindings.end()) return std::nullopt;
    return *bound;
}

} // namespace nexus
