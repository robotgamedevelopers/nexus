#include "app/engine/window_actions.h"

#include "app/engine/tab_layout.h"
#include "app/engine/text_scale.h"
#include "app/engine/url_opener.h"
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
std::uint64_t id_of(const std::string& text) {
    std::uint64_t value = 0;
    const auto* end = text.data() + text.size();
    const auto read = std::from_chars(text.data(), end, value);
    return read.ec == std::errc{} && read.ptr == end ? value : 0;
}

std::uint64_t id_field(const jl::JsonValue& action, const char* name) {
    const auto* text = text_field(action, name);
    return text != nullptr ? id_of(*text) : 0;
}

// {"do": "select_tab", "id"}
bool select_tab(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    const std::uint64_t id = id_field(action, "id");
    // The dashboard that shows, chosen again, goes back to its own address (v1.0.80: src/view.cpp select).
    const auto* shown = c.shell.tab_strip().active_tab();
    if (id != 0 && shown != nullptr && shown->tab_id == id && shown->group == window::TabGroup::Dashboard) {
        ++c.shell.dashboard_page().home;
    }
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

// {"do": "arrange_tabs", "tabs": [[id, group], ...]}: every tab, in the person's order, each with the group of
// tab_groups it was moved to, "" for its own.
// Which group takes a tab is the game's to say (scripts/views/window_layout.star).
bool arrange(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    const auto& object = *action.as_object();
    const auto list = object.find("tabs");
    const auto* tabs = list != object.end() ? list->second.as_array() : nullptr;
    std::vector<std::pair<std::uint64_t, std::string>> rows;
    for (std::size_t i = 0; tabs != nullptr && i < tabs->size(); ++i) {
        const auto* row = (*tabs)[i].as_array();
        const auto* id = row != nullptr && row->size() == 2 ? (*row)[0].as_string() : nullptr;
        const auto* group = id != nullptr ? (*row)[1].as_string() : nullptr;
        rows.emplace_back(group != nullptr ? id_of(*id) : 0, group != nullptr ? *group : std::string());
    }
    if (!arrange_tabs(c.shell.tab_strip(), c.shell.tab_places(), rows)) {
        why = "it needs every tab once, each with a group or none";
        return false;
    }
    return true;
}

// {"do": "open_session_menu"}: the active tab's, where it has two sessions or more; nothing otherwise.
bool open_session_menu(const WindowActionContext& c, const jl::JsonValue&, std::string&) {
    (void)c.shell.click_active_tab(c.now_s);
    return true;
}

// {"do": "hide_mode"}: hide mode on or off, on every tab.
bool hide_mode(const WindowActionContext& c, const jl::JsonValue&, std::string&) {
    c.shell.toggle_hide_mode();
    return true;
}

// {"do": "none"}: the input is the window's and does nothing (a held key's repeat); nothing under it gets it.
bool none(const WindowActionContext&, const jl::JsonValue&, std::string&) { return true; }

// {"do": "reload_dashboard"}: the dashboard that shows is fetched again.
bool reload_dashboard(const WindowActionContext& c, const jl::JsonValue&, std::string& why) {
    const auto* shown = c.shell.tab_strip().active_tab();
    if (shown == nullptr || shown->group != window::TabGroup::Dashboard) {
        why = "no dashboard shows";
        return false;
    }
    ++c.shell.dashboard_page().reload;
    return true;
}

// {"do": "zoom", "steps"}: the text scale, in whole steps from 1; the game says how far they go.
bool zoom(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    const auto steps = number_field(action, "steps");
    if (!steps || *steps > kMaxTextSteps || *steps < -kMaxTextSteps) {
        why = "it needs a whole number of steps";
        return false;
    }
    c.shell.text_steps() = static_cast<int>(*steps);
    return true;
}

// {"do": "open_link", "url"}: in the system's browser. Never while the window is locked (v1.0.80: src/window_lock.h
// openUnlessLocked): no input reaches the game then, but a page's click may have been on its way.
bool open_link(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    const auto* url = text_field(action, "url");
    if (url == nullptr || !web_link(*url)) {
        why = "it is not a web address";   // not said which: it may hold anything
        return false;
    }
    if (!c.shell.client_lock().draws_content()) {
        why = "the window is locked";
        return false;
    }
    if (c.open_url == nullptr || !*c.open_url) {
        why = "this window has no browser to give it to";
        return false;
    }
    if (!(*c.open_url)(*url)) {
        why = "the system could not open it";
        return false;
    }
    return true;
}

using ActionFn = bool (*)(const WindowActionContext&, const jl::JsonValue&, std::string& why);
struct Action {
    std::string_view name;
    ActionFn run;
};

// One line an action.
constexpr Action kActions[] = {
    {"select_tab", select_tab},
    {"move_tab", move_tab},
    {"arrange_tabs", arrange},
    {"open_session_menu", open_session_menu},
    {"reload_dashboard", reload_dashboard},
    {"open_link", open_link},
    {"zoom", zoom},
    {"hide_mode", hide_mode},
    {"none", none},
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
