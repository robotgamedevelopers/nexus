#include "window_app.h"

#include <algorithm>
#include <cmath>
#include <charconv>
#include <cstdio>
#include <chrono>
#include <future>
#include <memory>
#include <mutex>
#include <set>
#include <string_view>

#include "help_sheet.h"
#include "pr/json.h"
#include "style.h"
#include "sync/dashboards.h"

namespace nexus {
namespace {
using Index = PrJsonValueIndex;

std::string_view stringAt(const PrJson* doc, Index i) {
    const auto s = prJsonString(doc, i);
    return s.data ? std::string_view(s.data, s.size) : std::string_view();
}

bool chord(std::string_view name, PrAppKey& key, PrAppModifierFlags& modifiers) {
    while (name.size() > 1 && name.find('+') != name.npos) {
        const auto n = name.find('+');
        const auto mod = name.substr(0, n);
        if (mod == "Command") modifiers |= style::kCommand;
        else if (mod == "Shift") modifiers |= PrAppModifierFlag_Shift;
        else if (mod == "Control") modifiers |= PrAppModifierFlag_Control;
        else if (mod == "Alt") modifiers |= PrAppModifierFlag_Alt;
        else if (mod == "Super") modifiers |= PrAppModifierFlag_Super;
        // Option by key position, as Command (style.h): the Mac's Option, the Windows (Super) key on a PC. Command-Option-Up
        // and Down scroll the transcript to its ends.
        else if (mod == "Option") modifiers |= style::kOption;
        else return false;
        name.remove_prefix(n + 1);
    }
    if (name.size() == 1 && name.front() >= ' ' && name.front() <= '~') {
        key = static_cast<PrAppKey>(name.front());
        return true;
    }
    for (PrAppKey k = PrAppKey_Left; k <= PrAppKey_GoBack; ++k) {
        auto label = prAppKeyName(k);
        if (label.data && name == std::string_view(label.data, label.size)) {
            key = k;
            return true;
        }
    }
    return false;
}

bool accountAction(std::string_view action) {
    if (action == "picker:model" || action == "picker:effort" || action == "picker:close") return true;
    if (action.starts_with("point:") || action.starts_with("choose:")) {
        const auto value = action.substr(action.find(':') + 1);
        return !value.empty() && value.size() <= 128 &&
            value.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._:/-") == value.npos;
    }
    if (action == "dismiss" || action == "reveal") return true;
    const auto colon = action.find(':');
    if (colon == action.npos || colon + 1 == action.size() || action.size() > 80) return false;
    const auto op = action.substr(0, colon);
    return op == "switch" || op == "focus" || op == "select" || op == "sign_in";
}

// A window command that takes no argument, by its name.
bool plainCommand(std::string_view op, WindowCommand& out) {
    if (op == "open_terminal") out = WindowCommand::OpenTerminal;
    else if (op == "reopen_terminal") out = WindowCommand::ReopenTerminal;
    else if (op == "close_terminal") out = WindowCommand::CloseTerminal;
    else if (op == "close_tab") out = WindowCommand::CloseTab;
    else if (op == "invoke_service") out = WindowCommand::InvokeService;
    else if (op == "clear_composer") out = WindowCommand::ClearComposer;
    else if (op == "stop") out = WindowCommand::Stop;
    else if (op == "copy_message") out = WindowCommand::CopyMessage;
    else if (op == "hide_mode") out = WindowCommand::HideMode;
    else if (op == "reload_dashboard") out = WindowCommand::ReloadDashboard;
    else if (op == "help") out = WindowCommand::Help;
    else if (op == "new_session") out = WindowCommand::NewSession;
    else if (op == "archive_session") out = WindowCommand::ArchiveSession;
    else if (op == "archived_sessions") out = WindowCommand::ArchivedSessions;
    else return false;
    return true;
}

bool shortcut(const PrJson* d, Index row, Shortcut& out) {
    if (prJsonKind(d, row) != PrJsonKind_Array ||
            !chord(stringAt(d, prJsonElement(d, row, 0)), out.key, out.modifiers))
        return false;
    const auto op = stringAt(d, prJsonElement(d, row, 1));
    if (op == "step_session") {
        // Command-Up/Down: the previous (-1, up the list) or next (1) of the AI's live sessions.
        const auto arg = prJsonElement(d, row, 2);
        const double value = prJsonNumber(d, arg, 0);
        if (prJsonCount(d, row) != 3 || prJsonKind(d, arg) != PrJsonKind_Number || (value != -1 && value != 1))
            return false;
        out.command = WindowCommand::StepSession;
        out.argument = static_cast<int>(value);
        return true;
    }
    if (op == "select_tab" || op == "move_tab" || op == "zoom") {
        const auto arg = prJsonElement(d, row, 2);
        const double value = prJsonNumber(d, arg, 0);
        if (prJsonCount(d, row) != 3 || prJsonKind(d, arg) != PrJsonKind_Number || value != std::trunc(value) ||
                value < (op == "select_tab" ? 0 : -1024) || value > 1024 ||
                (op == "move_tab" && value != -1 && value != 1))
            return false;
        out.command = op == "zoom" ? WindowCommand::Zoom :
            op == "move_tab" ? WindowCommand::MoveTab : WindowCommand::SelectTab;
        out.argument = static_cast<int>(value);
        return true;
    }
    if (op == "output_selection") {
        out.command = WindowCommand::OutputSelection;
        out.type = stringAt(d, prJsonElement(d, row, 2));
        return prJsonCount(d, row) == 3 && (out.type == "previous" || out.type == "next" || out.type == "dismiss" ||
            out.type == "quote");
    }
    if (op == "find") {
        out.command = WindowCommand::Find;
        out.type = stringAt(d, prJsonElement(d, row, 2));
        return prJsonCount(d, row) == 3 && (out.type == "open" || out.type == "next" || out.type == "previous" ||
            out.type == "close");
    }
    if (op == "scroll_transcript") {
        out.command = WindowCommand::ScrollTranscript;
        out.type = stringAt(d, prJsonElement(d, row, 2));
        return prJsonCount(d, row) == 3 && (out.type == "top" || out.type == "bottom" ||
               out.type == "page_up" || out.type == "page_down");
    }
    if (op == "select_prompt") {
        out.command = WindowCommand::SelectPrompt;
        out.type = stringAt(d, prJsonElement(d, row, 2));
        return prJsonCount(d, row) == 3 && (out.type == "start" || out.type == "end");
    }
    if (op == "replace_draft") {
        out.command = WindowCommand::ReplaceDraft;
        out.type = stringAt(d, prJsonElement(d, row, 2));
        return prJsonCount(d, row) == 3 && prJsonKind(d, prJsonElement(d, row, 2)) == PrJsonKind_String && out.type.size() <= 32768;
    }
    if (op == "resolve_limit") {
        out.command = WindowCommand::ResolveLimit;
        out.type = stringAt(d, prJsonElement(d, row, 2));
        return prJsonCount(d, row) == 3 && (out.type == "account" || out.type == "model");
    }
    if (op == "account_action") {
        out.command = WindowCommand::AccountAction;
        out.type = stringAt(d, prJsonElement(d, row, 2));
        return prJsonCount(d, row) == 3 && accountAction(out.type);
    }
    if (op == "account_picker") {
        out.command = WindowCommand::AccountPicker;
        out.type = stringAt(d, prJsonElement(d, row, 2));
        return prJsonCount(d, row) == 3 && (out.type == "open" || out.type == "previous" ||
            out.type == "next" || out.type == "confirm" || out.type == "cancel");
    }
    if (op == "account_menu") {
        out.command = WindowCommand::AccountMenu;
        out.type = stringAt(d, prJsonElement(d, row, 2));
        return prJsonCount(d, row) == 3 && (out.type == "account" || out.type == "select" || out.type == "login" || out.type == "logout");
    }
    if (op == "open_tab" || op == "account_command") {
        out.command = op == "open_tab" ? WindowCommand::OpenTab : WindowCommand::AccountCommand;
        out.type = stringAt(d, prJsonElement(d, row, 2));
        return prJsonCount(d, row) == 3 && !out.type.empty() &&
            (op != "account_command" || (out.type.size() <= 63 && out.type.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == std::string::npos));
    }
    if (prJsonCount(d, row) != 2) return false;
    return plainCommand(op, out.command);
}

// The phone list's extra rows (docs/policy.md, The iPhone's form): menu_rows, at most 8, each {"title": "...",
// "command": "<a window command that takes no argument>"}, run as a shortcut runs it. Absent: none. Malformed: refused.
bool readMenuRowsIn(const PrJson* d, std::vector<MenuRow>& rows, std::string& why) {
    rows.clear();
    const auto list = prJsonMember(d, 0, {"menu_rows", 9});
    if (list == kPrJsonMissing) return true;
    if (prJsonKind(d, list) != PrJsonKind_Array || prJsonCount(d, list) > 8) {
        why = "menu_rows must be a list of at most 8 rows";
        return false;
    }
    for (uint32_t i = 0; i < prJsonCount(d, list); ++i) {
        const auto row = prJsonElement(d, list, i);
        const auto title = prJsonMember(d, row, {"title", 5});
        const auto command = prJsonMember(d, row, {"command", 7});
        MenuRow out;
        if (prJsonKind(d, row) != PrJsonKind_Object || prJsonCount(d, row) != 2 ||
                prJsonKind(d, title) != PrJsonKind_String || prJsonKind(d, command) != PrJsonKind_String) {
            why = "menu_rows[" + std::to_string(i) + "] must be {\"title\": text, \"command\": name} and nothing else";
            return false;
        }
        out.title = std::string(stringAt(d, title));
        const auto name = stringAt(d, command);
        if (out.title.empty() || out.title.size() > 128 ||
                std::any_of(out.title.begin(), out.title.end(), [](unsigned char c) { return c < 32 || c == 127; })) {
            why = "menu_rows[" + std::to_string(i) + "].title must be 1 to 128 bytes of one line";
            return false;
        }
        if (!plainCommand(name, out.command.command)) {
            why = "menu_rows[" + std::to_string(i) + "].command \"" + std::string(name).substr(0, 64) +
                  "\" is not a window command that takes no argument (open_terminal, reopen_terminal, close_terminal, "
                  "close_tab, "
                  "invoke_service, clear_composer, stop, copy_message, hide_mode, reload_dashboard, help)";
            return false;
        }
        rows.push_back(std::move(out));
    }
    return true;
}

bool oneLine(std::string_view text, std::size_t most) {
    return !text.empty() && text.size() <= most &&
        std::none_of(text.begin(), text.end(), [](unsigned char c) { return c < 32 || c == 127; });
}

// The answer's modals (window_app.h ModalSpec; window.star _modals): each a title, lines, at most one field and the action
// its yes runs. Anything the window could not draw as it is declared is refused here, so a modal never shows half made.
bool readModalsIn(const PrJson* d, std::map<std::string, ModalSpec>& modals, std::string& why) {
    modals.clear();
    const auto all = prJsonMember(d, 0, {"modals", 6});
    if (all == kPrJsonMissing) return true;
    if (prJsonKind(d, all) != PrJsonKind_Object || prJsonCount(d, all) > 32) {
        why = "modals must be an object of at most 32 modals by id";
        return false;
    }
    for (auto at = prJsonFirst(d, all); at != kPrJsonMissing; at = prJsonAfter(d, all, at)) {
        const std::string id(stringAt(d, at));
        const auto row = prJsonMember(d, all, {id.data(), id.size()});
        const auto refuse = [&](const std::string& what) {
            why = "modals." + id.substr(0, 64) + ": " + what;
            return false;
        };
        if (!oneLine(id, 64) || prJsonKind(d, row) != PrJsonKind_Object) return refuse("must be an object under a short id");
        ModalSpec spec;
        spec.title = std::string(stringAt(d, prJsonMember(d, row, {"title", 5})));
        if (!oneLine(spec.title, 256)) return refuse("needs a title of 1 to 256 bytes of one line");
        const auto lines = prJsonMember(d, row, {"lines", 5});
        if (lines != kPrJsonMissing && (prJsonKind(d, lines) != PrJsonKind_Array || prJsonCount(d, lines) > 4))
            return refuse("lines must be a list of at most 4 texts");
        for (uint32_t i = 0; i < prJsonCount(d, lines); ++i) {
            const auto line = stringAt(d, prJsonElement(d, lines, i));
            if (line.empty() || line.size() > 1024) return refuse("each line is 1 to 1024 bytes");
            spec.lines.emplace_back(line);
        }
        // At most one field, of a kind the window draws (kModalFieldKinds), under the title and lines.
        const auto fields = prJsonMember(d, row, {"fields", 6});
        if (fields != kPrJsonMissing && (prJsonKind(d, fields) != PrJsonKind_Array || prJsonCount(d, fields) > 1))
            return refuse("fields must be a list of at most one field");
        if (fields != kPrJsonMissing && prJsonCount(d, fields) == 1) {
            const auto field = prJsonElement(d, fields, 0);
            if (prJsonKind(d, field) != PrJsonKind_Object) return refuse("a field is an object with a kind");
            ModalField f;
            f.kind = std::string(stringAt(d, prJsonMember(d, field, {"kind", 4})));
            if (std::none_of(std::begin(kModalFieldKinds), std::end(kModalFieldKinds),
                    [&](const char* known) { return f.kind == known; }))
                return refuse("a field's kind must be \"address\", \"secret\" or \"held\"");
            const auto hint = prJsonMember(d, field, {"placeholder", 11});
            if (hint != kPrJsonMissing) {
                f.placeholder = std::string(stringAt(d, hint));
                if (!oneLine(f.placeholder, 256)) return refuse("a field's placeholder is 1 to 256 bytes of one line");
            }
            spec.field = std::move(f);
        }
        // No buttons: Enter answers a modal and Escape backs out of it, and nothing on its card confirms (Glenn,
        // 2026-12-05: "There is not any YES or NO buttons.").
        if (prJsonMember(d, row, {"buttons", 7}) != kPrJsonMissing)
            return refuse("a modal has no buttons: Enter answers it and Escape backs out; take \"buttons\" out");
        const auto own = prJsonMember(d, row, {"own_cue", 7});
        if (own != kPrJsonMissing && prJsonKind(d, own) != PrJsonKind_True && prJsonKind(d, own) != PrJsonKind_False)
            return refuse("own_cue must be a boolean");
        spec.ownCue = prJsonKind(d, own) == PrJsonKind_True;
        const auto quiet = prJsonMember(d, row, {"cancel_cue", 10});
        if (quiet != kPrJsonMissing && prJsonKind(d, quiet) != PrJsonKind_True && prJsonKind(d, quiet) != PrJsonKind_False)
            return refuse("cancel_cue must be a boolean");
        spec.cancelCue = prJsonKind(d, quiet) != PrJsonKind_False;
        const auto shows = prJsonMember(d, row, {"open_cue", 8});
        if (shows != kPrJsonMissing && prJsonKind(d, shows) != PrJsonKind_True && prJsonKind(d, shows) != PrJsonKind_False)
            return refuse("open_cue must be a boolean");
        spec.openCue = prJsonKind(d, shows) == PrJsonKind_True;
        const auto accept = prJsonMember(d, row, {"accept_cue", 10});
        if (accept != kPrJsonMissing) {
            spec.acceptCue = std::string(stringAt(d, accept));
            if (std::none_of(std::begin(kModalAcceptCues), std::end(kModalAcceptCues),
                    [&](const char* known) { return spec.acceptCue == known; }))
                return refuse("accept_cue must be \"confirm\" or \"select\"");
        }
        const auto align = prJsonMember(d, row, {"title_align", 11});
        if (align != kPrJsonMissing) {
            const std::string_view where = stringAt(d, align);
            if (where != "center" && where != "left") return refuse("title_align must be \"center\" or \"left\"");
            spec.titleCentred = where == "center";
        }
        const auto size = prJsonMember(d, row, {"title_size", 10});
        if (size != kPrJsonMissing) {
            const std::string_view how = stringAt(d, size);
            if (how != "large" && how != "body") return refuse("title_size must be \"large\" or \"body\"");
            spec.titleLarge = how == "large";
        }
        spec.action = std::string(stringAt(d, prJsonMember(d, row, {"action", 6})));
        if (std::none_of(std::begin(kModalActions), std::end(kModalActions),
                [&](const char* known) { return spec.action == known; }))
            return refuse("action \"" + spec.action.substr(0, 64) +
                          "\" is not one the window knows (archive_session, logout, server, secret, vault)");
        // A field is typed into or held by the window's own dialogs alone: a confirm has none.
        const bool windows = std::any_of(std::begin(kWindowModalActions), std::end(kWindowModalActions),
                                         [&](const char* own) { return spec.action == own; });
        if (spec.field && !windows) return refuse("only the server, secret and vault modals have a field");
        modals.emplace(id, std::move(spec));
    }
    return true;
}

bool groupName(std::string_view name) {
    return !name.empty() && name.size() <= 64 && std::none_of(name.begin(), name.end(),
        [](unsigned char c) { return c < 32 || c == 127; });
}

bool readGroups(const PrJson* d, const std::map<std::string, TabType>& types, std::vector<TabGroup>& groups,
        std::optional<bool>& closable, std::string& why) {
    const auto rows = prJsonMember(d, 0, {"tab_groups", 10});
    if (rows == kPrJsonMissing) return true; // original window applications used close_terminal and close_tab
    const auto mayClose = prJsonKind(d, prJsonMember(d, 0, {"closable", 8}));
    if (prJsonKind(d, rows) != PrJsonKind_Array || prJsonCount(d, rows) > 256 ||
            (mayClose != PrJsonKind_False && mayClose != PrJsonKind_True)) {
        why = "return up to 256 tab_groups and a boolean closable for the active tab";
        return false;
    }
    closable = mayClose == PrJsonKind_True;
    std::set<std::string> members{"ai", "terminal", "dashboard"}, ids;
    for (const auto& type : types) {
        if (!members.insert(type.first).second) {
            why = "tab type conflicts with a native type: " + type.first;
            return false;
        }
    }
    for (uint32_t i = 0; i < prJsonCount(d, rows); ++i) {
        const auto row = prJsonElement(d, rows, i);
        TabGroup group;
        group.id = stringAt(d, prJsonMember(d, row, {"id", 2}));
        const auto flag = prJsonKind(d, prJsonMember(d, row, {"closable", 8}));
        if (!groupName(group.id) || !ids.insert(group.id).second ||
                (flag != PrJsonKind_True && flag != PrJsonKind_False)) {
            why = "tab groups need a unique id and a boolean closable";
            return false;
        }
        group.closable = flag == PrJsonKind_True;
        const auto list = prJsonMember(d, row, {"types", 5});
        const auto from = prJsonMember(d, row, {"accepts_from", 12});
        if (prJsonKind(d, list) != PrJsonKind_Array || (from != kPrJsonMissing &&
                (prJsonKind(d, from) != PrJsonKind_Array || prJsonCount(d, from) > 256))) {
            why = "group types and accepts_from must be lists";
            return false;
        }
        for (uint32_t j = 0; j < prJsonCount(d, list); ++j) {
            std::string type(stringAt(d, prJsonElement(d, list, j)));
            if (!members.erase(type)) {
                why = "unknown or repeated tab group member: " + type;
                return false;
            }
            group.types.push_back(std::move(type));
        }
        for (uint32_t j = 0; j < prJsonCount(d, from); ++j)
            group.acceptsFrom.emplace_back(stringAt(d, prJsonElement(d, from, j)));
        groups.push_back(std::move(group));
    }
    if (!members.empty()) {
        why = "tab_groups must assign every type, including " + *members.begin();
        return false;
    }
    for (const auto& group : groups)
        for (const auto& source : group.acceptsFrom)
            if (!ids.count(source)) {
                why = "accepts_from names an unknown group: " + source;
                return false;
            }
    return true;
}

bool readColor(const PrJson* d, Index obj, PrStringView name, unsigned& value) {
    const auto field = prJsonMember(d, obj, name);
    if (field == kPrJsonMissing) return true;
    const auto text = stringAt(d, field);
    if (text.size() != 7 || text.front() != '#') return false;
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data() + 1, end, value, 16);
    return parsed.ec == std::errc{} && parsed.ptr == end;
}

bool readOptionalColor(const PrJson* d, Index obj, PrStringView name, std::optional<unsigned>& value) {
    if (prJsonMember(d, obj, name) == kPrJsonMissing) return true;
    unsigned color = 0;
    if (!readColor(d, obj, name, color)) return false;
    value = color;
    return true;
}

bool readPoints(const PrJson* d, Index obj, PrStringView name, float& value, double min, double max) {
    const auto field = prJsonMember(d, obj, name);
    if (field == kPrJsonMissing) return true;
    const double n = prJsonNumber(d, field, -1);
    if (prJsonKind(d, field) != PrJsonKind_Number || !(min <= n && n <= max)) return false;
    value = static_cast<float>(n);
    return true;
}

// Policy supplies normalized time/value pairs, evaluated once when the application changes.
bool readCurve(const PrJson* doc, Index object, PrStringView key, MotionCurve& curve) {
    const auto array = prJsonMember(doc, object, key);
    if (array == kPrJsonMissing) return true;
    const auto count = prJsonCount(doc, array);
    if (prJsonKind(doc, array) != PrJsonKind_Array || count < 2 || count > 64) return false;
    curve.clear();
    for (unsigned i = 0; i < count; ++i) {
        const auto pair = prJsonElement(doc, array, i);
        if (prJsonKind(doc, pair) != PrJsonKind_Array || prJsonCount(doc, pair) != 2) return false;
        const auto time = prJsonNumber(doc, prJsonElement(doc, pair, 0), -1);
        const auto value = prJsonNumber(doc, prJsonElement(doc, pair, 1), -1);
        if (!(time >= 0 && time <= 1 && value >= 0 && value <= 1) ||
                (!curve.empty() && time <= curve.back().first)) return false;
        curve.emplace_back(time, value);
    }
    return curve.front().first == 0 && curve.back().first == 1;
}

// A curve's motion between its keyframes (scanner_glow.h Motion): "ease" or "linear".
bool readMotion(const PrJson* d, Index obj, PrStringView name, Motion& motion) {
    const auto field = prJsonMember(d, obj, name);
    if (field == kPrJsonMissing) return true;
    return prJsonKind(d, field) == PrJsonKind_String && motionNamed(stringAt(d, field), motion);
}

bool readFlag(const PrJson* d, Index obj, PrStringView name, bool& value) {
    const auto field = prJsonMember(d, obj, name);
    if (field == kPrJsonMissing) return true;
    const auto kind = prJsonKind(d, field);
    if (kind != PrJsonKind_True && kind != PrJsonKind_False) return false;
    value = kind == PrJsonKind_True;
    return true;
}

bool readMessageCard(const PrJson* d, Index obj, MessageCardStyle& card) {
    card = {};
    if (obj == kPrJsonMissing) return true;
    return prJsonKind(d, obj) == PrJsonKind_Object &&
        readColor(d, obj, {"fill", 4}, card.fill) && readColor(d, obj, {"ink", 3}, card.ink) &&
        readColor(d, obj, {"email_ink", 9}, card.emailInk) &&
        readPoints(d, obj, {"text_size", 9}, card.textSize, 12, 72) &&
        readPoints(d, obj, {"selector_width_em", 17}, card.selectorWidthEm, 6, 80) &&
        readPoints(d, obj, {"ask_width_em", 12}, card.askWidthEm, 6, 120) &&
        readPoints(d, obj, {"backdrop_opacity", 16}, card.backdropOpacity, 0, 1) &&
        readPoints(d, obj, {"vertical_extension", 18}, card.verticalExtension, 0, 50) &&
        readPoints(d, obj, {"side_extension", 14}, card.sideExtension, 0, 50) &&
        readPoints(d, obj, {"row_height", 10}, card.rowHeight, 1, 4) &&
        readPoints(d, obj, {"row_gap", 7}, card.rowGap, 0, 4) &&
        readPoints(d, obj, {"visible_rows", 12}, card.visibleRows, 1, 40) &&
        readPoints(d, obj, {"heading_gap", 11}, card.headingGap, 0, 4) &&
        readPoints(d, obj, {"unselected_weight", 17}, card.unselectedWeight, 100, 900) &&
        readPoints(d, obj, {"selected_radius", 15}, card.selectedRadius, 0, 64) &&
        readPoints(d, obj, {"email_weight", 12}, card.emailWeight, 100, 900) &&
        readPoints(d, obj, {"selected_opacity", 16}, card.selectedOpacity, 0, 1) &&
        readColor(d, obj, {"selected_fill", 13}, card.selectedFill) &&
        readColor(d, obj, {"selected_ink", 12}, card.selectedInk) &&
        readPoints(d, obj, {"radius", 6}, card.radius, 0, 64);
}

bool readTranscriptStyle(const PrJson* d, Index obj, TranscriptStyle& style, std::string& why) {
    style = {};
    if (obj == kPrJsonMissing) return true;
    if (prJsonKind(d, obj) != PrJsonKind_Object) {
        why = "transcript_style must be an object";
        return false;
    }
    for (auto i = prJsonFirst(d, obj); i != kPrJsonMissing; i = prJsonAfter(d, obj, i)) {
        const auto key = stringAt(d, i);
        if (key != "find" && key != "attachment_reference" &&
                key != "fill" && key != "ink" && key != "person_ink" && key != "bus_ink" && key != "message_inks" && key != "notice_ink" && key != "status_ink" && key != "switch_email_ink" &&
                key != "idle_animations" && key != "battery_animation_idle_seconds" && key != "goal_outline_width" && key != "goal_gap" && key != "goal_max_height_percent" && key != "goal_min_height" && key != "goal_padding" && key != "goal_max_width_fraction" && key != "goal_max_height_fraction" && key != "goal_ink" && key != "goal_fill" && key != "caption_padding_x" && key != "caption_padding_y" && key != "tool_gap" && key != "tool_chevron" && key != "tool_chevron_size" && key != "tool_chevron_gap" && key != "tool_chevron_ink" && key != "work_lines" && key != "goal_label" && key != "radius" && key != "show_notices" && key != "hidden_notice_fragments" && key != "hidden_tool_prefixes" && key != "hide_mode" && key != "show_tools" && key != "reply_width" && key != "reply_measure" && key != "markdown" && key != "conversation_panel" && key != "tool_previews" && key != "tool_prompts" && key != "tool_inks" && key != "list_gap_em" && key != "list_item_gap_lines" && key != "heading_gap_lines" && key != "lead_gap_lines" &&
                key != "panel_fill" && key != "link_ink" && key != "pending_text_pulse" && key != "pending_text_seconds" && key != "pending_dash_seconds" && key != "pending_outline_width" && key != "modal_outline_width" && key != "modal_pulse_slowdown" && key != "disconnected_outline_still" && key != "sent_outline_width" && key != "sent_outline_ink" && key != "read_path_ink" && key != "command_ink" && key != "code_ink" && key != "code_fill" &&
                key != "code_background" && key != "code_padding" && key != "code_radius" && key != "code_size_offset" &&
                key != "glyph_peak" && key != "glyph_seconds" && key != "glyph_stagger" &&
                key != "person_bold" && key != "person_headings" && key != "person_flash_peak" && key != "person_flash_seconds" &&
                key != "scanner_curve" && key != "scanner_motion" && key != "scanner_pause" && key != "scanner_ease" && key != "scanner_fade" &&
                key != "scanner_gap" && key != "highlight_seconds" && key != "flash_seconds" &&
                key != "scanner_ink" && key != "scanner_seconds" && key != "scanner_peak" && key != "scanner_pulse_floor" && key != "scanner_nudge_peak" && key != "scanner_nudge_seconds" && key != "scanner_nudge_dark_seconds" && key != "scanner_count_hold" && key != "highlight_energy" &&
                key != "compaction") {
            why = "unknown transcript_style field: " + std::string(key);
            return false;
        }
    }
    // goal_label, goal_gap, goal_max_height_percent and goal_min_height are read and no longer used: the goal shows its
    // text alone (Builder::goalOverlay), and a profile that still names them is not refused for it.
    const auto goalLabel = prJsonMember(d, obj, {"goal_label", 10});
    if (goalLabel != kPrJsonMissing) {
        if (prJsonKind(d, goalLabel) != PrJsonKind_String || stringAt(d, goalLabel).size() > 256) {
            why = "goal_label must be a string of at most 256 bytes";
            return false;
        }
    }
    if (Motion motion{}; !readMotion(d, obj, {"scanner_motion", 14}, motion)) {
        why = "transcript_style.scanner_motion must be \"ease\" or \"linear\"";
        return false;
    }
    const auto hidden = prJsonMember(d, obj, {"hidden_notice_fragments", 23});
    if (hidden != kPrJsonMissing) {
        const auto invalid = [&] {
            why = "hidden_notice_fragments must be an array of at most 32 nonempty strings, each at most 256 bytes";
            return false;
        };
        if (prJsonKind(d, hidden) != PrJsonKind_Array || prJsonCount(d, hidden) > 32) return invalid();
        for (unsigned i = 0; i < prJsonCount(d, hidden); ++i) {
            const auto text = stringAt(d, prJsonElement(d, hidden, i));
            if (text.empty() || text.size() > 256) return invalid();
            style.hiddenNoticeFragments.emplace_back(text);
        }
    }
    const auto prefixes = prJsonMember(d, obj, {"hidden_tool_prefixes", 20});
    if (prefixes != kPrJsonMissing) {
        const auto invalid = [&] {
            why = "hidden_tool_prefixes must be an array of at most 32 nonempty strings, each at most 256 bytes";
            return false;
        };
        if (prJsonKind(d, prefixes) != PrJsonKind_Array || prJsonCount(d, prefixes) > 32) return invalid();
        style.hiddenToolPrefixes.clear();
        for (unsigned i = 0; i < prJsonCount(d, prefixes); ++i) {
            const auto item = prJsonElement(d, prefixes, i);
            if (prJsonKind(d, item) != PrJsonKind_String) return invalid();
            const auto text = stringAt(d, item);
            if (text.empty() || text.size() > 256) return invalid();
            style.hiddenToolPrefixes.emplace_back(text);
        }
    }
    // person_headings: "as_prompt" (stock) or "headings" (docs/policy.md).
    const auto personHeadings = prJsonMember(d, obj, {"person_headings", 15});
    if (personHeadings != kPrJsonMissing) {
        const std::string value = prJsonKind(d, personHeadings) == PrJsonKind_String ?
            std::string(stringAt(d, personHeadings)) : std::string();
        if (value != "as_prompt" && value != "headings") {
            why = "transcript_style.person_headings must be \"as_prompt\" or \"headings\"";
            return false;
        }
        style.personHeadingsAsPrompt = value == "as_prompt";
    }
    // hide_mode: {"kinds": ["tool", "bus", "notice"], "notice_fragments": [...]} (docs/policy.md "Hide mode"). The AI's
    // prose and the person's messages are never hidden, so "ai" and "person" are no kinds it takes.
    const auto find = prJsonMember(d, obj, {"find", 4});
    if (find != kPrJsonMissing) {
        const auto invalid = [&] {
            why = "transcript_style.find takes case (fold or exact), start (oldest or newest) and boolean wrap";
            return false;
        };
        if (prJsonKind(d, find) != PrJsonKind_Object || !readFlag(d, find, {"wrap", 4}, style.find.wrap)) return invalid();
        for (auto i = prJsonFirst(d, find); i != kPrJsonMissing; i = prJsonAfter(d, find, i)) {
            const auto key = stringAt(d, i);
            if (key != "case" && key != "start" && key != "wrap") return invalid();
        }
        const auto match = prJsonMember(d, find, {"case", 4});
        if (match != kPrJsonMissing) {
            const auto choice = stringAt(d, match);
            if (choice != "fold" && choice != "exact") return invalid();
            style.find.caseSensitive = choice == "exact";
        }
        const auto start = prJsonMember(d, find, {"start", 5});
        if (start != kPrJsonMissing) {
            const auto choice = stringAt(d, start);
            if (choice != "newest" && choice != "oldest") return invalid();
            style.find.oldestFirst = choice == "oldest";
        }
    }
    const auto reference = prJsonMember(d, obj, {"attachment_reference", 20});
    if (reference != kPrJsonMissing) {
        const auto pattern = stringAt(d, reference);
        auto remaining = std::string(pattern);
        bool valid = pattern.size() <= 256 && pattern.starts_with("[") && pattern.ends_with("]");
        for (const std::string_view token : {"{name}", "{bytes}", "{id}"}) {
            auto at = remaining.find(token);
            if (at == remaining.npos) valid = false;
            else remaining.replace(at, token.size(), " ");
        }
        if (!valid || remaining.find_first_of("{}") != remaining.npos ||
            std::any_of(remaining.begin(), remaining.end(), [](unsigned char c) { return c < 32 || c == 127; })) {
            why = "transcript_style.attachment_reference must be a bracketed line of up to 256 bytes with {name}, {bytes} and {id} once each";
            return false;
        }
        style.attachmentReference = pattern;
    }
    const auto hideMode = prJsonMember(d, obj, {"hide_mode", 9});
    if (hideMode != kPrJsonMissing) {
        const auto invalid = [&] {
            why = "transcript_style.hide_mode must be an object with \"kinds\" (an array of \"tool\", \"bus\" and "
                  "\"notice\"), \"notice_fragments\" (an array of at most 32 nonempty strings, each at most 256 bytes) "
                  "and \"peer_talk\" (\"fold\" or \"show\")";
            return false;
        };
        if (prJsonKind(d, hideMode) != PrJsonKind_Object) return invalid();
        for (auto i = prJsonFirst(d, hideMode); i != kPrJsonMissing; i = prJsonAfter(d, hideMode, i)) {
            const auto key = stringAt(d, i);
            if (key != "always_show" && key != "kinds" && key != "notice_fragments" && key != "peer_talk") return invalid();
        }
        const auto always = prJsonMember(d, hideMode, {"always_show", 11});
        if (always != kPrJsonMissing) {
            const auto badList = [&] {
                why = "transcript_style.hide_mode.always_show takes an array of ai, person, tool, bus or notice";
                return false;
            };
            if (prJsonKind(d, always) != PrJsonKind_Array || prJsonCount(d, always) > 5) return badList();
            style.alwaysShow.clear();
            for (unsigned i = 0; i < prJsonCount(d, always); ++i) {
                const auto name = stringAt(d, prJsonElement(d, always, i));
                if (name == "ai") style.alwaysShow.push_back(EntryKind::AI);
                else if (name == "person") style.alwaysShow.push_back(EntryKind::Person);
                else if (name == "tool") style.alwaysShow.push_back(EntryKind::Tool);
                else if (name == "bus") style.alwaysShow.push_back(EntryKind::Bus);
                else if (name == "notice") style.alwaysShow.push_back(EntryKind::Notice);
                else return badList();
            }
        }
        const auto peerTalk = prJsonMember(d, hideMode, {"peer_talk", 9});
        if (peerTalk != kPrJsonMissing) {
            const std::string value = prJsonKind(d, peerTalk) == PrJsonKind_String ? std::string(stringAt(d, peerTalk)) : std::string();
            if (value != "fold" && value != "show") return invalid();
            style.hideModeFoldsPeerTalk = value == "fold";
        }
        const auto kinds = prJsonMember(d, hideMode, {"kinds", 5});
        if (kinds != kPrJsonMissing) {
            if (prJsonKind(d, kinds) != PrJsonKind_Array) return invalid();
            style.hideModeKinds.clear();
            for (unsigned i = 0; i < prJsonCount(d, kinds); ++i) {
                const auto name = stringAt(d, prJsonElement(d, kinds, i));
                if (name == "tool") style.hideModeKinds.push_back(EntryKind::Tool);
                else if (name == "bus") style.hideModeKinds.push_back(EntryKind::Bus);
                else if (name == "notice") style.hideModeKinds.push_back(EntryKind::Notice);
                else return invalid();
            }
        }
        const auto fragments = prJsonMember(d, hideMode, {"notice_fragments", 16});
        if (fragments != kPrJsonMissing) {
            if (prJsonKind(d, fragments) != PrJsonKind_Array || prJsonCount(d, fragments) > 32) return invalid();
            for (unsigned i = 0; i < prJsonCount(d, fragments); ++i) {
                const auto text = stringAt(d, prJsonElement(d, fragments, i));
                if (text.empty() || text.size() > 256) return invalid();
                style.hideModeNoticeFragments.emplace_back(text);
            }
        }
    }
    // compaction: {"fill", "outline", "ink": "oklch(L C H)" or "#rrggbb"; "running", "done", "merging", "closed_all": the bubble's words}
    // (docs/compaction.md). A field left out keeps its default.
    const auto compaction = prJsonMember(d, obj, {"compaction", 10});
    if (compaction != kPrJsonMissing) {
        const auto invalid = [&] {
            why = "transcript_style.compaction must be an object with \"fill\", \"outline\" and \"ink\" (\"oklch(L C H)\" or "
                  "\"#rrggbb\") and \"running\", \"done\", \"merging\" and \"closed_all\" (nonempty strings of at most 64 bytes, one line)";
            return false;
        };
        if (prJsonKind(d, compaction) != PrJsonKind_Object) return invalid();
        for (auto i = prJsonFirst(d, compaction); i != kPrJsonMissing; i = prJsonAfter(d, compaction, i)) {
            const auto key = stringAt(d, i);
            const auto value = prJsonMember(d, compaction, {key.data(), key.size()});
            if (prJsonKind(d, value) != PrJsonKind_String) return invalid();
            const auto text = stringAt(d, value);
            if (key == "fill" || key == "outline" || key == "ink") {
                PrColor color{};
                if (!readHelpColor(text, color)) return invalid();
                const auto byte = [](float v) { return unsigned(std::lround(std::clamp(v, 0.0f, 1.0f) * 255)); };
                (key == "fill" ? style.compaction.fill : key == "outline" ? style.compaction.outline : style.compaction.ink) =
                    byte(color.r) << 16 | byte(color.g) << 8 | byte(color.b);
            } else if (key == "running" || key == "done" || key == "merging" || key == "closed_all") {
                if (text.empty() || text.size() > 64 || text.find('\n') != text.npos) return invalid();
                (key == "running" ? style.compaction.running : key == "done" ? style.compaction.done
                    : key == "merging" ? style.compaction.merging : style.compaction.closedAll) = std::string(text);
            } else {
                return invalid();
            }
        }
    }
    const auto messageInks = prJsonMember(d, obj, {"message_inks", 12});
    if (messageInks != kPrJsonMissing) {
        if (prJsonKind(d, messageInks) != PrJsonKind_Object) return false;
        for (auto i = prJsonFirst(d, messageInks); i != kPrJsonMissing; i = prJsonAfter(d, messageInks, i)) {
            const auto text = stringAt(d, i);
            unsigned color{};
            if (!readColor(d, messageInks, {text.data(), text.size()}, color)) return false;
            style.messageInks.emplace(text, color);
        }
    }
    const auto toolInks = prJsonMember(d, obj, {"tool_inks", 9});
    if (toolInks != kPrJsonMissing) {
        if (prJsonKind(d, toolInks) != PrJsonKind_Object) {
            why = "tool_inks must map tool names to #RRGGBB colors";
            return false;
        }
        for (auto i = prJsonFirst(d, toolInks); i != kPrJsonMissing; i = prJsonAfter(d, toolInks, i)) {
            const auto name = stringAt(d, i);
            unsigned color{};
            if (!readColor(d, toolInks, {name.data(), name.size()}, color)) {
                why = "tool_inks needs #RRGGBB colors";
                return false;
            }
            style.toolInks.emplace(name, color);
        }
    }
    for (const std::string_view key : {"tool_prompts", "tool_previews"}) {
        const auto values = prJsonMember(d, obj, {key.data(), key.size()});
        if (values == kPrJsonMissing) continue;
        if (prJsonKind(d, values) != PrJsonKind_Object) {
            why = std::string(key) + " must map tool names to strings";
            return false;
        }
        auto& target = key == "tool_prompts" ? style.toolPrompts : style.toolPreviews;
        for (auto i = prJsonFirst(d, values); i != kPrJsonMissing; i = prJsonAfter(d, values, i)) {
            const auto name = stringAt(d, i);
            const auto value = prJsonMember(d, values, {name.data(), name.size()});
            if (prJsonKind(d, value) != PrJsonKind_String) {
                why = std::string(key) + " needs a string for " + std::string(name);
                return false;
            }
            target.emplace(name, stringAt(d, value));
        }
    }
    float retired = 0;
    const bool valid =
        readFlag(d, obj, {"idle_animations", 15}, style.idleAnimations) &&
        readPoints(d, obj, {"battery_animation_idle_seconds", 30}, style.batteryAnimationIdleSeconds, 0, 3600) &&
        readPoints(d, obj, {"goal_outline_width", 18}, style.goalOutlineWidth, 0, 16) &&
        readPoints(d, obj, {"goal_gap", 8}, retired, 0, 128) &&
        readPoints(d, obj, {"goal_max_height_percent", 23}, retired, 1, 80) &&
        readPoints(d, obj, {"goal_min_height", 15}, retired, 0, 1024) &&
        readPoints(d, obj, {"goal_padding", 12}, style.goalPadding, 0, 64) &&
        readPoints(d, obj, {"goal_max_width_fraction", 23}, style.goalMaxWidthFraction, 0.05, 1) &&
        readPoints(d, obj, {"goal_max_height_fraction", 24}, style.goalMaxHeightFraction, 0.05, 1) &&
        readColor(d, obj, {"goal_ink", 8}, style.goalInk) &&
        readOptionalColor(d, obj, {"goal_fill", 9}, style.goalFill) &&
        readPoints(d, obj, {"caption_padding_x", 17}, style.captionPaddingX, 0, 128) &&
        readPoints(d, obj, {"caption_padding_y", 17}, style.captionPaddingY, 0, 128) &&
        readPoints(d, obj, {"tool_gap", 8}, style.toolGap, 0, 128) &&
        readFlag(d, obj, {"tool_chevron", 12}, style.toolChevron) &&
        readPoints(d, obj, {"tool_chevron_size", 17}, style.toolChevronSize, 4, 64) &&
        readPoints(d, obj, {"tool_chevron_gap", 16}, style.toolChevronGap, 0, 64) &&
        readColor(d, obj, {"tool_chevron_ink", 16}, style.toolChevronInk) &&
        readPoints(d, obj, {"work_lines", 10}, style.workLines, 1, 20) &&
        readColor(d, obj, {"fill", 4}, style.fill) && readColor(d, obj, {"ink", 3}, style.ink) &&
        readPoints(d, obj, {"glyph_stagger", 13}, style.glyphStagger, 0, 0.3) &&
        readPoints(d, obj, {"glyph_peak", 10}, style.glyphPeak, 1, 8) &&
        readPoints(d, obj, {"glyph_seconds", 13}, style.glyphSeconds, 0.05, 3) &&
        readFlag(d, obj, {"person_bold", 11}, style.personBold) &&
        readPoints(d, obj, {"person_flash_peak", 17}, style.personFlashPeak, 1, 8) &&
        readPoints(d, obj, {"person_flash_seconds", 20}, style.personFlashSeconds, 0.05, 3) &&
        readCurve(d, obj, {"scanner_curve", 13}, style.scannerCurve) &&
        readMotion(d, obj, {"scanner_motion", 14}, style.scannerMotion) &&
        readPoints(d, obj, {"scanner_pause", 13}, style.scannerPause, 0, 3) &&
        readPoints(d, obj, {"scanner_ease", 12}, style.scannerEase, 0.005, 2) &&
        readPoints(d, obj, {"scanner_fade", 12}, style.scannerFade, 0.005, 3) &&
        readPoints(d, obj, {"scanner_gap", 11}, style.scannerGap, 0, 128) &&
        readPoints(d, obj, {"highlight_seconds", 17}, style.highlightSeconds, 0.4, 10) &&
        readPoints(d, obj, {"flash_seconds", 13}, style.flashSeconds, 0.04, 2) &&
        readPoints(d, obj, {"highlight_energy", 16}, style.highlightEnergy, 0, 4) &&
        readOptionalColor(d, obj, {"scanner_ink", 11}, style.scannerInk) &&
        readPoints(d, obj, {"scanner_seconds", 15}, style.scannerSeconds, 0.4, 10) &&
        readPoints(d, obj, {"scanner_pulse_floor", 19}, style.scannerPulseFloor, 0, 1) &&
        readPoints(d, obj, {"scanner_peak", 12}, style.scannerPeak, 1, 8) &&
        readPoints(d, obj, {"scanner_nudge_peak", 18}, style.scannerNudgePeak, 0, 1) &&
        readPoints(d, obj, {"scanner_nudge_seconds", 21}, style.scannerNudgeSeconds, 0.05, 2) &&
        readPoints(d, obj, {"scanner_nudge_dark_seconds", 26}, style.scannerNudgeDarkSeconds, 0, 2) &&
        readPoints(d, obj, {"scanner_count_hold", 18}, style.scannerCountHold, 0, 3) &&
        readColor(d, obj, {"person_ink", 10}, style.personInk) &&
        readColor(d, obj, {"bus_ink", 7}, style.busInk) &&
        readOptionalColor(d, obj, {"read_path_ink", 13}, style.readPathInk) &&
        readOptionalColor(d, obj, {"command_ink", 11}, style.commandInk) &&
        readOptionalColor(d, obj, {"code_ink", 8}, style.codeInk) &&
        readColor(d, obj, {"code_fill", 9}, style.codeFill) &&
        readFlag(d, obj, {"code_background", 15}, style.codeBackground) &&
        readPoints(d, obj, {"code_size_offset", 16}, style.codeSizeOffset, -8, 32) &&
        readPoints(d, obj, {"code_padding", 12}, style.codePadding, 0, 32) &&
        readPoints(d, obj, {"code_radius", 11}, style.codeRadius, 0, 64) &&
        readOptionalColor(d, obj, {"panel_fill", 10}, style.panelFill) &&
        readOptionalColor(d, obj, {"link_ink", 8}, style.linkInk) &&
        readColor(d, obj, {"switch_email_ink", 16}, style.switchEmailInk) &&
        readColor(d, obj, {"notice_ink", 10}, style.noticeInk) && readColor(d, obj, {"status_ink", 10}, style.statusInk) &&
        readColor(d, obj, {"sent_outline_ink", 16}, style.sentOutlineInk) &&
        readPoints(d, obj, {"sent_outline_width", 18}, style.sentOutlineWidth, 0, 8) &&
        readPoints(d, obj, {"pending_text_pulse", 18}, style.pendingTextPulse, 0, 0.5f) &&
        readPoints(d, obj, {"pending_text_seconds", 20}, style.pendingTextSeconds, 0.2f, 30) &&
        readPoints(d, obj, {"pending_dash_seconds", 20}, style.pendingDashSeconds, 0, 60) &&
        readPoints(d, obj, {"pending_outline_width", 21}, style.pendingOutlineWidth, 0, 8) &&
        readPoints(d, obj, {"modal_outline_width", 19}, style.modalOutlineWidth, 0, 8) &&
        readPoints(d, obj, {"modal_pulse_slowdown", 20}, style.modalPulseSlowdown, 1, 20) &&
        readFlag(d, obj, {"disconnected_outline_still", 26}, style.disconnectedOutlineStill) &&
        readPoints(d, obj, {"radius", 6}, style.radius, 0, 64) &&
        readFlag(d, obj, {"show_notices", 12}, style.showNotices) && readFlag(d, obj, {"show_tools", 10}, style.showTools) &&
        readPoints(d, obj, {"list_item_gap_lines", 19}, style.listItemGapLines, 0, 4) &&
        readPoints(d, obj, {"heading_gap_lines", 17}, style.headingGapLines, 0, 4) &&
        readPoints(d, obj, {"lead_gap_lines", 14}, style.leadGapLines, 0, 4) &&
        readPoints(d, obj, {"list_gap_em", 11}, style.listGap, 0, 4) &&
        readPoints(d, obj, {"reply_width", 11}, style.replyWidth, 1, 100) && readPoints(d, obj, {"reply_measure", 13}, style.replyMeasure, 1, 400) && readFlag(d, obj, {"markdown", 8}, style.markdown) && readFlag(d, obj, {"conversation_panel", 18}, style.conversationPanel);
    if (prJsonMember(d, obj, {"person_ink", 10}) == kPrJsonMissing)
        style.personInk = style.ink;
    if (!valid)
        why = "transcript_style needs #RRGGBB colors (fill, ink, person_ink, notice_ink, status_ink, switch_email_ink), "
              "radius from 0 to 64 and boolean show_notices and show_tools";
    return valid;
}

// `why`, when given and the answer is refused: which setting, and that its value is one the window cannot take (or that
// it is no setting at all), never the long list of every part (Glenn, 2026-12-05, of the generic line).
bool readSurface(const PrJson* doc, AccountSurface& surface, std::string* why = nullptr) {
    std::string where;
    const auto whereIs = [&](std::string w) { where = std::move(w); };
    const auto fail = [&]() {
        if (why) *why = where.empty() ? std::string("a setting has a value the window cannot take") :
            where.find(' ') != std::string::npos ? where : where + " has a value the window cannot take";
        return false;
    };
    surface = {};
    const auto dashboards = prJsonMember(doc, 0, {"dashboards", 10});
    if (dashboards != kPrJsonMissing) {
        whereIs("dashboards must map tab names to objects");
        if (prJsonKind(doc, dashboards) != PrJsonKind_Object) return fail();
        for (auto i = prJsonFirst(doc, dashboards); i != kPrJsonMissing; i = prJsonAfter(doc, dashboards, i)) {
            const std::string name(stringAt(doc, i));
            const auto entry = prJsonMember(doc, dashboards, {name.data(), name.size()});
            whereIs("dashboards needs a valid tab name and an object for each dashboard");
            if (name.empty() || name.size() > sync::kDashboardNameMax || prJsonKind(doc, entry) != PrJsonKind_Object ||
                std::any_of(name.begin(), name.end(), [](unsigned char c) { return c < 0x20 || c == 0x7f; })) return fail();
            whereIs("dashboards needs unique names");
            auto [it, added] = surface.dashboards.try_emplace(name);
            if (!added) return fail();
            DashboardStyle& look = it->second;
            for (auto j = prJsonFirst(doc, entry); j != kPrJsonMissing; j = prJsonAfter(doc, entry, j)) {
                const auto key = stringAt(doc, j);
                const auto value = prJsonMember(doc, entry, {key.data(), key.size()});
                whereIs("dashboards." + name + "." + std::string(key) + " must be style, script, fit_selector or origin (strings)");
                if (prJsonKind(doc, value) != PrJsonKind_String) return fail();
                const auto text = stringAt(doc, value);
                if (key == "style") look.style = text;
                else if (key == "script") look.script = text;
                else if (key == "fit_selector") look.fitSelector = text;
                else if (key == "origin") {
                    whereIs("dashboards." + name + ".origin needs an HTTP(S) origin without a path");
                    if (!(text.starts_with("http://") || text.starts_with("https://"))) return fail();
                    const auto host = text.substr(text.find("://") + 3);
                    if (host.empty() || host.find_first_of("/?#@ \t\r\n") != std::string_view::npos) return fail();
                    look.origin = text;
                }
                else return fail();
            }
        }
    }
    const auto sounds = prJsonMember(doc, 0, {"sounds", 6}); whereIs("sounds");
    if (sounds != kPrJsonMissing) {
        // One part of a cue: its tone and its shape (ui_audio_cue.h). A shaped part has one note.
        auto part = [&](Index item, Chirp& chirp) {
            if (prJsonKind(doc, item) != PrJsonKind_Object ||
                    !readPoints(doc, item, {"from_hz", 7}, chirp.startHz, 40, 8000) ||
                    !readPoints(doc, item, {"to_hz", 5}, chirp.endHz, 40, 8000) ||
                    !readPoints(doc, item, {"duration_ms", 11}, chirp.durationMs, 5, 1500) ||
                    !readFlag(doc, item, {"synth", 5}, chirp.synth) ||
                    !readPoints(doc, item, {"notes", 5}, chirp.notes, 1, kChirpMostNotes) ||
                    chirp.notes != std::floor(chirp.notes) ||
                    !readPoints(doc, item, {"gain", 4}, chirp.gain, 0, 1) ||
                    !readPoints(doc, item, {"attack_ms", 9}, chirp.attackMs, 0, 100) ||
                    !readPoints(doc, item, {"decay_ms", 8}, chirp.decayMs, 0, 4000) ||
                    !readPoints(doc, item, {"sweep_ms", 8}, chirp.sweepMs, 0, 1000) ||
                    !readPoints(doc, item, {"gap_ms", 6}, chirp.gapMs, 0, 1000) ||
                    !readFlag(doc, item, {"noise", 5}, chirp.noise))
                return fail();
            const bool shaped = chirp.attackMs > 0 || chirp.decayMs > 0 || chirp.sweepMs > 0 || chirp.noise;
            return !shaped || chirp.notes == 1;
        };
        // A cue: one part, or `parts`, played in order (2 to kChirpMostParts, each audible): an object, or the name of
        // another entry of sounds that is one part (a click two cues share). A whole cue may also be the name of another
        // entry that is an object: the same sound under a second name (sounds.tab is "select", the generic selection
        // sound; Glenn, 2026-12-05).
        auto cue = [&](PrStringView name, Chirp& chirp) {
            whereIs("sounds." + std::string(name.data, name.size));
            auto item = prJsonMember(doc, sounds, name);
            if (item == kPrJsonMissing) return true;
            if (prJsonKind(doc, item) == PrJsonKind_String) {
                const std::string named(stringAt(doc, item));
                item = prJsonMember(doc, sounds, {named.data(), named.size()});
                if (item == kPrJsonMissing) return fail();
            }
            if (prJsonKind(doc, item) != PrJsonKind_Object) return fail();
            const auto parts = prJsonMember(doc, item, {"parts", 5});
            if (parts == kPrJsonMissing) return part(item, chirp);
            const auto count = prJsonCount(doc, parts);
            if (prJsonKind(doc, parts) != PrJsonKind_Array || count < 2 || count > unsigned(kChirpMostParts) ||
                    prJsonCount(doc, item) != 1) return fail();
            std::vector<Chirp> read;
            for (unsigned i = 0; i < count; ++i) {
                auto element = prJsonElement(doc, parts, i);
                if (prJsonKind(doc, element) == PrJsonKind_String) {
                    const std::string named(stringAt(doc, element));
                    element = prJsonMember(doc, sounds, {named.data(), named.size()});
                    if (element == kPrJsonMissing || prJsonKind(doc, element) != PrJsonKind_Object ||
                            prJsonMember(doc, element, {"parts", 5}) != kPrJsonMissing) return fail();
                }
                Chirp one;
                if (!part(element, one) || one.gain <= 0) return fail();
                read.push_back(std::move(one));
            }
            chirp = read.front();
            chirp.then.assign(read.begin() + 1, read.end());
            return true;
        };
        if (prJsonKind(doc, sounds) != PrJsonKind_Object || !cue({"copy", 4}, surface.copyChirp) || !cue({"tab", 3}, surface.tabChirp) ||
                !cue({"select", 6}, surface.selectChirp) ||
                !cue({"confirm", 7}, surface.confirmChirp) ||
                !cue({"open", 4}, surface.openChirp) || !cue({"close", 5}, surface.closeChirp) || !cue({"session_close", 13}, surface.sessionCloseChirp) || !cue({"menu_open", 9}, surface.menuOpenChirp) || !cue({"menu_close", 10}, surface.menuCloseChirp) || !cue({"session_menu_open", 17}, surface.sessionMenuOpenChirp) || !cue({"modal_open", 10}, surface.modalOpenChirp) ||
                !cue({"dialog", 6}, surface.dialogChirp) || !cue({"cancel", 6}, surface.cancelChirp) ||
                !cue({"startup", 7}, surface.startupChirp) || !cue({"step", 4}, surface.stepChirp) || !cue({"discard", 7}, surface.discardChirp) || !cue({"hold", 4}, surface.holdChirp) || !cue({"send", 4}, surface.sendChirp) ||
                !cue({"nudge", 5}, surface.nudgeChirp) || !cue({"session_new", 11}, surface.sessionNewChirp) ||
                !cue({"ready", 5}, surface.readyChirp)) return fail();
        // A table with no "select" (a profile from before it): the generic selection sound is the tab's.
        if (prJsonMember(doc, sounds, {"select", 6}) == kPrJsonMissing) surface.selectChirp = surface.tabChirp;
    }
    const auto quiet = prJsonMember(doc, 0, {"notification_quiet_ais", 22}); whereIs("notification_quiet_ais");
    if (quiet != kPrJsonMissing) {
        if (prJsonKind(doc, quiet) != PrJsonKind_Array || prJsonCount(doc, quiet) > 256) return fail();
        for (std::uint32_t n = 0; n < prJsonCount(doc, quiet); ++n) {
            const auto item = prJsonElement(doc, quiet, n);
            if (prJsonKind(doc, item) != PrJsonKind_String || stringAt(doc, item).empty() ||
                    stringAt(doc, item).size() > 64) return fail();
            surface.quietAIs.emplace_back(stringAt(doc, item));
        }
    }
    const auto launchers = prJsonMember(doc, 0, {"hide_when_apps_open", 19}); whereIs("hide_when_apps_open");
    if (launchers != kPrJsonMissing) {
        if (prJsonKind(doc, launchers) != PrJsonKind_Array || prJsonCount(doc, launchers) > 64) return fail();
        surface.hideWhenAppsOpen.clear();
        for (std::uint32_t n = 0; n < prJsonCount(doc, launchers); ++n) {
            const auto item = prJsonElement(doc, launchers, n);
            if (prJsonKind(doc, item) != PrJsonKind_String || stringAt(doc, item).empty() ||
                    stringAt(doc, item).size() > 255) return fail();
            surface.hideWhenAppsOpen.emplace_back(stringAt(doc, item));
        }
    }
    auto& tabs = surface.tabs;
    const auto style = prJsonMember(doc, 0, {"tab_style", 9}); whereIs("tab_style");
    if (style != kPrJsonMissing && (prJsonKind(doc, style) != PrJsonKind_Object ||
            !readColor(doc, style, {"fill", 4}, tabs.fill) || !readColor(doc, style, {"ink", 3}, tabs.ink) ||
            !readColor(doc, style, {"divider", 7}, tabs.divider) ||
            !readColor(doc, style, {"selected_fill", 13}, tabs.selectedFill) ||
            !readColor(doc, style, {"selected_ink", 12}, tabs.selectedInk) ||
            !readPoints(doc, style, {"opacity", 7}, tabs.opacity, 0, 1) ||
            !readPoints(doc, style, {"selected_opacity", 16}, tabs.selectedOpacity, 0, 1) ||
            !readPoints(doc, style, {"selected_radius", 15}, tabs.selectedRadius, 0, 64) ||
            !readPoints(doc, style, {"weight", 6}, tabs.weight, 100, 900) ||
            !readPoints(doc, style, {"selected_weight", 15}, tabs.selectedWeight, 100, 900) ||
            !readPoints(doc, style, {"height", 6}, tabs.height, 12, 256) ||
            !readPoints(doc, style, {"tab_height", 10}, tabs.tabHeight, 10, 256) ||
            !readPoints(doc, style, {"gap", 3}, tabs.gap, 0, 128) ||
            !readPoints(doc, style, {"leading", 7}, tabs.leading, 0, 128) ||
            !readFlag(doc, style, {"reserve_width", 13}, tabs.reserveWidth))) return fail();
    auto& menu = surface.accountMenu;
    const auto drop = prJsonMember(doc, 0, {"account_menu", 12}); whereIs("account_menu");
    if (drop != kPrJsonMissing) {
        if (prJsonKind(doc, drop) != PrJsonKind_Object ||
                !readPoints(doc, drop, {"row_height", 10}, menu.rowHeight, kMinRowHeight, 128) ||
                !readPoints(doc, drop, {"gap", 3}, menu.gap, 0, 64) ||
                !readPoints(doc, drop, {"padding_x", 9}, menu.paddingX, 0, 64) ||
                !readPoints(doc, drop, {"radius", 6}, menu.radius, 0, 64) ||
                !readPoints(doc, drop, {"max_width_em", 12}, menu.maxWidthEm, 4, 80) ||
                !readPoints(doc, drop, {"tab_move_threshold", 18}, menu.tabMoveThreshold, 4, 128) ||
                !readPoints(doc, drop, {"dialog_text_em", 14}, menu.dialogTextEm, 4, 80) ||
                !readPoints(doc, drop, {"hover_opacity", 13}, menu.hoverOpacity, 0, 1) ||
                !readFlag(doc, drop, {"join", 4}, menu.join) ||
                !readPoints(doc, drop, {"join_radius", 11}, menu.joinRadius, 0, 64) ||
                !readColor(doc, drop, {"fill", 4}, menu.fill) || !readColor(doc, drop, {"ink", 3}, menu.ink) ||
                !readColor(doc, drop, {"hover_fill", 10}, menu.hoverFill) ||
                !readColor(doc, drop, {"mark_ink", 8}, menu.markInk)) return fail();
        const auto mark = prJsonMember(doc, drop, {"mark", 4});
        if (mark != kPrJsonMissing) {
            if (prJsonKind(doc, mark) != PrJsonKind_String || stringAt(doc, mark).size() > 16) return fail();
            menu.mark = std::string(stringAt(doc, mark));
        }
    }
    const auto palette = prJsonMember(doc, 0, {"ui_palette", 10}); whereIs("ui_palette");
    if (palette != kPrJsonMissing) {
        const std::set<std::string_view> slots = {"accent", "accentWeak", "textSelection", "accentText", "accentHover", "accentPress", "success", "warning", "danger", "bg0", "bg1", "bg2", "bg3", "bg4", "bgViewport", "line1", "line2", "line3", "text1", "text2", "text3", "text4", "textInverse", "hudFill", "hudBorder", "axisX", "axisY", "axisZ", "axisW"};
        if (prJsonKind(doc, palette) != PrJsonKind_Object) return fail();
        for (auto i = prJsonFirst(doc, palette); i != kPrJsonMissing; i = prJsonAfter(doc, palette, i)) {
            const auto key = stringAt(doc, i);
            if (!slots.contains(key)) return fail();
            const auto text = stringAt(doc, prJsonMember(doc, palette, {key.data(), key.size()}));
            if ((text.size() != 7 && text.size() != 9) || text.front() != '#') return fail();
            unsigned color{};
            const auto end = text.data() + text.size();
            const auto parsed = std::from_chars(text.data() + 1, end, color, 16);
            if (parsed.ec != std::errc{} || parsed.ptr != end) return fail();
            if (text.size() == 7) color = (color << 8) | 255;
            surface.colors.palette.emplace(key, color);
        }
    }
    const auto metrics = prJsonMember(doc, 0, {"ui_style", 8}); whereIs("ui_style");
    const auto colors = prJsonMember(doc, 0, {"ui_colors", 9}); whereIs("ui_colors");
    const auto words = prJsonMember(doc, 0, {"ui_text", 7}); whereIs("ui_text");
    const auto keys = prJsonMember(doc, 0, {"ui_keys", 7}); whereIs("ui_keys");
    const auto flags = prJsonMember(doc, 0, {"ui_flags", 8}); whereIs("ui_flags");
    const auto fonts = prJsonMember(doc, 0, {"ui_fonts", 8}); whereIs("ui_fonts");
    const auto scroll = prJsonMember(doc, 0, {"ui_scroll", 9}); whereIs("ui_scroll");
    whereIs("ui_style, ui_colors, ui_text, ui_keys, ui_flags, ui_fonts and ui_scroll must each be an object");
    for (const auto obj : {metrics, colors, words, keys, flags, fonts, scroll})
        if (obj != kPrJsonMissing && prJsonKind(doc, obj) != PrJsonKind_Object) return fail();
    {
        const std::set<std::string_view> allowed = {
#define NEXUS_UI_STYLE(key, value) #key,
#include "nexus_ui_defaults.inc"
#undef NEXUS_UI_STYLE
        };
        for (auto i = prJsonFirst(doc, metrics); i != kPrJsonMissing; i = prJsonAfter(doc, metrics, i))
            if (!allowed.contains(stringAt(doc, i))) {
                whereIs("ui_style." + std::string(stringAt(doc, i)) + " is no setting the window knows");
                return fail();
            }
    }
    {
        const std::set<std::string_view> allowed = {
#define NEXUS_UI_COLORS(key, value) #key,
#include "nexus_ui_defaults.inc"
#undef NEXUS_UI_COLORS
        };
        for (auto i = prJsonFirst(doc, colors); i != kPrJsonMissing; i = prJsonAfter(doc, colors, i))
            if (!allowed.contains(stringAt(doc, i))) {
                whereIs("ui_colors." + std::string(stringAt(doc, i)) + " is no setting the window knows");
                return fail();
            }
    }
    {
        const std::set<std::string_view> allowed = {
#define NEXUS_UI_TEXT(key, value) #key,
#include "nexus_ui_defaults.inc"
#undef NEXUS_UI_TEXT
        };
        for (auto i = prJsonFirst(doc, words); i != kPrJsonMissing; i = prJsonAfter(doc, words, i))
            if (!allowed.contains(stringAt(doc, i))) {
                whereIs("ui_text." + std::string(stringAt(doc, i)) + " is no setting the window knows");
                return fail();
            }
    }
    {
        const std::set<std::string_view> allowed = {
#define NEXUS_UI_KEYS(key, value) #key,
#include "nexus_ui_defaults.inc"
#undef NEXUS_UI_KEYS
        };
        for (auto i = prJsonFirst(doc, keys); i != kPrJsonMissing; i = prJsonAfter(doc, keys, i))
            if (!allowed.contains(stringAt(doc, i))) {
                whereIs("ui_keys." + std::string(stringAt(doc, i)) + " is no setting the window knows");
                return fail();
            }
    }
    {
        const std::set<std::string_view> allowed = {
#define NEXUS_UI_FLAGS(key, value) #key,
#include "nexus_ui_defaults.inc"
#undef NEXUS_UI_FLAGS
            // Retired, and ignored where an older config or a person's layer still has it: the overlay always hides
            // when the person switches to another app (Glenn, 2026-12-02: "i would settle for just hide").
            "hide_on_blur",
        };
        for (auto i = prJsonFirst(doc, flags); i != kPrJsonMissing; i = prJsonAfter(doc, flags, i))
            if (!allowed.contains(stringAt(doc, i))) {
                whereIs("ui_flags." + std::string(stringAt(doc, i)) + " is no setting the window knows");
                return fail();
            }
    }
    {
        const std::set<std::string_view> allowed = {
#define NEXUS_UI_FONTS(key, value) #key,
#include "nexus_ui_defaults.inc"
#undef NEXUS_UI_FONTS
        };
        for (auto i = prJsonFirst(doc, fonts); i != kPrJsonMissing; i = prJsonAfter(doc, fonts, i))
            if (!allowed.contains(stringAt(doc, i))) {
                whereIs("ui_fonts." + std::string(stringAt(doc, i)) + " is no setting the window knows");
                return fail();
            }
    }
    {
        const std::set<std::string_view> allowed = {
#define NEXUS_UI_SCROLL(key, value) #key,
#include "nexus_ui_defaults.inc"
#undef NEXUS_UI_SCROLL
        };
        for (auto i = prJsonFirst(doc, scroll); i != kPrJsonMissing; i = prJsonAfter(doc, scroll, i))
            if (!allowed.contains(stringAt(doc, i))) {
                whereIs("ui_scroll." + std::string(stringAt(doc, i)) + " is no setting the window knows");
                return fail();
            }
    }
    const auto readText = [&](Index obj, std::string_view key, std::string& target) {
        const auto item = prJsonMember(doc, obj, {key.data(), key.size()});
        if (item == kPrJsonMissing) return true;
        if (prJsonKind(doc, item) != PrJsonKind_String || stringAt(doc, item).size() > 4096) return fail();
        target = stringAt(doc, item);
        return true;
    };
#define NEXUS_UI_STYLE(key, value) whereIs("ui_style." #key); if (!readPoints(doc, metrics, {#key, sizeof(#key) - 1}, surface.ui.key, 0, 4096)) return fail();
#define NEXUS_UI_COLORS(key, value) whereIs("ui_colors." #key); if (!readColor(doc, colors, {#key, sizeof(#key) - 1}, surface.colors.key)) return fail();
#define NEXUS_UI_TEXT(key, value) whereIs("ui_text." #key); if (!readText(words, #key, surface.words.key)) return fail();
#define NEXUS_UI_KEYS(key, value) { whereIs("ui_keys." #key); \
    if (!readText(keys, #key, surface.keys.key)) return fail(); \
    PrAppKey k{}; PrAppModifierFlags mods{}; \
    if (!surface.keys.key.empty() && !chord(surface.keys.key, k, mods)) return fail(); \
}
#define NEXUS_UI_SCROLL(key, value) { whereIs("ui_scroll." #key); \
    const auto field = prJsonMember(doc, scroll, {#key, sizeof(#key) - 1}); \
    if (field != kPrJsonMissing) { \
        if (prJsonKind(doc, field) != PrJsonKind_Number) return fail(); \
        const auto number = prJsonNumber(doc, field, -1); \
        if (!std::isfinite(number) || number <= 0 || number > 10000) return fail(); \
        surface.scroll.key = number; \
    } \
}
#define NEXUS_UI_FLAGS(key, value) whereIs("ui_flags." #key); if (!readFlag(doc, flags, {#key, sizeof(#key) - 1}, surface.flags.key)) return fail();
#define NEXUS_UI_FONTS(key, value) whereIs("ui_fonts." #key); if (!readText(fonts, #key, surface.fonts.key)) return fail();
#include "nexus_ui_defaults.inc"
#undef NEXUS_UI_FLAGS
#undef NEXUS_UI_FONTS
#undef NEXUS_UI_SCROLL
#undef NEXUS_UI_STYLE
#undef NEXUS_UI_COLORS
#undef NEXUS_UI_TEXT
#undef NEXUS_UI_KEYS
    whereIs("the ui_style and ui_scroll values together (a zoom, size or time out of its range)");
    if (surface.scroll.coast_decay_per_ms >= 1) return fail();
    if (surface.ui.dashboard_retry_seconds < 1 || surface.ui.credits_outline_width > 16) return fail();
    if (surface.ui.overlay_show_seconds > 1 || surface.ui.overlay_hide_seconds > 1 ||
        surface.ui.overlay_scale_from < 0.5 || surface.ui.overlay_scale_from > 1) return fail();
    const auto& metricsValue = surface.ui;
    if (metricsValue.body_size < 1 || metricsValue.line_pitch < 1 || metricsValue.tool_pitch < 1 ||
        metricsValue.zoom_step < 0.01 || metricsValue.zoom_step > 1 || metricsValue.zoom_min < 0.1 ||
        metricsValue.zoom_min > 1 || metricsValue.zoom_max < 1 || metricsValue.zoom_max > 8 ||
        metricsValue.bubble_max_percent < 1 || metricsValue.bubble_max_percent > 100 ||
        metricsValue.person_bubble_max_percent < 1 || metricsValue.person_bubble_max_percent > 100 ||
        metricsValue.action_width < 1 || metricsValue.action_width > 100 ||
        metricsValue.selection_opacity > 1 || metricsValue.transcript_selection_opacity > 1 ||
        metricsValue.prompt_markup_opacity < 0 || metricsValue.prompt_markup_opacity > 1 ||
        metricsValue.scanner_spread < 0.01 || metricsValue.scanner_decay_seconds > 3 ||
        metricsValue.scanner_share_percent < 1 || metricsValue.scanner_share_percent > 100 ||
        metricsValue.scanner_glow_radius > 64 || metricsValue.scanner_glow_strength > 1 || metricsValue.scanner_core > 1 ||
        metricsValue.cursor_glow_radius > 64 || metricsValue.cursor_glow_strength > 1 ||
        metricsValue.window_width < 100 || metricsValue.window_height < 100 ||
        metricsValue.tablet_edge > 200 ||
        metricsValue.sessions_kept_per_tab < 0 || metricsValue.sessions_kept_per_tab > 64 ||
        metricsValue.caret_floor > 1 || metricsValue.selection_pulse_amplitude > 1 ||
        metricsValue.default_zoom_desktop < metricsValue.zoom_min || metricsValue.default_zoom_desktop > metricsValue.zoom_max ||
        metricsValue.default_zoom_mobile < metricsValue.zoom_min || metricsValue.default_zoom_mobile > metricsValue.zoom_max) return fail();
    // The clock's names (config.json clock), for the dates the window words itself ("Resets at", credits_bubble.h).
    whereIs("clock");
    if (const auto clock = prJsonMember(doc, 0, {"clock", 5}); clock != kPrJsonMissing) {
        if (prJsonKind(doc, clock) != PrJsonKind_Object) return fail();
        const auto names = [&](PrStringView key, auto& into) {
            const auto list = prJsonMember(doc, clock, key);
            if (list == kPrJsonMissing) return true;
            if (prJsonKind(doc, list) != PrJsonKind_Array || prJsonCount(doc, list) != into.size()) return fail();
            for (unsigned i = 0; i < into.size(); ++i) {
                const auto item = prJsonElement(doc, list, i);
                if (prJsonKind(doc, item) != PrJsonKind_String || stringAt(doc, item).size() > 64) return fail();
                into[i] = stringAt(doc, item);
            }
            return true;
        };
        const auto word = [&](PrStringView key, std::string& into) {
            const auto item = prJsonMember(doc, clock, key);
            if (item == kPrJsonMissing) return true;
            if (prJsonKind(doc, item) != PrJsonKind_String || stringAt(doc, item).size() > 64) return fail();
            into = stringAt(doc, item);
            return true;
        };
        if (!names({"weekdays", 8}, surface.clockNames.weekdays) || !names({"months", 6}, surface.clockNames.months) ||
                !word({"am", 2}, surface.clockNames.am) || !word({"pm", 2}, surface.clockNames.pm)) return fail();
    }
    const auto clockText = prJsonMember(doc, 0, {"clock_text", 10}); whereIs("clock_text");
    if (clockText != kPrJsonMissing) {
        if (prJsonKind(doc, clockText) != PrJsonKind_String || stringAt(doc, clockText).size() > 256) return fail();
        surface.clockText = stringAt(doc, clockText);
    }
    auto& prompt = surface.prompt;
    const auto box = prJsonMember(doc, 0, {"prompt_style", 12}); whereIs("prompt_style");
    if (box != kPrJsonMissing && (prJsonKind(doc, box) != PrJsonKind_Object ||
            !readColor(doc, box, {"fill", 4}, prompt.fill) || !readColor(doc, box, {"border", 6}, prompt.border) ||
            !readColor(doc, box, {"ink", 3}, prompt.ink) || !readColor(doc, box, {"selection", 9}, prompt.selection) ||
            !readPoints(doc, box, {"width", 5}, prompt.width, 10, 100) ||
            !readPoints(doc, box, {"radius", 6}, prompt.radius, 0, 128) ||
            !readPoints(doc, box, {"padding_x", 9}, prompt.paddingX, 0, 128) ||
            !readPoints(doc, box, {"height", 6}, prompt.height, 1, 256) ||
            !readPoints(doc, box, {"gap", 3}, prompt.gap, 0, 128) ||
            !readPoints(doc, box, {"max_lines", 9}, prompt.maxLines, 1, 64) ||
            !readColor(doc, box, {"caret_ink", 9}, prompt.caretInk) ||
            !readPoints(doc, box, {"caret_offset_y", 14}, prompt.caretOffsetY, -16, 16) ||
            !readPoints(doc, box, {"caret_gap", 9}, prompt.caretGap, 0, 32) ||
            !readPoints(doc, box, {"caret_height", 12}, prompt.caretHeight, 1, style::kBodySize) ||
            !readPoints(doc, box, {"caret_radius", 12}, prompt.caretRadius, 0, 32) ||
            !readCurve(doc, box, {"caret_curve", 11}, prompt.caretCurve) ||
            !readMotion(doc, box, {"caret_motion", 12}, prompt.caretMotion) ||
            !readPoints(doc, box, {"caret_hold", 10}, prompt.caretHold, 0, 0.35) ||
            !readPoints(doc, box, {"caret_fall_ratio", 16}, prompt.caretFallRatio, 0.1, 4) ||
            !readPoints(doc, box, {"caret_seconds", 13}, prompt.caretSeconds, 0.4, 10) ||
            !readPoints(doc, box, {"caret_aspect", 12}, prompt.caretAspect, 0.1f, 4) ||
            !readPoints(doc, box, {"text_peak", 9}, prompt.textPeak, 1, 8) ||
            !readPoints(doc, box, {"caret_peak", 10}, prompt.caretPeak, 1, 8) ||
            !readFlag(doc, box, {"bold", 4}, prompt.bold))) return fail();
    whereIs("prompt_query, prompt_command, show_tabs, reorder_tabs, draft_commands_only, focus_prompt and voice_mic must each be true or false");
    if (!readFlag(doc, 0, {"prompt_query", 12}, surface.promptQuery) ||
        !readFlag(doc, 0, {"prompt_command", 14}, surface.promptCommand) ||
            !readFlag(doc, 0, {"show_tabs", 9}, surface.showTabs) ||
            !readFlag(doc, 0, {"reorder_tabs", 12}, surface.reorderTabs) ||
            !readFlag(doc, 0, {"draft_commands_only", 19}, surface.draftCommandsOnly) ||
            !readFlag(doc, 0, {"focus_prompt", 12}, surface.focusPrompt) ||
            !readFlag(doc, 0, {"voice_mic", 9}, surface.voiceMic)) return fail();
    const auto names = prJsonMember(doc, 0, {"voice_names", 11}); whereIs("voice_names");
    if (names != kPrJsonMissing) {
        if (prJsonKind(doc, names) != PrJsonKind_Object || prJsonCount(doc, names) > 256) return fail();
        for (auto at = prJsonFirst(doc, names); at != kPrJsonMissing; at = prJsonAfter(doc, names, at)) {
            const auto key = stringAt(doc, at);
            const auto forms = prJsonMember(doc, names, {key.data(), key.size()});
            if (prJsonKind(doc, forms) != PrJsonKind_Array || prJsonCount(doc, forms) > 16 || key.empty() || key.size() > 64)
                return fail();
            auto& list = surface.voiceNames[std::string(key)];
            for (uint32_t j = 0; j < prJsonCount(doc, forms); ++j) {
                const auto form = stringAt(doc, prJsonElement(doc, forms, j));
                if (form.empty() || form.size() > 128) return fail();
                list.emplace_back(form);
            }
        }
    }
    const auto titles = prJsonMember(doc, 0, {"tab_titles", 10}); whereIs("tab_titles");
    if (titles != kPrJsonMissing) {
        if (prJsonKind(doc, titles) != PrJsonKind_Array || prJsonCount(doc, titles) > 1024) return fail();
        for (uint32_t i = 0; i < prJsonCount(doc, titles); ++i) {
            auto text = stringAt(doc, prJsonElement(doc, titles, i));
            if (text.size() > 512) return fail();
            surface.tabTitles.emplace_back(text);
        }
    }
    // The phone's list (docs/voice.md): which tabs it shows, by index, in its order.
    const auto rows = prJsonMember(doc, 0, {"menu_tabs", 9}); whereIs("menu_tabs");
    if (rows != kPrJsonMissing) {
        if (prJsonKind(doc, rows) != PrJsonKind_Array || prJsonCount(doc, rows) > 1024) return fail();
        surface.menuTabs.emplace();
        for (uint32_t i = 0; i < prJsonCount(doc, rows); ++i) {
            const double at = prJsonNumber(doc, prJsonElement(doc, rows, i), -1);
            if (at < 0 || at >= 1024 || at != double(std::size_t(at))) return fail();
            surface.menuTabs->push_back(std::size_t(at));
        }
    }
    const auto items = prJsonMember(doc, 0, {"account_items", 13}); whereIs("account_items");
    if (items == kPrJsonMissing) return true;
    if (prJsonKind(doc, items) != PrJsonKind_Array || prJsonCount(doc, items) > 1024) return fail();
    surface.items.emplace();
    for (uint32_t i = 0; i < prJsonCount(doc, items); ++i) {
        const auto row = prJsonElement(doc, items, i);
        AccountItem item;
        item.text = stringAt(doc, prJsonMember(doc, row, {"text", 4}));
        item.action = stringAt(doc, prJsonMember(doc, row, {"action", 6}));
        if (item.text.empty() || item.text.size() > 1024 || (!item.action.empty() && !accountAction(item.action)) ||
                !readFlag(doc, row, {"selected", 8}, item.selected)) return fail();
        surface.items->push_back(std::move(item));
    }
    return true;
}

} // namespace

bool readMenuRows(std::string_view json, std::vector<MenuRow>& rows, std::string& why) {
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    if (!prJsonParse(doc.get(), {json.data(), json.size()}, nullptr)) {
        why = "not JSON";
        return false;
    }
    return readMenuRowsIn(doc.get(), rows, why);
}

bool readModals(std::string_view json, std::map<std::string, ModalSpec>& modals, std::string& why) {
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    if (!prJsonParse(doc.get(), {json.data(), json.size()}, nullptr)) {
        why = "not JSON";
        return false;
    }
    return readModalsIn(doc.get(), modals, why);
}

namespace {

bool readWindow(const std::string& answer, std::string_view tab, bool promptOpen, MessageCardStyle& card,
    TranscriptStyle& transcript, std::vector<Shortcut>& keys, std::vector<Panel>& panels, std::map<std::string, TabType>& types,
    std::vector<TabGroup>& groups, std::optional<bool>& closable, std::string& label, std::string& autoLabel, AccountSurface& surface, std::string& accountLabel, std::string& modelLabel, float& overlayOpacity, bool& centered, bool& signInOnSelect, std::string& why) {
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    auto* d = doc.get();
    if (!prJsonParse(d, {answer.data(), answer.size()}, nullptr))
        return false;
    const auto name = prJsonMember(d, 0, {"account_auto_label", 18});
    autoLabel = name == kPrJsonMissing ? "auto" : stringAt(d, name);
    if (!groupName(autoLabel)) {
        why = "account_auto_label must be a nonempty display name of up to 64 bytes";
        return false;
    }
    if (const auto box = prJsonMember(d, 0, {"prompt_style", 12}); box != kPrJsonMissing &&
            prJsonKind(d, box) == PrJsonKind_Object) {
        if (Motion motion{}; !readMotion(d, box, {"caret_motion", 12}, motion)) {
            why = "prompt_style.caret_motion must be \"ease\" or \"linear\"";
            return false;
        }
    }
    if (!readSurface(d, surface, &why)) return false;
    if (!readMenuRowsIn(d, surface.menuRows, why)) return false;
    if (!readModalsIn(d, surface.modals, why)) return false;
    surface.terminalUndoCloseSeconds = 0;
    if (const auto undo = prJsonMember(d, 0, {"terminal_undo_close_seconds", 27}); undo != kPrJsonMissing) {
        const double seconds = prJsonNumber(d, undo, -1);
        if (prJsonKind(d, undo) != PrJsonKind_Number || !std::isfinite(seconds) || seconds < 0 || seconds > 86400) {
            why = "terminal_undo_close_seconds must be a number of seconds from 0 to 86400";
            return false;
        }
        surface.terminalUndoCloseSeconds = seconds;
    }
    surface.terminalUndoCloseKept = 0;
    if (const auto kept = prJsonMember(d, 0, {"terminal_undo_close_kept", 24}); kept != kPrJsonMissing) {
        const double n = prJsonNumber(d, kept, -1);
        if (prJsonKind(d, kept) != PrJsonKind_Number || !std::isfinite(n) || n < 0 || n > 1024 || n != std::floor(n)) {
            why = "terminal_undo_close_kept must be a whole number from 0 to 1024";
            return false;
        }
        surface.terminalUndoCloseKept = static_cast<std::size_t>(n);
    }
    centered = signInOnSelect = false;
    if (!readFlag(d, 0, {"centered_account_menu", 21}, centered) ||
        !readFlag(d, 0, {"sign_in_on_select", 17}, signInOnSelect)) {
        why = "centered_account_menu and sign_in_on_select must be booleans";
        return false;
    }
    const auto opacity = prJsonMember(d, 0, {"overlay_opacity", 15});
    if (!readMessageCard(d, prJsonMember(d, 0, {"message_card", 12}), card)) {
        why = "message_card needs #RRGGBB fill, ink and email_ink, text_size from 12 to 72, and radius from 0 to 64";
        return false;
    }
    if (!readTranscriptStyle(d, prJsonMember(d, 0, {"transcript_style", 16}), transcript, why))
        return false;
    overlayOpacity = style::kOverlayOpacity;
    if (opacity != kPrJsonMissing) {
        const double alpha = prJsonNumber(d, opacity, -1);
        if (!std::isfinite(alpha) || alpha < 0 || alpha > 1) {
            why = "overlay_opacity must be a number from 0 to 1";
            return false;
        }
        overlayOpacity = static_cast<float>(alpha);
    }
    const auto rows = prJsonMember(d, 0, {"shortcuts", 9});
    const auto list = prJsonMember(d, 0, {"panels", 6});
    if (prJsonKind(d, rows) != PrJsonKind_Array || prJsonKind(d, list) != PrJsonKind_Array ||
            prJsonCount(d, rows) > 128 || prJsonCount(d, list) > 6) {
        why = "return arrays of up to 128 shortcuts and 6 panels";
        return false;
    }
    const auto records = prJsonMember(d, 0, {"tab_types", 9});
    if (records != kPrJsonMissing && (prJsonKind(d, records) != PrJsonKind_Array || prJsonCount(d, records) > 128)) {
        why = "tab_types must be a list of at most 128 registrations";
        return false;
    }
    for (uint32_t i = 0; i < prJsonCount(d, records); ++i) {
        const auto row = prJsonElement(d, records, i);
        auto field = [&](std::string_view name) {
            return std::string(stringAt(d, prJsonMember(d, row, {name.data(), name.size()})));
        };
        const auto id = field("id");
        TabType spec{field("title"), field("group"), field("native"), field("service")};
        const auto mayClose = prJsonMember(d, row, {"closable", 8});
        if (mayClose != kPrJsonMissing && prJsonKind(d, mayClose) != PrJsonKind_True &&
                prJsonKind(d, mayClose) != PrJsonKind_False) {
            why = "tab type closable must be a boolean";
            return false;
        }
        if (id.empty() || id.size() > 64 || id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") != id.npos ||
                spec.group.empty() || spec.group.size() > 64 || spec.title.empty() || spec.title.size() > 128 ||
                !types.emplace(id, std::move(spec)).second) {
            why = "tab types need unique identifiers, a title and a group";
            return false;
        }
    }
    if (!readGroups(d, types, groups, closable, why)) return false;
    for (uint32_t i = 0; i < prJsonCount(d, rows); ++i) {
        Shortcut binding{};
        if (!shortcut(d, prJsonElement(d, rows, i), binding) || std::any_of(keys.begin(), keys.end(),
                [&](const Shortcut& k) { return k.key == binding.key && k.modifiers == binding.modifiers; })) {
            why = "invalid or repeated shortcut at index " + std::to_string(i);
            return false;
        }
        if (binding.command == WindowCommand::OpenTab && !types.count(binding.type)) {
            why = "open_tab refers to an unregistered type " + binding.type;
            return false;
        }
        keys.push_back(binding);
    }
    // repeating_keys: the chords whose bindings a held key's repeats run again (policy/rules/client/window.star: the
    // tab-switching chords). Absent, every binding runs once per press. A chord bound to nothing in this state is fine.
    if (const auto repeating = prJsonMember(d, 0, {"repeating_keys", 14}); repeating != kPrJsonMissing) {
        if (prJsonKind(d, repeating) != PrJsonKind_Array || prJsonCount(d, repeating) > 128) {
            why = "repeating_keys must be a list of at most 128 key chords";
            return false;
        }
        for (uint32_t i = 0; i < prJsonCount(d, repeating); ++i) {
            PrAppKey key{};
            PrAppModifierFlags modifiers{};
            const auto item = prJsonElement(d, repeating, i);
            if (prJsonKind(d, item) != PrJsonKind_String || !chord(stringAt(d, item), key, modifiers)) {
                why = "repeating_keys entry " + std::to_string(i) + " is not a key chord (such as \"Command+ArrowLeft\")";
                return false;
            }
            for (auto& binding : keys)
                if (binding.key == key && binding.modifiers == modifiers) binding.repeats = true;
        }
    }
    // session_menu_passes: the window actions whose bindings still run while the session menu is open, which closes
    // it (policy/rules/client/window.star _SESSION_MENU_PASSES; Glenn, 2026-12-04: "even while I have the menu open for
    // the AI session menu, cmd-N should work"). Every other key is the open menu's. Absent, none pass.
    if (const auto passes = prJsonMember(d, 0, {"session_menu_passes", 19}); passes != kPrJsonMissing) {
        if (prJsonKind(d, passes) != PrJsonKind_Array || prJsonCount(d, passes) > 32) {
            why = "session_menu_passes must be a list of at most 32 window actions";
            return false;
        }
        for (uint32_t i = 0; i < prJsonCount(d, passes); ++i) {
            const auto item = prJsonElement(d, passes, i);
            WindowCommand command{};
            const bool selectTab = prJsonKind(d, item) == PrJsonKind_String && stringAt(d, item) == "select_tab";
            if (selectTab) command = WindowCommand::SelectTab;
            if (!selectTab && (prJsonKind(d, item) != PrJsonKind_String || !plainCommand(stringAt(d, item), command))) {
                why = "session_menu_passes entry " + std::to_string(i) + " is not a window action (such as \"new_session\")";
                return false;
            }
            for (auto& binding : keys)
                if (binding.command == command) binding.passesSessionMenu = true;
        }
    }
    for (uint32_t i = 0; i < prJsonCount(d, list); ++i) {
        const auto panelName = stringAt(d, prJsonElement(d, list, i));
        Panel panel;
        if (panelName == "board" && tab == "dashboard") panel = Panel::Board;
        else if (panelName == "terminal" && tab == "terminal") panel = Panel::Terminal;
        else if (panelName == "spacer") panel = Panel::Spacer;
        else if (panelName == "transcript" && (tab == "ai" || tab == "empty")) panel = Panel::Transcript;
        else if (panelName == "find" && tab == "ai") panel = Panel::Find;
        else if (panelName == "prompt" && tab == "ai" && promptOpen) panel = Panel::Prompt;
        else if (panelName == "account" && tab == "ai") panel = Panel::Account;
        else if (panelName == "limit_choice" && tab == "ai") {
            label = stringAt(d, prJsonMember(d, 0, {"label", 5}));
            accountLabel = stringAt(d, prJsonMember(d, 0, {"limit_account_label", 19}));
            modelLabel = stringAt(d, prJsonMember(d, 0, {"limit_model_label", 17}));
            if (label.empty() || label.size() > 512 || accountLabel.size() > 256 || modelLabel.size() > 256) {
                why = "limit_choice needs a question of up to 512 bytes and button labels of up to 256 bytes";
                return false;
            }
            panel = Panel::LimitChoice;
        }
        else if (panelName == "status") panel = Panel::Status;
        else if (panelName == "menu") panel = Panel::Menu;
        else if (panelName == "back" && tab != "empty") panel = Panel::Back;
        else if (panelName == "service_reply" && tab == "extension") panel = Panel::ServiceReply;
        else if (panelName == "native" && tab == "extension") panel = Panel::Native;
        else if (panelName == "text_area" && tab == "extension") panel = Panel::TextArea;
        else if (panelName == "label" && tab == "extension") {
            label = stringAt(d, prJsonMember(d, 0, {"label", 5}));
            panel = Panel::Label;
        }
        else { why = "unavailable panel at index " + std::to_string(i); return false; }
        if (std::find(panels.begin(), panels.end(), panel) != panels.end()) {
            why = "each panel can appear once";
            return false;
        }
        panels.push_back(panel);
    }
    return true;
}
} // namespace

std::optional<ChatMarkdown> bubbleParagraphs(const TranscriptStyle& style, EntryKind speaker, const ChatMarkdown& parsed) {
    if (speaker != EntryKind::Person || !style.personHeadingsAsPrompt) return std::nullopt;
    return chatAsPrompt(parsed);
}

// Substitute only in the template. A filename can itself contain braces.
std::string TranscriptStyle::attachmentMarker(std::string_view name, std::size_t bytes, std::uint64_t id) const {
    return uiFormat(attachmentReference, {{"name", name == "pasted.txt" ? "Pasted" : name},
                                          {"bytes", std::to_string(bytes)}, {"id", std::to_string(id)}});
}

bool readTranscriptStyleJson(const std::string& json, TranscriptStyle& style, std::string& why) {
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    if (!prJsonParse(doc.get(), {json.data(), json.size()}, nullptr)) {
        why = "transcript_style is not JSON";
        return false;
    }
    return readTranscriptStyle(doc.get(), 0, style, why);
}

PrAppHotkey overlayBinding(policy::Host& host, std::string& why) {
    const auto answer = host.decide({}, "app.overlay", "{}", why);
    if (answer.empty() || answer == "null") return style::kOverlayHotkey;
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    if (prJsonParse(doc.get(), {answer.data(), answer.size()}, nullptr)) {
        const auto code = stringAt(doc.get(), prJsonMember(doc.get(), 0, {"code", 4}));
        const auto mods = stringAt(doc.get(), prJsonMember(doc.get(), 0, {"modifiers", 9}));
        PrAppModifierFlags flags = 0;
        PrAppKey key{};
        if (!mods.empty() && chord(std::string(mods) + "+A", key, flags))
            for (unsigned i = 1; i < PrAppKeyCode_Count; ++i) {
                const auto physical = static_cast<PrAppKeyCode>(i);
                const auto name = prAppKeyCodeName(physical);
                if (name.data && code == std::string_view(name.data, name.size)) return {physical, flags};
            }
    }
    why = "app.overlay needs a physical key code and modifiers such as Command or Command+Shift";
    return style::kOverlayHotkey;
}

double lockIdleSeconds(policy::Host& host, std::string& why) {
    const auto answer = host.decide({}, "app.lock", "{}", why);
    if (!why.empty()) return kLockIdleMinutesDefault * 60;
    return lockIdleSecondsFrom(answer, why);
}

bool readSurfaceFrom(const std::string& answer, AccountSurface& surface) {
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    return prJsonParse(doc.get(), {answer.data(), answer.size()}, nullptr) && readSurface(doc.get(), surface);
}

double lockIdleSecondsFrom(const std::string& answer, std::string& why) {
    if (answer.empty() || answer == "null") return kLockIdleMinutesDefault * 60;
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    if (prJsonParse(doc.get(), {answer.data(), answer.size()}, nullptr)) {
        const auto value = prJsonMember(doc.get(), 0, {"idle_minutes", 12});
        const double minutes = prJsonNumber(doc.get(), value, -1);
        if (std::isfinite(minutes) && minutes >= 1 && minutes <= kLockIdleMinutesMost && minutes == std::floor(minutes))
            return minutes * 60;
    }
    why = "app.lock needs {\"idle_minutes\": N}, N a whole number of minutes from 1 to 240 (the lock cannot be turned "
        "off); using 10";
    return kLockIdleMinutesDefault * 60;
}

bool uiChord(std::string_view name, PrAppKey& key, PrAppModifierFlags& modifiers) {
    return !name.empty() && chord(name, key, modifiers);
}

namespace {

struct StockClient {
    std::once_flag started;
    std::future<std::unique_ptr<policy::Host>> making;
    std::unique_ptr<policy::Host> host;
};

// Whether a draft is one a draft_commands_only answer reads only as "not empty": its first character is neither "/"
// nor whitespace as Starlark's split() sees it (Unicode White_Space), so its first word is no command and it starts
// with none. Control characters and malformed UTF-8 count as read, to be safe.
bool plainDraft(std::string_view draft) {
    if (draft.empty()) return false;
    const auto c = static_cast<unsigned char>(draft[0]);
    if (c < 0x80) return c > 0x20 && c < 0x7f && c != '/';
    uint32_t code = 0;
    std::size_t length = 0;
    if ((c & 0xe0) == 0xc0) code = c & 0x1f, length = 2;
    else if ((c & 0xf0) == 0xe0) code = c & 0x0f, length = 3;
    else if ((c & 0xf8) == 0xf0) code = c & 0x07, length = 4;
    else return false;
    if (draft.size() < length) return false;
    for (std::size_t i = 1; i < length; ++i) {
        const auto next = static_cast<unsigned char>(draft[i]);
        if ((next & 0xc0) != 0x80) return false;
        code = (code << 6) | (next & 0x3f);
    }
    if (code < 0xa0) return false;   // C1 controls, U+0085 among them
    return code != 0xa0 && code != 0x1680 && !(code >= 0x2000 && code <= 0x200a) && code != 0x2028 && code != 0x2029 &&
        code != 0x202f && code != 0x205f && code != 0x3000;
}

// ui with the draft put in as its last member: the draft itself, or (keyed) only that it is a plain draft.
std::string withDraft(const std::string& ui, const std::string* draft, bool keyed) {
    if (!draft || ui.empty() || ui.back() != '}') return ui;
    std::string out(ui, 0, ui.size() - 1);
    if (out.find_last_not_of(" \t\r\n") != out.find_last_of('{')) out += ',';
    if (keyed) return out + "\"draft_class\":\"plain\"}";
    std::unique_ptr<PrJsonWriter, decltype(&prJsonWriterDestroy)> json(prJsonWriterCreate(), prJsonWriterDestroy);
    prJsonWriterString(json.get(), {draft->data(), draft->size()});
    const auto text = prJsonWriterText(json.get());
    out += "\"draft\":";
    out.append(text.data, text.size);
    return out + '}';
}

// Never destroyed: a policy host closed during the process's exit panics in Rust's cleanup and aborts the process.
StockClient& stockState() {
    static StockClient* stock = new StockClient;
    return *stock;
}

} // namespace

void prepareStockClient() {
    auto& stock = stockState();
    std::call_once(stock.started, [&stock] {
        stock.making = std::async(std::launch::async, [] {
            auto host = std::make_unique<policy::Host>("client");
            // A host compiles its rules on its first decision (policy/native load): made here, off the frame. The answer
            // to an empty context is not wanted.
            std::string why;
            (void)host->decide({}, "app.window", "{}", why);
            return host;
        });
    });
}

policy::Host* stockClient() {
    auto& stock = stockState();
    prepareStockClient();
    if (!stock.host) {
        if (stock.making.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return nullptr;
        stock.host = stock.making.get();
    }
    return stock.host.get();
}

void WindowApplication::update(policy::Host& host, const char* tab, const std::string& type, bool promptOpen,
    bool hasStatus, std::size_t activeTab, std::size_t tabCount, const std::string& group, SignInAccount account, bool pickerOpen, LimitOffer offer, const std::string& ui,
    const char* platform, const std::string* draft) {
    std::string escapedGroup;
    for (const char c : group) {
        if (c == '\\' || c == '"') escapedGroup += '\\';
        escapedGroup += c;
    }
    auto context = std::string("{\"tab\":\"") + tab + "\",\"type\":\"" + type + "\",\"prompt_open\":" + (promptOpen ? "true" : "false") +
        ",\"has_status\":" + (hasStatus ? "true" : "false") + ",\"active_tab\":" + std::to_string(activeTab) +
        ",\"account_picker_open\":" + (pickerOpen ? "true" : "false") +
        ",\"needs_sign_in\":" + (account.name.empty() ? "false" : "true") + ",\"tab_count\":" + std::to_string(tabCount) + ",\"group\":\"" + escapedGroup + "\"" +
        // The keyboard the limit card's buttons name their keys for (window.star _help_config, style.h), and whose
        // editing keys mac mode maps (window.star _ui_keys).
        ",\"platform\":\"" + (platform ? platform : style::kKeyboardPlatform) + "\"}";
    context.pop_back();
    // What the cache compares: the context with a plain draft only as its class when the answer in use said it reads
    // no more of it (draft_commands_only). A keystroke into a plain draft then changes nothing here, and the rules are
    // not asked again: typing never waits on Starlark. Enter and its chords are decided by app.prompt_key on the
    // press (view.cpp promptKey), not here.
    const std::string base = context;
    const auto keyFor = [&](bool commandsOnly) {
        return base + ",\"ui\":" + withDraft(ui, draft, commandsOnly && draft && plainDraft(*draft)) + "}";
    };
    auto key = keyFor(draftCommandsOnly_);
    prepareStockClient();   // the fallback below, made off the frame from the first update on
    const bool sameContext = key == lastContext_ && account == signInAccount && offer == limitOffer;
    const auto generation = host.refresh();
    if (sameContext && generation == generation_) return;
    // The key the next update compares against, once the answer asked for here says whether it reads the draft.
    const auto keyFrom = [&](bool commandsOnly) {
        draftCommandsOnly_ = commandsOnly;
        lastContext_ = keyFor(commandsOnly);
    };
    lastContext_ = std::move(key);
    context = base + ",\"ui\":" + withDraft(ui, draft, false) + "}";
    generation_ = generation;
    signInAccount = std::move(account);
    limitOffer = std::move(offer);
    context.pop_back();
    if (limitOffer.request) {
        std::unique_ptr<PrJsonWriter, decltype(&prJsonWriterDestroy)> json(prJsonWriterCreate(), prJsonWriterDestroy);
        prJsonWriterBeginObject(json.get());
        prJsonWriterKey(json.get(), {"account", 7});
        prJsonWriterString(json.get(), {limitOffer.account.data(), limitOffer.account.size()});
        prJsonWriterKey(json.get(), {"model", 5});
        prJsonWriterString(json.get(), {limitOffer.model.data(), limitOffer.model.size()});
        prJsonWriterKey(json.get(), {"waiting", 7});
        prJsonWriterBool(json.get(), limitOffer.waiting);
        prJsonWriterKey(json.get(), {"connected", 9});
        prJsonWriterBool(json.get(), limitOffer.connected);
        prJsonWriterEndObject(json.get());
        const auto text = prJsonWriterText(json.get());
        context += ",\"limit_offer\":";
        context.append(text.data, text.size);
    }
    context += ",\"sign_in_account\":";
    if (signInAccount.name.empty()) {
        context += "null}";
    } else {
        std::unique_ptr<PrJsonWriter, decltype(&prJsonWriterDestroy)> json(prJsonWriterCreate(), prJsonWriterDestroy);
        auto field = [&](PrStringView key, const std::string& value) {
            prJsonWriterKey(json.get(), key);
            prJsonWriterString(json.get(), {value.data(), value.size()});
        };
        prJsonWriterBeginObject(json.get());
        field({"name", 4}, signInAccount.name);
        field({"label", 5}, signInAccount.label);
        field({"email", 5}, signInAccount.email);
        field({"provider", 8}, signInAccount.provider);
        field({"ai", 2}, signInAccount.aiName);
        prJsonWriterEndObject(json.get());
        const auto text = prJsonWriterText(json.get());
        context.append(text.data, text.size);
        context += '}';
    }
    std::string why;
    MessageCardStyle card;
    TranscriptStyle transcript;
    std::vector<Shortcut> keys;
    std::vector<Panel> parts;
    std::map<std::string, TabType> registrations;
    std::vector<TabGroup> layout;
    std::optional<bool> mayClose;
    std::string caption, autoLabel, accountLabel, modelLabel;
    AccountSurface uiSurface;
    bool centered = false, autoSignIn = false;
    float opacity = style::kOverlayOpacity;
    const auto read = [&] {
        const auto answer = host.decide({}, "app.window", context, why);
        return why.empty() && readWindow(answer, tab, promptOpen, card, transcript, keys, parts, registrations, layout,
            mayClose, caption, autoLabel, uiSurface, accountLabel, modelLabel, opacity, centered, autoSignIn, why);
    };
    bool good = read();
    if (good && generation != appliedGeneration_) {
        refused.clear();
        // Taken: said beside the bundle, for whoever applied it (Host::verdict).
        if (const auto failed = host.verdict(true, {}); !failed.empty())
            std::fprintf(stderr, "nexus: client policy verdict: %s\n", failed.c_str());
    }
    // A policy edit adopted live whose answer is invalid is refused whole: the program in use before it comes back, what
    // shows stays as it was, one line in the client log says why (which setting, and why), nothing is drawn in the
    // person's window (Glenn, 2026-12-05: "please don't show me stuff like this"; "this goes to the AI who did the
    // request only."), and the same reason goes back to whoever applied it: the AI whose nexus_ui call made the change,
    // as that call's answer (ui_layer.cpp check, the same validator before anything is written), or whoever ran
    // `nexus-policy apply client` (Host::verdict), to fix and apply again (the owner, 2026-12-04: "yes. if you can't
    // update it, you fall back and try again."; docs/ui-configuration.md, "Changing the UI live"). An edit no one
    // applied (a bundle a deploy left for an older window) is the log's alone.
    if (!good && appliedGeneration_ && generation != *appliedGeneration_) {
        if (const auto failed = host.verdict(false, why); !failed.empty())
            std::fprintf(stderr, "nexus: client policy verdict: %s\n", failed.c_str());
    }
    if (!good && appliedGeneration_ && generation != *appliedGeneration_ && host.reject()) {
        refusedWhy = why;
        ++refusals;
        refused = "The client policy edit was refused: " + why +
            ". The last good settings stay; fix client/window.star or config.json and apply again.";
        std::fprintf(stderr, "nexus: %s\n", refused.c_str());
        generation_ = generation;
        appliedGeneration_ = generation;
        why.clear();
        good = read();
    }
    if (good) {
        if (generation != appliedGeneration_ || groups != layout || types != registrations)
            ++layoutGeneration;
        appliedGeneration_ = generation;
        shortcuts = std::move(keys);
        panels = std::move(parts);
        types = std::move(registrations);
        groups = std::move(layout);
        closable = mayClose;
        label = std::move(caption);
        autoAccountLabel = std::move(autoLabel);
        surface = std::move(uiSurface);
        limitAccountLabel = std::move(accountLabel);
        limitModelLabel = std::move(modelLabel);
        centeredAccounts = centered;
        signInOnSelect = autoSignIn;
        overlayOpacity = opacity;
        messageCard = card;
        transcriptStyle = transcript;
        keyFrom(surface.draftCommandsOnly);
    } else {
        std::fprintf(stderr, "nexus: window application: %s. Check client/window.star and apply again.\n", why.c_str());
        if (sameContext)
            return;
        keys.clear();
        parts.clear();
        registrations.clear();
        layout.clear();
        mayClose.reset();
        caption.clear();
        // The packaged rules, made once off the frame (stockClient). Still being made (the first moments of a launch):
        // what shows stays, and the next update asks again.
        policy::Host* stock = stockClient();
        if (stock == nullptr) {
            lastContext_.clear();
            return;
        }
        const auto fallback = stock->decide({}, "app.window", context, why);
        if (!readWindow(fallback, tab, promptOpen, card, transcript, keys, parts, registrations, layout, mayClose, caption, autoLabel, uiSurface, accountLabel, modelLabel, opacity, centered, autoSignIn, why)) {
            keys.clear();
            parts.clear();
            registrations.clear();
            layout.clear();
            mayClose.reset();
        }
        shortcuts = std::move(keys);
        panels = std::move(parts);
        if (appliedGeneration_) {
            // Keep the last accepted layout across a rejected edit. Its previous
            // active-tab permission cannot authorize closing a different tab.
            closable = false;
        } else {
            types = std::move(registrations);
            groups = std::move(layout);
            closable = mayClose;
        }
        label = std::move(caption);
        autoAccountLabel = std::move(autoLabel);
        surface = std::move(uiSurface);
        limitAccountLabel = std::move(accountLabel);
        limitModelLabel = std::move(modelLabel);
        centeredAccounts = centered;
        signInOnSelect = autoSignIn;
        overlayOpacity = opacity;
        messageCard = card;
        transcriptStyle = transcript;
        keyFrom(false);
    }
}

std::string windowPolicyProblem(policy::Host& host) {
    struct Case {
        const char* tab;
        bool promptOpen;
    };
    for (const auto& [tab, promptOpen] : {Case{"ai", true}, Case{"dashboard", false}, Case{"terminal", false}}) {
        const auto context = std::string("{\"tab\":\"") + tab + "\",\"type\":\"\",\"prompt_open\":" +
            (promptOpen ? "true" : "false") + ",\"has_status\":false,\"active_tab\":0,\"account_picker_open\":false," +
            "\"needs_sign_in\":false,\"tab_count\":1,\"group\":\"\",\"ui\":{},\"sign_in_account\":null}";
        std::string why;
        MessageCardStyle card;
        TranscriptStyle transcript;
        std::vector<Shortcut> keys;
        std::vector<Panel> parts;
        std::map<std::string, TabType> registrations;
        std::vector<TabGroup> layout;
        std::optional<bool> mayClose;
        std::string caption, autoLabel, accountLabel, modelLabel;
        AccountSurface surface;
        bool centered = false, autoSignIn = false;
        float opacity = style::kOverlayOpacity;
        const auto answer = host.decide({}, "app.window", context, why);
        if (!why.empty()) return why;
        if (!readWindow(answer, tab, promptOpen, card, transcript, keys, parts, registrations, layout, mayClose, caption,
                autoLabel, surface, accountLabel, modelLabel, opacity, centered, autoSignIn, why))
            return why.empty() ? std::string("the window's answer is not valid (docs/policy.md)") : why;
    }
    return {};
}
} // namespace nexus
