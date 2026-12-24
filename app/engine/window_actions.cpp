#include "app/engine/window_actions.h"

#include "app/starlark/json_lite.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <optional>
#include <variant>

namespace nexus::app::engine {

namespace {

namespace jl = nexus::starlark::detail;

const std::string* text_field(const jl::JsonValue& action, const char* name) {
    const auto* object = action.as_object();
    if (object == nullptr) return nullptr;
    const auto found = object->find(name);
    return found == object->end() ? nullptr : found->second.as_string();
}

std::optional<std::int64_t> number_field(const jl::JsonValue& action, const char* name) {
    const auto* object = action.as_object();
    if (object == nullptr) return std::nullopt;
    const auto found = object->find(name);
    if (found == object->end()) return std::nullopt;
    if (const auto* i = std::get_if<std::int64_t>(&found->second.data)) return *i;
    return std::nullopt;
}

// A tab's or a session's id, as the state writes it: a decimal number in a string. 0 for anything else.
std::uint64_t id_field(const jl::JsonValue& action, const char* name) {
    const auto* text = text_field(action, name);
    if (text == nullptr) return 0;
    std::uint64_t value = 0;
    const auto* end = text->data() + text->size();
    const auto read = std::from_chars(text->data(), end, value);
    return read.ec == std::errc{} && read.ptr == end ? value : 0;
}

// {"do": "select_tab", "id"}
bool select_tab(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    const std::uint64_t id = id_field(action, "id");
    if (id == 0 || !c.shell.select_tab(id, c.now_s).is_ok()) {
        why = "there is no such tab";
        return false;
    }
    return true;
}

// {"do": "move_tab", "id", "to", "strip", "select"}: a tab dragged to place `to` of its strip, counted without it;
// `strip` is the strip's tabs in the state's order. Once moved it is selected, where "select" is true; a move refused
// selects nothing. A move out of the tab's group (dashboards, AIs, terminals) is refused, as v1's strips
// are one a group (v1.0.80 src/view.cpp strips, "Every contiguous group has its own strip").
bool move_tab(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    const std::uint64_t id = id_field(action, "id");
    const auto place = number_field(action, "to");
    const auto& object = *action.as_object();
    const auto list = object.find("strip");
    const auto* names = list != object.end() ? list->second.as_array() : nullptr;
    const auto& tabs = c.shell.tab_strip().tabs();
    std::vector<std::uint64_t> order;   // the window's order without the moved tab
    std::optional<window::TabGroup> group;
    for (const auto& tab : tabs) {
        if (tab.tab_id == id) {
            group = tab.group;
        } else {
            order.push_back(tab.tab_id);
        }
    }
    std::vector<std::uint64_t> strip;   // the strip's tabs without the moved one
    if (names != nullptr) {
        for (const auto& name : *names) {
            const auto* text = name.as_string();
            std::uint64_t other = 0;
            if (text != nullptr) (void)std::from_chars(text->data(), text->data() + text->size(), other);
            if (other != id) strip.push_back(other);
        }
    }
    if (id == 0 || !group || !place || *place < 0 || static_cast<std::size_t>(*place) > strip.size()) {
        why = "it needs a tab's id, its strip and a place in it";
        return false;
    }
    const auto to = static_cast<std::size_t>(*place);
    const auto group_of = [&tabs](std::uint64_t t) -> std::optional<window::TabGroup> {
        for (const auto& tab : tabs) {
            if (tab.tab_id == t) return tab.group;
        }
        return std::nullopt;
    };
    const auto at = [&order](std::uint64_t t) {
        return static_cast<std::size_t>(std::find(order.begin(), order.end(), t) - order.begin());
    };
    // The slot is between the strip's tab before it and the one after it; the tab keeps its group with either.
    const bool with_before = to > 0 && group_of(strip[to - 1]) == group;
    const bool with_after = to < strip.size() && group_of(strip[to]) == group;
    const std::size_t index = with_after ? at(strip[to]) : with_before ? at(strip[to - 1]) + 1 : order.size() + 1;
    if (index > order.size() || !c.shell.tab_strip().move_tab(id, index).is_ok()) {
        why = "a tab stays in its group";
        return false;
    }
    const auto select = object.find("select");
    const auto* wanted = select != object.end() ? std::get_if<bool>(&select->second.data) : nullptr;
    if (wanted != nullptr && *wanted) (void)c.shell.select_tab(id, c.now_s);
    return true;
}

// {"do": "menu_shown"}: the active tab's session menu shows, so the prompt under it has no caret and takes no text.
bool menu_shown(const WindowActionContext& c, const jl::JsonValue&, std::string& why) {
    if (c.shell.open_tab_menu(c.shell.tab_strip().active_tab_id(), window::TabMenuKind::SessionMenu).is_ok()) return true;
    why = "no tab is selected";
    return false;
}

// {"do": "menu_hidden"}: it no longer does.
bool menu_hidden(const WindowActionContext& c, const jl::JsonValue&, std::string&) {
    if (c.shell.active_tab_menu() == window::TabMenuKind::SessionMenu) c.shell.close_tab_menu();
    return true;
}

// {"do": "select_session", "id"}: the active tab shows that session of its AI's.
bool select_session(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    const std::uint64_t id = id_field(action, "id");
    if (id != 0 && c.shell.select_session(c.shell.tab_strip().active_tab_id(), id, c.now_s).is_ok()) return true;
    why = "the tab has no such session";
    return false;
}

// {"do": "sound", "cue"}: a cue by its name in the settings' `sounds`. The hand-drawn window's synthesizer has the step
// alone of those asked for so far; the shipped menu_close is silent. Piece W5 plays every cue from here.
bool sound(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    const auto* cue = text_field(action, "cue");
    if (cue == nullptr) {
        why = "it needs a cue";
        return false;
    }
    if (*cue == "step" || *cue == "session_menu_open") {
        (void)c.shell.audio().play(window::CueSlot::Step, c.shell.client_lock().draws_content(), c.now_s);
    }
    return true;
}

// {"do": "archive_lit", "id"}: the archive this key asks for is of that session, lit in the menu, not of the one shown.
bool archive_lit(const WindowActionContext& c, const jl::JsonValue& action, std::string&) {
    c.shell.archive_lit_session(id_field(action, "id"));
    return true;
}

// {"do": "hide_mode"}: hide mode on or off, on every tab.
bool hide_mode(const WindowActionContext& c, const jl::JsonValue&, std::string&) {
    c.shell.toggle_hide_mode();
    return true;
}

// {"do": "card_accept"}: Return on the card that is open, the secret dialog or the archive question; nothing with none.
bool card_accept(const WindowActionContext& c, const jl::JsonValue&, std::string&) {
    if (c.shell.help_open()) return true;   // nothing to answer
    if (!c.shell.secret_dialog_covers() && !c.shell.archive_question_open()) return true;
    window::KeyEvent key;
    key.key = window::KeyCode::Enter;
    (void)c.shell.key_press(key, c.now_s);
    return true;
}

// {"do": "card_dismiss"}: Escape on it, or a press outside it: the request is cancelled, the question answered no.
bool card_dismiss(const WindowActionContext& c, const jl::JsonValue&, std::string&) {
    if (c.shell.help_open()) {
        c.shell.set_help(false);
        return true;
    }
    if (!c.shell.secret_dialog_covers() && !c.shell.archive_question_open()) return true;
    window::KeyEvent key;
    key.key = window::KeyCode::Escape;
    (void)c.shell.key_press(key, c.now_s);
    return true;
}

// {"do": "show_help"}: /help's sheet over the window.
bool show_help(const WindowActionContext& c, const jl::JsonValue&, std::string&) {
    c.shell.set_help(true);
    return true;
}

// {"do": "ask_unlock"}: asks the system for the person's own unlock (Touch ID, the login password). It unlocks nothing:
// only the system's grant does, and nothing here can stand in for it.
bool ask_unlock(const WindowActionContext& c, const jl::JsonValue&, std::string&) {
    if (c.locked) (void)c.shell.request_unlock(c.now_s);
    return true;
}

// {"do": "none"}: the input is the window's and does nothing (a held key's repeat); nothing under it gets it.
bool none(const WindowActionContext&, const jl::JsonValue&, std::string&) { return true; }

using ActionFn = bool (*)(const WindowActionContext&, const jl::JsonValue&, std::string& why);
struct Action {
    std::string_view name;
    ActionFn run;
    bool while_locked = false;
};

// One line an action.
constexpr Action kActions[] = {
    {"select_tab", select_tab},
    {"move_tab", move_tab},
    {"menu_shown", menu_shown},
    {"menu_hidden", menu_hidden},
    {"select_session", select_session},
    {"archive_lit", archive_lit},
    {"sound", sound},
    {"hide_mode", hide_mode},
    {"show_help", show_help},
    {"card_accept", card_accept},
    {"card_dismiss", card_dismiss},
    {"ask_unlock", ask_unlock, true},
    {"none", none, true},
};

const Action* find_action(std::string_view name) {
    for (const auto& action : kActions) {
        if (action.name == name) return &action;
    }
    return nullptr;
}

}  // namespace

bool window_action_known(std::string_view name) { return find_action(name) != nullptr; }

WindowActionResult run_window_actions(const WindowActionContext& context, std::string_view actions_json) {
    WindowActionResult result;
    jl::JsonValue value;
    std::string error;
    if (!jl::parse_json(actions_json, value, error)) {
        result.refused.push_back("the game's actions are not JSON: " + error);
        return result;
    }
    if (std::holds_alternative<std::nullptr_t>(value.data)) return result;
    const auto* list = value.as_array();
    if (list == nullptr) {
        result.refused.push_back("the game's event returned no list of actions");
        return result;
    }
    result.asked = list->size();
    for (const auto& item : *list) {
        const auto* name = text_field(item, "do");
        const auto* action = name != nullptr ? find_action(*name) : nullptr;
        if (action == nullptr) {
            result.refused.push_back("no window action is named '" + (name != nullptr ? *name : std::string()) + "'");
            continue;
        }
        if (context.locked && !action->while_locked) {
            result.refused.push_back("window action " + *name + ": the window is locked");
            continue;
        }
        std::string why;
        if (action->run(context, item, why)) {
            ++result.done;
        } else {
            result.refused.push_back("window action " + *name + ": " + why);
        }
    }
    return result;
}

}  // namespace nexus::app::engine
