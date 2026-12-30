#include "app/engine/window_actions.h"

#include "app/engine/engine.h"
#include "app/engine/window_sounds.h"

#include "app/engine/window_picker_actions.h"
#include "app/engine/window_secrets.h"
#include "app/engine/window_transcript_actions.h"

#include "app/engine/tab_layout.h"
#include "app/engine/text_scale.h"
#include "app/engine/url_opener.h"
#include "app/engine/window_terminals.h"
#include "app/starlark/json_lite.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <optional>
#include <utility>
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

// {"do": "archive_lit", "id"}: the archive this key asks for is of that session, lit in the menu, not of the one shown.
bool archive_lit(const WindowActionContext& c, const jl::JsonValue& action, std::string&) {
    c.shell.archive_lit_session(id_field(action, "id"));
    return true;
}

// {"do": "open_terminal", "directory"}: a new terminal on the server, in a tab of its own; without a directory its shell
// starts in the home directory.
bool open_terminal(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    const auto* directory = text_field(action, "directory");
    if (c.terminals == nullptr || !c.terminals->open(c.shell, directory != nullptr ? *directory : std::string(), c.now_s)) {
        why = "this window has no server to run one";
        return false;
    }
    return true;
}

// {"do": "close_terminal", "id", "keep_seconds", "keep_most"}: the tab goes, and its shell, kept that long for
// reopen_terminal with at most that many kept; without them it ends at once.
bool close_terminal(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    const auto count = [&](const char* name) {
        const auto value = number_field(action, name);
        return value ? static_cast<std::uint32_t>(std::clamp<std::int64_t>(*value, 0, UINT32_MAX)) : 0u;
    };
    if (c.terminals == nullptr ||
        !c.terminals->close(c.shell, id_field(action, "id"), count("keep_seconds"), count("keep_most"), c.now_s)) {
        why = "there is no such terminal's tab";
        return false;
    }
    return true;
}

// {"do": "reopen_terminal"}: the newest closed terminal whose shell is still kept; nothing when none is.
bool reopen_terminal(const WindowActionContext& c, const jl::JsonValue&, std::string&) {
    if (c.terminals != nullptr) c.terminals->reopen();
    return true;
}

// {"do": "hide_mode"}: hide mode on or off, on every tab.
bool hide_mode(const WindowActionContext& c, const jl::JsonValue&, std::string&) {
    c.shell.toggle_hide_mode();
    return true;
}

// {"do": "card_accept"}: Return on the card that is open, the secret dialog, the archive question or the logout
// question; nothing with none.
bool card_accept(const WindowActionContext& c, const jl::JsonValue&, std::string&) {
    if (c.shell.help_open()) return true;   // nothing to answer
    if (!c.shell.secret_dialog_covers() && !c.shell.archive_question_open() && !c.shell.logout_question_open()) {
        return true;
    }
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
    if (c.shell.vault_card_open()) {
        c.shell.set_vault_card(false);      // the engine closes the page with it, and wipes what it held
        if (c.engine != nullptr && c.engine->secrets() != nullptr) c.engine->secrets()->close_vault();
        return true;
    }
    if (!c.shell.secret_dialog_covers() && !c.shell.archive_question_open() && !c.shell.logout_question_open()) {
        return true;
    }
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
    if (!c.shell.client_lock().draws_content()) (void)c.shell.request_unlock(c.now_s);
    return true;
}

// {"do": "none"}: the input is the window's and does nothing (a held key's repeat); nothing under it gets it.
bool none(const WindowActionContext&, const jl::JsonValue&, std::string&) { return true; }

// The prompt's acts, on the session the active tab shows (scripts/views/window_prompt.star prompt_actions, which says
// when; app/engine/prompt_keys.cpp, which does them).
bool with_engine(const WindowActionContext& c, std::string& why) {
    if (c.engine == nullptr) why = "there is no window to act on";
    return c.engine != nullptr;
}

// {"do": "ask_logout"}: the logout question for this conversation's account, naming it (window_cards.star
// logout); nothing where there is no window to act on. The question's answer submits the sign-out to the server.
bool ask_logout(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    const auto* account = text_field(action, "account");
    if (account == nullptr || account->empty()) {
        why = "it needs the account";
        return false;
    }
    if (!with_engine(c, why)) return false;
    return c.engine->request_logout(*account, why);
}
// {"do": "prompt_key", "key"}: a press of one of the prompt's keys, by the game's name for it (window_prompt.star
// prompt_chords); the game is asked what it does, with the draft's words, which its state does not hold.
bool prompt_key(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    if (!with_engine(c, why)) return false;
    const auto* key = text_field(action, "key");
    if (key == nullptr || !c.engine->prompt_key(*key, c.now_s)) {
        why = "the prompt has no such key now";
        return false;
    }
    return true;
}
bool nudge(const WindowActionContext& c, const jl::JsonValue&, std::string& why) {
    if (!with_engine(c, why)) return false;
    c.engine->nudge_shown();
    return true;
}
// {"do": "sign_in"}: the shown session's account is signed in: its page opens, or the notice under the conversation says why not.
bool sign_in(const WindowActionContext& c, const jl::JsonValue&, std::string& why) {
    if (!with_engine(c, why)) return false;
    c.engine->sign_in_shown();
    return true;
}
bool hold(const WindowActionContext& c, const jl::JsonValue&, std::string& why) {
    if (!with_engine(c, why)) return false;
    c.engine->hold_draft();
    return true;
}
// {"do": "release", "interrupt"}: the held text and the draft are sent; with `interrupt` the AI is woken to read them.
bool release(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    if (!with_engine(c, why)) return false;
    const auto& object = *action.as_object();
    const auto found = object.find("interrupt");
    c.engine->submit_active_draft(found != object.end() && found->second == jl::JsonValue(true));
    return true;
}
// {"do": "send_draft", "after_files"}: the draft alone; with `after_files`, after a message whose files are on their way.
bool send_draft(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    if (!with_engine(c, why)) return false;
    const auto& object = *action.as_object();
    const auto found = object.find("after_files");
    c.engine->send_draft(found != object.end() && found->second == jl::JsonValue(true));
    return true;
}
bool take_queue(const WindowActionContext& c, const jl::JsonValue&, std::string& why) {
    if (!with_engine(c, why)) return false;
    c.engine->take_queue();
    return true;
}
bool clear_prompt(const WindowActionContext& c, const jl::JsonValue&, std::string& why) {
    if (!with_engine(c, why)) return false;
    c.engine->clear_prompt();
    return true;
}
// {"do": "clear_draft"}: what is typed goes, as a command that ran in the window does; what is held above it stays.
bool clear_draft(const WindowActionContext& c, const jl::JsonValue&, std::string& why) {
    if (!with_engine(c, why)) return false;
    c.engine->clear_draft();
    return true;
}
// {"do": "clear_composer"}: Command-Backspace. The draft, what is held, and the files above the prompt go. A message
// already on its way stays, and a goal the AI is working at is stopped.
bool clear_composer(const WindowActionContext& c, const jl::JsonValue&, std::string& why) {
    if (!with_engine(c, why)) return false;
    c.engine->clear_composer(c.now_s);
    return true;
}
// {"do": "prompt_notice", "text"}: one line for the person; what he typed stays.
bool prompt_notice(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    if (!with_engine(c, why)) return false;
    const auto* text = text_field(action, "text");
    if (text == nullptr || text->empty()) {
        why = "it needs a text";
        return false;
    }
    c.engine->prompt_notice(*text);
    return true;
}

// {"do": "prompt_cut", "given", "kept"}: of what was typed or pasted, the bytes; what was left out is said under the
// conversation until the draft changes (window_transcript.star foot).
bool prompt_cut(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    const auto given = number_field(action, "given"), kept = number_field(action, "kept");
    if (!given || !kept || *kept < 0 || *given <= *kept) {
        why = "it needs how many bytes were given, and how many of them kept";
        return false;
    }
    const auto* tab = c.shell.tab_strip().active_tab();
    if (tab == nullptr || tab->group != window::TabGroup::Ai || !c.shell.client_lock().draws_content()) {
        why = "no conversation is shown";
        return false;
    }
    c.shell.prompt_was_cut(tab->session_id, static_cast<std::size_t>(*given), static_cast<std::size_t>(*kept));
    return true;
}

// {"do": "hide_window"}: the overlay hides, and a browse through the prompt's history ends, its text staying the draft
// (v1.0.80 src/view.cpp:10436). A window that is no overlay stays.
bool hide_window(const WindowActionContext& c, const jl::JsonValue&, std::string&) {
    c.shell.end_prompt_history();
    if (c.engine != nullptr) c.engine->overlay().hide();
    return true;
}

// {"do": "restart_window"} and {"do": "quit_window"}: this window alone, never the server or an AI's session (v1.0.80
// src/client_restart.h, and src/main.cpp view.quit).
bool ask_client(const WindowActionContext& c, client_channel::Request request) {
    if (c.engine != nullptr) c.engine->ask_client(request);
    return true;
}
bool restart_window(const WindowActionContext& c, const jl::JsonValue&, std::string&) {
    return ask_client(c, client_channel::Request::restart);
}
bool quit_window(const WindowActionContext& c, const jl::JsonValue&, std::string&) {
    return ask_client(c, client_channel::Request::quit);
}

// {"do": "sound", "cue"}: a cue of the layer's `sounds` (app/engine/window_sounds.h).
bool sound(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    const auto* cue = text_field(action, "cue");
    if (cue == nullptr) {
        why = "it needs the cue's name";
        return false;
    }
    return c.engine == nullptr || c.engine->sounds().play(*cue, why);
}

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
    bool while_locked = false;
};

// One line an action.
constexpr Action kActions[] = {
    {"select_tab", select_tab},
    {"move_tab", move_tab},
    {"scroll_transcript", scroll_transcript},
    {"find", find_in_transcript},
    {"copy_selection", copy_selection},
    {"copy_message", copy_message},
    {"transcript_selected", transcript_selected},
    {"quote", quote_clip},
    {"attach_text", attach_text},
    {"image_not_copied", image_not_copied},
    {"menu_shown", menu_shown},
    {"menu_hidden", menu_hidden},
    {"select_session", select_session},
    {"archive_lit", archive_lit},
    {"reload_dashboard", reload_dashboard},
    {"open_link", open_link},
    {"arrange_tabs", arrange},
    {"zoom", zoom},
    {"hide_mode", hide_mode},
    {"picker_open", picker_open},
    {"picker_point", picker_point},
    {"picker_close", picker_close},
    {"enter_command", enter_command},
    {"command_ran", command_ran},
    {"load_session", load_session},
    {"new_session", new_session},
    {"close_session", close_session},
    {"set_account", set_account},
    {"vault_open", vault_open},
    {"vault_point", vault_point},
    {"hide_window", hide_window, true},
    {"restart_window", restart_window},
    {"quit_window", quit_window},
    {"none", none, true},
    {"show_help", show_help},
    {"card_accept", card_accept},
    {"card_dismiss", card_dismiss},
    {"ask_logout", ask_logout},
    {"ask_unlock", ask_unlock, true},
    {"sound", sound},
    {"prompt_key", prompt_key},
    {"nudge", nudge},
    {"sign_in", sign_in},
    {"hold", hold},
    {"release", release},
    {"send_draft", send_draft},
    {"take_queue", take_queue},
    {"clear_prompt", clear_prompt},
    {"clear_draft", clear_draft},
    {"clear_composer", clear_composer},
    {"prompt_notice", prompt_notice},
    {"prompt_cut", prompt_cut},
    {"open_terminal", open_terminal},
    {"close_terminal", close_terminal},
    {"reopen_terminal", reopen_terminal},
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
    const bool locked = !context.shell.client_lock().draws_content();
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
    // Of the cues asked for at once the voice plays the newest: the others are let go before they cost anything.
    std::size_t last_sound = list->size();
    for (std::size_t i = 0; i < list->size(); ++i) {
        const auto* name = text_field((*list)[i], "do");
        if (name != nullptr && *name == "sound") last_sound = i;
    }
    for (const auto& item : *list) {
        const auto* name = text_field(item, "do");
        const auto* action = name != nullptr ? find_action(*name) : nullptr;
        if (action == nullptr) {
            result.refused.push_back("no window action is named '" + (name != nullptr ? *name : std::string()) + "'");
            continue;
        }
        if (action->run == sound && &item != list->data() + last_sound) {
            ++result.done;
            continue;
        }
        if (locked && !action->while_locked) {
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
