#include "app/engine/window_terminals.h"

#include <algorithm>
#include <cstdio>
#include <utility>
#include <vector>

namespace nexus::app::engine {

namespace tm = nexus::app::terminals;

namespace {

constexpr std::size_t kMostTitle = 512;            // a tab strip's bound (app/window/chrome.cpp)

// A program's title as a tab's: whole characters of UTF-8 alone, at most kMostTitle bytes. The state goes to the game as
// JSON, which takes nothing else, and a title is whatever a program wrote.
std::string title_of(const std::string& given, std::size_t most = kMostTitle) {
    std::string out;
    for (std::size_t i = 0; i < given.size();) {
        const auto lead = static_cast<unsigned char>(given[i]);
        const std::size_t n = lead < 0x80 ? 1 : lead >= 0xC2 && lead < 0xE0 ? 2 : (lead & 0xF0) == 0xE0 ? 3
                              : lead >= 0xF0 && lead < 0xF5 ? 4 : 0;
        bool good = n != 0 && i + n <= given.size();
        for (std::size_t k = 1; good && k < n; ++k) good = (static_cast<unsigned char>(given[i + k]) & 0xC0) == 0x80;
        if (good && n > 2) {
            const auto next = static_cast<unsigned char>(given[i + 1]);
            good = !(lead == 0xE0 && next < 0xA0) && !(lead == 0xED && next >= 0xA0) && !(lead == 0xF0 && next < 0x90) &&
                   !(lead == 0xF4 && next >= 0x90);
        }
        if (!good) {
            ++i;
            continue;
        }
        if (out.size() + n > most) break;
        out.append(given, i, n);
        i += n;
    }
    return out;
}

// Appends what was typed, leaving no copy of it where the bytes were before they grew.
void hold(tm::InputBytes& held, std::string_view bytes) {
    if (held.size() + bytes.size() > held.capacity()) {
        tm::InputBytes more;
        more.reserve(2 * (held.size() + bytes.size()));
        more.assign(held.begin(), held.end());
        held.swap(more);
        tm::wipe(more);
    }
    held.insert(held.end(), bytes.begin(), bytes.end());
}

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

WindowTerminals::WindowTerminals(tm::TerminalWindowLink& link) : link_(link), next_tab_(kFirstTab) {}

WindowTerminals::~WindowTerminals() {
    for (auto& [id, t] : tabs_) tm::wipe(t.held);
}

const WindowTerminals::Tab* WindowTerminals::find(std::uint64_t tab) const {
    const auto it = tabs_.find(tab);
    return it == tabs_.end() ? nullptr : &it->second;
}

std::string WindowTerminals::next_opener() { return link_.token() + "/" + std::to_string(next_name_++); }

std::uint64_t WindowTerminals::add_tab(window::WindowShell& shell, const std::string& title, std::uint64_t id) {
    window::TabState tab;
    tab.tab_id = id != 0 ? id : next_tab_;
    next_tab_ = std::max(next_tab_, tab.tab_id + 1);
    tab.group = window::TabGroup::Terminal;
    tab.title = title;
    return shell.tab_strip().add_background_tab(tab).is_ok() ? tab.tab_id : 0;
}

// Tabs this object did not make: the window's engine was replaced, and its tabs came over with their terminals' ids.
void WindowTerminals::adopt(window::WindowShell& shell) {
    for (const auto& tab : shell.tab_strip().tabs()) {
        if (tab.group != window::TabGroup::Terminal || tabs_.count(tab.tab_id) != 0) continue;
        next_tab_ = std::max(next_tab_, tab.tab_id + 1);
        Tab t;
        t.terminal = tab.session_id;
        t.epoch = tm::epoch_of(tab.session_id);
        if (t.terminal == 0) t.problem = tm::kNoTerminal;   // it had not come yet
        tabs_.emplace(tab.tab_id, std::move(t));
    }
}

void WindowTerminals::bind(window::WindowShell& shell, std::uint64_t tab, Tab& t, const tm::TerminalRef& view) {
    if (auto* of = shell.tab_strip().find_tab_mut(tab)) of->session_id = view->id;
    t.terminal = view->id;
    t.epoch = link_.epoch();
    bring(t, view);
}

void WindowTerminals::restore(std::vector<Kept> kept, bool select) {
    restored_ = std::move(kept);
    for (Kept& k : restored_) {
        k.selected = k.selected && select;
        number_past(k.tab);
    }
}

void WindowTerminals::forget_restored(std::uint64_t tab) {
    restored_.erase(std::remove_if(restored_.begin(), restored_.end(), [&](const Kept& k) { return k.tab == tab; }),
                    restored_.end());
}

void WindowTerminals::take_up(window::WindowShell& shell, double now_s) {
    taken_up_ = true;
    std::size_t started = 0, left = 0;
    for (const Kept& k : std::exchange(restored_, {})) {
        const auto had = tabs_.find(k.tab);     // over from an engine before, or none
        if (had != tabs_.end() && had->second.terminal != k.terminal) continue;
        // One that has a tab already, of another number, since the list was written: closed and brought back.
        const bool shown = std::any_of(tabs_.begin(), tabs_.end(), [&](const auto& t) {
            return k.terminal != 0 && t.first != k.tab && t.second.terminal == k.terminal;
        });
        if (shown) continue;
        if (tm::epoch_of(k.terminal) == link_.epoch()) {
            // The same run: its own tab again where it is still there. One closed since stays closed.
            const auto& views = link_.terminals();
            const auto v = std::find_if(views.begin(), views.end(), [&](const auto& x) { return x->id == k.terminal; });
            if (v == views.end() || had != tabs_.end() || add_tab(shell, title_of((*v)->title), k.tab) == 0) continue;
            Tab t;
            t.sent_columns = (*v)->columns;
            t.sent_rows = (*v)->rows;
            bind(shell, k.tab, t, *v);
            tabs_.emplace(k.tab, std::move(t));
        } else {
            if (started == kMostRestored) {
                ++left;
                continue;
            }
            if (had == tabs_.end() && add_tab(shell, "", k.tab) == 0) continue;
            ++started;
            Tab& t = tabs_[k.tab];
            t.opener = next_opener();
            t.terminal = 0;
            t.epoch = 0;
            t.problem.clear();
            tm::wipe(t.held);       // typed for the shell that is gone
            t.directory = k.directory;
            t.sent_columns = t.columns;
            t.sent_rows = t.rows;
            link_.create(t.opener, k.directory, t.columns, t.rows);
            if (auto* tab = shell.tab_strip().find_tab_mut(k.tab)) tab->session_id = 0;
        }
        if (k.selected) restored_selected_ = k.tab;
    }
    if (left != 0) {
        std::fprintf(stderr, "nexus window: %zu terminals of the last launch are not opened again: %zu is the most\n", left,
                     kMostRestored);
    }
    if (restored_selected_ == 0) return;
    shell.sounds().set_held(true);      // the selection the window kept, not a press
    (void)shell.select_tab(restored_selected_, now_s);
    shell.sounds().set_held(false);
}

void WindowTerminals::show_restored(window::WindowShell& shell, double now_s) {
    if (restored_selected_ != 0) (void)shell.select_tab(std::exchange(restored_selected_, 0), now_s);
}

std::optional<std::vector<WindowTerminals::Kept>> WindowTerminals::kept(const window::WindowShell& shell) const {
    if (!taken_up_) return std::nullopt;
    std::vector<Kept> out;
    for (const std::uint64_t id : terminal_tabs(shell)) {
        const Tab* t = find(id);
        // One that says why it has no shell, or whose shell has ended, is not opened again.
        if (t == nullptr || !t->problem.empty() || (t->view && !t->view->ended.empty())) continue;
        const std::string& directory = t->view ? t->view->directory : t->directory;
        out.push_back({id, t->terminal, title_of(directory, directory.size()) == directory ? directory : std::string(),
                       id == shell.tab_strip().active_tab_id()});
    }
    return out;
}

// Its screen came: what waited for the first of it goes, the size before what was typed.
void WindowTerminals::bring(Tab& t, const tm::TerminalRef& view) {
    t.view = view;
    send_extent(t);
    if (t.held.empty()) return;
    if (view->ended.empty()) {
        link_.input(t.terminal, std::string_view(reinterpret_cast<const char*>(t.held.data()), t.held.size()));
    }
    tm::wipe(t.held);
}

void WindowTerminals::send_extent(Tab& t) {
    if (!t.view || t.columns == 0 || (t.columns == t.sent_columns && t.rows == t.sent_rows)) return;
    link_.resize(t.terminal, t.columns, t.rows);
    t.sent_columns = t.columns;
    t.sent_rows = t.rows;
}

// Takes the tab out of the strip for good: the strip's own undo must not bring back a tab this object has forgotten.
void WindowTerminals::remove(window::WindowShell& shell, std::uint64_t tab, double now_s) {
    (void)shell.close_tab(tab, now_s);
    shell.tab_strip().forget_closed_tab(tab);
}

void WindowTerminals::note_shown(const window::WindowShell& shell) {
    const std::uint64_t now = shell.tab_strip().active_tab_id();
    if (!shown_.empty() && shown_.back() == now) return;
    shown_.erase(std::remove_if(shown_.begin(), shown_.end(), [&](std::uint64_t id) {
        return id == now || shell.tab_strip().find_tab(id) == nullptr;
    }), shown_.end());
    shown_.push_back(now);
}

std::uint64_t WindowTerminals::shown_before(const window::WindowShell& shell) const {
    const std::uint64_t now = shell.tab_strip().active_tab_id();
    for (auto it = shown_.rbegin(); it != shown_.rend(); ++it) {
        if (*it != now && shell.tab_strip().find_tab(*it) != nullptr) return *it;
    }
    return 0;
}

bool WindowTerminals::open(window::WindowShell& shell, const std::string& directory, double now_s) {
    adopt(shell);
    note_shown(shell);
    const std::uint64_t id = add_tab(shell, "");
    if (id == 0) return false;
    Tab t;
    t.opener = next_opener();
    t.directory = directory;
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
        closing_[t.terminal] = t.view ? t.view->opener : std::string();
    } else if (t.terminal == 0 && t.problem.empty()) {
        orphans_.insert(t.opener);
    }
    tm::wipe(t.held);
    tabs_.erase(it);
    forget_restored(tab);
    remove(shell, tab, now_s);
    return true;
}

void WindowTerminals::reopen() {
    const std::string opener = next_opener();
    reopening_.push_back(opener);
    link_.reopen(opener);
}

bool WindowTerminals::input(std::uint64_t tab, std::string_view bytes) {
    const auto it = tabs_.find(tab);
    if (it == tabs_.end() || !it->second.problem.empty()) return false;
    Tab& t = it->second;
    if (!t.view) {
        hold(t.held, bytes);
        return true;
    }
    if (!t.view->ended.empty()) return false;
    link_.input(t.terminal, bytes);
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
    adopt(shell);
    note_shown(shell);
    const auto asked = [&](const std::string& opener) { return std::find(reopening_.begin(), reopening_.end(), opener); };
    for (const auto& refused : link_.take_refusals()) {
        if (refused.kind == tm::ActionKind::Reopen) {
            if (const auto it = asked(refused.opener); it != reopening_.end()) {
                reopening_.erase(it);       // none was kept: nothing happens, as in v1
            }
        } else if (refused.kind == tm::ActionKind::Create) {
            orphans_.erase(refused.opener);
            for (auto& [id, t] : tabs_) {
                if (t.terminal != 0 || t.opener != refused.opener) continue;
                t.problem = refused.why;
                tm::wipe(t.held);
            }
        } else if (refused.kind == tm::ActionKind::Close) {
            seen_ = 0;
            closing_.erase(refused.terminal);       // it is there still, if anywhere: it has its tab again
        }
    }
    // A tab the strip lost by another way than close() (the hand-drawn window's own close): no shell runs on unseen.
    for (auto it = tabs_.begin(); it != tabs_.end();) {
        if (shell.tab_strip().find_tab(it->first) != nullptr) {
            ++it;
            continue;
        }
        Tab& t = it->second;
        if (t.terminal != 0 && t.problem.empty()) {
            link_.close(t.terminal);
            closing_[t.terminal] = t.view ? t.view->opener : std::string();
        } else if (t.terminal == 0 && t.problem.empty()) {
            orphans_.insert(t.opener);
        }
        tm::wipe(t.held);
        forget_restored(it->first);
        shell.tab_strip().forget_closed_tab(it->first);
        it = tabs_.erase(it);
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
    // Closed: the state no longer holds it, or holds it brought back. The server sends the newest state alone, so one
    // closed and reopened at once may never have been seen gone.
    for (auto it = closing_.begin(); it != closing_.end();) {
        const auto v = view_of(it->first);
        // Closed before its first screen came: its name as it was is the one it has now, unless that is a reopen's.
        if (v && it->second.empty() && asked(v->opener) == reopening_.end()) it->second = v->opener;
        it = v && v->opener == it->second ? std::next(it) : closing_.erase(it);
    }

    if (!taken_up_) take_up(shell, now_s);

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
                case tm::TerminalFate::Ended: bring(t, view_of(t.terminal)); break;
                case tm::TerminalFate::Restarted:
                    t.problem = tm::kRestarted;
                    tm::wipe(t.held);
                    break;
                case tm::TerminalFate::Closed: gone.push_back(id); break;
            }
        }
        auto* tab = shell.tab_strip().find_tab_mut(id);
        if (tab != nullptr && t.view) tab->title = title_of(t.view->title);
    }
    for (const std::uint64_t id : gone) {
        tm::wipe(tabs_[id].held);
        tabs_.erase(id);
        remove(shell, id, now_s);
    }
    // Those nobody here asked for first, then the reopened in the order asked.
    std::vector<tm::TerminalRef> fresh;
    for (const auto& v : views) {
        if (shown.count(v->id) == 0 && closing_.count(v->id) == 0) fresh.push_back(v);
    }
    std::stable_sort(fresh.begin(), fresh.end(), [&](const auto& a, const auto& b) {
        const auto rank = [&](const auto& v) {
            const auto at = asked(v->opener);
            return at == reopening_.end() ? std::ptrdiff_t{-1} : at - reopening_.begin();
        };
        return rank(a) < rank(b);
    });
    for (const auto& v : fresh) {
        if (orphans_.erase(v->opener) != 0) {
            link_.close(v->id);     // its tab was closed before it came
            closing_[v->id] = v->opener;
            continue;
        }
        const std::uint64_t id = add_tab(shell, title_of(v->title));
        if (id == 0) continue;
        Tab t;
        t.sent_columns = v->columns;
        t.sent_rows = v->rows;
        bind(shell, id, t, v);
        tabs_.emplace(id, std::move(t));
        const auto mine = asked(v->opener);
        if (mine == reopening_.end()) continue;     // another's: the selection stays
        reopening_.erase(mine);
        if (const auto place = places_.find(v->id); place != places_.end()) {
            const std::size_t last = terminal_tabs(shell).size() - 1;
            (void)shell.tab_strip().move_tab(id, first_terminal_index(shell) + std::min(place->second, last));
            places_.erase(place);
        }
        (void)shell.select_tab(id, now_s);
    }
}

}  // namespace nexus::app::engine
