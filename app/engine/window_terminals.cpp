#include "app/engine/window_terminals.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace nexus::app::engine {

namespace tm = nexus::app::terminals;

namespace {

// Terminal tabs are numbered from here: the window's other tabs are numbered from 1 up, and never get this far.
constexpr std::uint64_t kFirstTerminalTab = std::uint64_t{1} << 40;
constexpr std::size_t kMostHeld = 1024u * 1024u;   // typed ahead of a shell that has not started

std::vector<std::uint64_t> terminal_tabs(const window::WindowShell& shell) {
    std::vector<std::uint64_t> out;
    for (const auto& t : shell.tab_strip().tabs()) {
        if (t.group == window::TabGroup::Terminal) out.push_back(t.tab_id);
    }
    return out;
}

std::size_t first_terminal_index(const window::WindowShell& shell) {
    const auto& tabs = shell.tab_strip().tabs();
    std::size_t i = 0;
    while (i < tabs.size() && tabs[i].group != window::TabGroup::Terminal) ++i;
    return i;
}

}  // namespace

WindowTerminals::WindowTerminals(tm::TerminalWindowLink& link) : link_(link), next_tab_(kFirstTerminalTab) {}

const WindowTerminals::Tab* WindowTerminals::find(std::uint64_t tab) const {
    const auto it = tabs_.find(tab);
    return it == tabs_.end() ? nullptr : &it->second;
}

std::string WindowTerminals::next_opener() { return link_.token() + "/" + std::to_string(next_name_++); }

std::uint64_t WindowTerminals::add_tab(window::WindowShell& shell, const std::string& title) {
    window::TabState tab;
    tab.tab_id = next_tab_++;
    tab.group = window::TabGroup::Terminal;
    tab.title = title;
    return shell.tab_strip().add_background_tab(tab).is_ok() ? tab.tab_id : 0;
}

void WindowTerminals::bind(window::WindowShell& shell, std::uint64_t tab, Tab& t, const tm::TerminalRef& view) {
    if (auto* of = shell.tab_strip().find_tab_mut(tab)) of->session_id = view->id;
    t.terminal = view->id;
    t.epoch = link_.epoch();
    t.view = view;
    if (!t.held.empty()) {
        link_.input(t.terminal, std::string_view(reinterpret_cast<const char*>(t.held.data()), t.held.size()));
        tm::wipe(t.held);
    }
    send_extent(t);
}

void WindowTerminals::send_extent(Tab& t) {
    if (t.terminal == 0 || t.columns == 0 || (t.columns == t.sent_columns && t.rows == t.sent_rows)) return;
    link_.resize(t.terminal, t.columns, t.rows);
    t.sent_columns = t.columns;
    t.sent_rows = t.rows;
}

bool WindowTerminals::open(window::WindowShell& shell, const std::string& directory, double now_s) {
    const std::uint64_t id = add_tab(shell, "");
    if (id == 0) return false;
    Tab t;
    t.opener = next_opener();
    link_.create(t.opener, directory, columns_, rows_);
    t.sent_columns = columns_;
    t.sent_rows = rows_;
    tabs_.emplace(id, std::move(t));
    (void)shell.select_tab(id, now_s);
    return true;
}

bool WindowTerminals::close(window::WindowShell& shell, std::uint64_t tab, std::uint32_t keep_seconds,
                            std::uint32_t keep_most, double now_s) {
    const auto it = tabs_.find(tab);
    if (it == tabs_.end()) return false;
    Tab& t = it->second;
    if (t.terminal != 0 && t.problem.empty()) {
        const auto order = terminal_tabs(shell);
        places_[t.terminal] = static_cast<std::size_t>(std::find(order.begin(), order.end(), tab) - order.begin());
        link_.close(t.terminal, keep_seconds, keep_most);
        closing_.insert(t.terminal);
    } else if (t.terminal == 0 && t.problem.empty()) {
        orphans_.insert(t.opener);
    }
    tm::wipe(t.held);
    tabs_.erase(it);
    (void)shell.close_tab(tab, now_s);
    return true;
}

void WindowTerminals::reopen() {
    const std::string opener = next_opener();
    reopening_.insert(opener);
    link_.reopen(opener);
}

bool WindowTerminals::input(std::uint64_t tab, std::string_view bytes) {
    const auto it = tabs_.find(tab);
    if (it == tabs_.end() || !it->second.problem.empty()) return false;
    Tab& t = it->second;
    if (t.terminal != 0) {
        if (t.view && !t.view->ended.empty()) return false;
        link_.input(t.terminal, bytes);
        return true;
    }
    if (t.held.size() + bytes.size() > kMostHeld) return false;
    t.held.insert(t.held.end(), bytes.begin(), bytes.end());
    return true;
}

bool WindowTerminals::resize(std::uint64_t tab, std::uint32_t columns, std::uint32_t rows) {
    const auto it = tabs_.find(tab);
    if (it == tabs_.end() || columns == 0 || rows == 0) return false;
    columns_ = it->second.columns = columns;
    rows_ = it->second.rows = rows;
    send_extent(it->second);
    return true;
}

void WindowTerminals::follow(window::WindowShell& shell, double now_s) {
    for (const auto& refused : link_.take_refusals()) {
        if (refused.kind == tm::ActionKind::Reopen) {
            reopening_.erase(refused.opener);       // none was kept: nothing happens, as in v1
        } else if (refused.kind == tm::ActionKind::Create) {
            orphans_.erase(refused.opener);
            for (auto& [id, t] : tabs_) {
                if (t.terminal == 0 && t.opener == refused.opener) t.problem = refused.why;
            }
        }
    }
    if (link_.revision() == seen_ || !link_.current()) return;
    seen_ = link_.revision();
    const auto& views = link_.terminals();
    const auto view_of = [&](tm::TerminalId id) -> tm::TerminalRef {
        for (const auto& v : views) {
            if (v->id == id) return v;
        }
        return nullptr;
    };
    for (auto it = closing_.begin(); it != closing_.end();) it = view_of(*it) ? std::next(it) : closing_.erase(it);

    // Tabs this object did not make: the window's engine was replaced, and its tabs came over with their terminals' ids.
    for (const auto& tab : shell.tab_strip().tabs()) {
        if (tab.group != window::TabGroup::Terminal || tabs_.count(tab.tab_id) != 0) continue;
        next_tab_ = std::max(next_tab_, tab.tab_id + 1);
        Tab t;
        t.terminal = tab.session_id;
        t.epoch = tm::epoch_of(tab.session_id);
        if (t.terminal == 0) t.problem = tm::kNoTerminal;   // it had not come yet
        tabs_.emplace(tab.tab_id, std::move(t));
    }

    std::set<tm::TerminalId> shown;
    std::vector<std::uint64_t> gone;
    for (auto& [id, t] : tabs_) {
        if (t.terminal == 0) {
            for (const auto& v : views) {
                if (t.problem.empty() && v->opener == t.opener) bind(shell, id, t, v);
            }
            if (t.terminal == 0) continue;
        }
        shown.insert(t.terminal);
        if (t.problem.empty()) {
            switch (tm::terminal_fate(t.terminal, t.epoch, link_.epoch(), views)) {
                case tm::TerminalFate::Running:
                case tm::TerminalFate::Ended: t.view = view_of(t.terminal); break;
                case tm::TerminalFate::Restarted: t.problem = tm::kRestarted; break;
                case tm::TerminalFate::Closed: gone.push_back(id); break;
            }
        }
        auto* tab = shell.tab_strip().find_tab_mut(id);
        if (tab != nullptr && t.view && tab->title != t.view->title) tab->title = t.view->title.substr(0, 512);
    }
    for (const std::uint64_t id : gone) {
        tabs_.erase(id);
        (void)shell.close_tab(id, now_s);
    }
    for (const auto& v : views) {
        if (shown.count(v->id) != 0 || closing_.count(v->id) != 0) continue;
        if (orphans_.erase(v->opener) != 0) {
            link_.close(v->id);     // its tab was closed before it came
            closing_.insert(v->id);
            continue;
        }
        const std::uint64_t id = add_tab(shell, v->title.substr(0, 512));
        if (id == 0) continue;
        Tab t;
        t.sent_columns = v->columns;
        t.sent_rows = v->rows;
        bind(shell, id, t, v);
        tabs_.emplace(id, std::move(t));
        if (reopening_.erase(v->opener) == 0) continue;     // another's: the selection stays
        if (const auto place = places_.find(v->id); place != places_.end()) {
            const std::size_t last = terminal_tabs(shell).size() - 1;
            (void)shell.tab_strip().move_tab(id, first_terminal_index(shell) + std::min(place->second, last));
            places_.erase(place);
        }
        (void)shell.select_tab(id, now_s);
    }
}

}  // namespace nexus::app::engine
