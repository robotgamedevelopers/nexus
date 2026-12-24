// Where the person put the window's tabs, once a tab was moved into another group or among tabs of another kind
// (tab_groups, scripts/views/window_layout.star): every tab in the order it stood, each with the group it was moved to. Until then there
// is none, and the strip's own order is the whole of it (tab_order.h keeps the AIs').
//
// Kept across launches in the window's own home, in the form of v1.0.80's tab-layout.json (src/tab_order.h SavedLayout):
// {"version": 1, "selected": "", "tabs": [[key, group, detail], ...]}. A group is "" for a tab in its kind's own. A key is "ai:<name>", as v1's, or
// "dashboard:<name>", where v1 had one dashboard, "sprint". `selected` is the key of the dashboard that shows, empty while
// another tab does: an AI's is roster_selection.h's. `detail` stays empty. A tab an AI opened for one session is of this
// launch alone and is not written.
#pragma once

#include "app/starlark/json_lite.h"
#include "app/window/window_shell.h"
#include "core/platform/platform.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace nexus::app::engine {

// A tab as its place is remembered. Only those that begin as a lasting one's does are written.
inline std::string tab_key(const window::TabState& tab) {
    if (tab.group == window::TabGroup::Dashboard) return "dashboard:" + tab.title;
    if (tab.group == window::TabGroup::Ai && !tab.ai_opened_secondary) return "ai:" + tab.title;
    // A terminal's tab has its number again at the next launch (window_terminals.h).
    if (tab.group == window::TabGroup::Terminal) return "terminal:" + std::to_string(tab.tab_id);
    return "tab:" + std::to_string(tab.tab_id);
}
inline bool tab_key_lasts(std::string_view key) { 
    return key.substr(0, 3) == "ai:" || key.substr(0, 10) == "dashboard:" || key.substr(0, 9) == "terminal:";
}

// The person's arrangement: every open tab once, in order, with the group it was moved to, "" for its
// own. False, with nothing changed, for a list that is
// not that. The strip takes the order too, within each kind, which is all it can hold: so what still draws or keeps the
// strip's own order (tab_order.h) agrees.
inline bool arrange_tabs(window::TabStrip& strip, std::vector<window::TabPlace>& places,
                         const std::vector<std::pair<std::uint64_t, std::string>>& rows) {
    std::vector<window::TabPlace> next;
    std::set<std::uint64_t> seen;
    for (const auto& [id, group] : rows) {
        const auto* tab = strip.find_tab(id);
        if (tab == nullptr || !seen.insert(id).second) return false;
        next.push_back({tab_key(*tab), group});
    }
    if (seen.size() != strip.tabs().size()) return false;
    for (const auto kind : {window::TabGroup::Dashboard, window::TabGroup::Ai, window::TabGroup::Terminal}) {
        const auto& tabs = strip.tabs();
        auto at = static_cast<std::size_t>(
            std::find_if(tabs.begin(), tabs.end(), [&](const auto& t) { return t.group == kind; }) - tabs.begin());
        for (const auto& row : rows) {
            if (strip.find_tab(row.first)->group == kind) (void)strip.move_tab(row.first, at++);
        }
    }
    places = std::move(next);
    return true;
}

// The key of the dashboard that shows, empty for another tab or none.
inline std::string shown_dashboard(const window::TabStrip& strip) {
    const auto* tab = strip.active_tab();
    return tab != nullptr && tab->group == window::TabGroup::Dashboard ? tab_key(*tab) : std::string();
}

// The dashboard the last launch ended on, until its tab is there or the person chooses another (v1.0.80: src/tab_order.h
// TabLayout, pending_). Meanwhile it goes on being the one kept. Asked before and after each time the server's tabs are
// taken: between two of those only the person changes what shows.
class KeptDashboard {
public:
    void read(std::string key) { key_ = std::move(key); }

    // Before the server's tabs are taken, and before what shows is kept.
    void look(const window::TabStrip& strip) {
        if (shown_ != 0 && strip.active_tab_id() != shown_) key_.clear();
    }
    // After they are: the tab to show now, 0 for what shows already.
    [[nodiscard]] std::uint64_t arrived(const window::TabStrip& strip) {
        shown_ = strip.active_tab_id();
        for (const auto& tab : strip.tabs()) {
            if (key_.empty() || tab_key(tab) != key_) continue;
            key_.clear();
            return shown_ = tab.tab_id;
        }
        return 0;
    }
    // What is kept for the next launch.
    [[nodiscard]] std::string to_keep(const window::TabStrip& strip) {
        look(strip);
        return key_.empty() ? shown_dashboard(strip) : key_;
    }
    // A live update gave this window the strip of the one before: where the tab is in it, it had its turn.
    void handed_over(const window::TabStrip& strip) {
        shown_ = strip.active_tab_id();
        for (const auto& tab : strip.tabs()) {
            if (tab_key(tab) == key_) return key_.clear();
        }
    }

private:
    std::string key_;            // empty for none
    std::uint64_t shown_ = 0;    // the tab that showed when the server's were last taken
};

class TabLayoutFile {
public:
    explicit TabLayoutFile(std::string path) : path_(std::move(path)) {}

    [[nodiscard]] core::platform::Status load(std::vector<window::TabPlace>& places, std::string& selected) {
        namespace cp = core::platform;
        std::string text;
        const auto status = cp::read_file(path_, kMaxBytes, text);
        if (status.code == cp::Code::not_found) return {};
        if (!status.ok()) return status;
        std::vector<window::TabPlace> read;
        std::string shown;
        if (!parse(text, read, shown)) return {cp::Code::invalid, 0, path_ + " is not a tab layout; deleting it resets it"};
        saved_ = places = std::move(read);
        selected_ = selected = std::move(shown);
        return {};
    }

    // Writes what changed since. A disk that refuses it is not asked again until the next change.
    [[nodiscard]] core::platform::Status save(const std::vector<window::TabPlace>& places,
                                              const std::string& selected) {
        std::vector<window::TabPlace> lasting;
        std::copy_if(places.begin(), places.end(), std::back_inserter(lasting),
                     [](const auto& place) { return tab_key_lasts(place.key); });
        if (lasting == saved_ && selected == selected_) return {};
        saved_ = std::move(lasting);
        selected_ = selected;
        std::string text = "{\"version\":1,\"selected\":" + starlark::detail::json_escape(selected_) + ",\"tabs\":[";
        for (const auto& place : saved_) {
            text += (&place == saved_.data() ? "[" : ",[") + starlark::detail::json_escape(place.key) + "," +
                    starlark::detail::json_escape(place.group) + ",\"\"]";
        }
        text += "]}\n";
        return core::platform::durable_replace(path_, text.data(), text.size());
    }

private:
    static constexpr std::size_t kMaxBytes = 1024u * 1024u;

    static bool parse(const std::string& text, std::vector<window::TabPlace>& places, std::string& selected) {
        namespace jl = starlark::detail;
        jl::JsonValue value;
        std::string error;
        if (!jl::parse_json(text, value, error)) return false;
        const auto* object = value.as_object();
        if (object == nullptr || object->count("version") == 0 || object->count("tabs") == 0) return false;
        const auto* version = std::get_if<std::int64_t>(&object->at("version").data);
        const auto* tabs = object->at("tabs").as_array();
        if (version == nullptr || *version != 1 || tabs == nullptr) return false;
        if (const auto at = object->find("selected"); at != object->end()) {
            const auto* shown = at->second.as_string();
            if (shown == nullptr) return false;
            if (shown->rfind("dashboard:", 0) == 0) selected = *shown;
        }
        std::set<std::string> seen;
        for (const auto& row : *tabs) {
            const auto* fields = row.as_array();
            if (fields == nullptr || fields->size() != 3) return false;
            const auto* key = (*fields)[0].as_string();
            const auto* group = (*fields)[1].as_string();
            if (key == nullptr || group == nullptr || !seen.insert(*key).second) return false;
            if (tab_key_lasts(*key)) places.push_back({*key, *group});
        }
        return true;
    }

    std::string path_;
    std::vector<window::TabPlace> saved_;
    std::string selected_;
};

}  // namespace nexus::app::engine
