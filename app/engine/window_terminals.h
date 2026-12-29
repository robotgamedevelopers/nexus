// The window's terminal tabs (roadmap row 4.19): which tab of the window's strip shows which of the server's terminals
// (app/terminals/terminal_link.h). v1.0.80's src/remote_terminals.h, its bookkeeping, carried for the desktop's window.
//
//   - Command-T asks the server for a terminal named by a token of this window's; its tab shows nothing until the
//     server's state holds one of that name. What is typed meanwhile is held, and goes to the shell once it is there.
//   - A terminal the state holds that no tab does (another window's, or this one's before it was opened again) gets a
//     tab of its own at the end of the terminals, the selection staying where it was.
//   - One another window closed leaves this one too. One lost to the server's restart, and one the server refused, keep
//     their tab, which says so, until it is closed.
//   - A closed one may be kept by the server for a while (undo close); reopened, it comes back selected, in the place
//     its tab had among the terminals.
//
// Which key does what, what a tab says and what is selected next are the game's (scripts/views/window_terminal.star).
#pragma once

#include "app/terminals/terminal_link.h"
#include "app/window/window_shell.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::engine {

class WindowTerminals {
public:
    explicit WindowTerminals(terminals::TerminalWindowLink& link);
    ~WindowTerminals();
    WindowTerminals(const WindowTerminals&) = delete;
    WindowTerminals& operator=(const WindowTerminals&) = delete;

    // Takes what the link brought into the window's tabs.
    void follow(window::WindowShell& shell, double now_s);

    // A new terminal in a tab of its own, selected; its shell starts in `directory` (empty: the home directory).
    bool open(window::WindowShell& shell, const std::string& directory, double now_s);
    // Closes the tab, and its terminal, whose shell the server keeps `keep_seconds` with at most `keep_most` kept.
    bool close(window::WindowShell& shell, std::uint64_t tab, std::uint32_t keep_seconds, std::uint32_t keep_most,
               double now_s);
    void reopen();

    // The terminals a window had, as the next launch takes them up (terminals_file.h).
    struct Kept {
        std::uint64_t tab = 0;                  // its tab's number, which it has again: the tabs' places name it by that
        terminals::TerminalId terminal = 0;     // 0: it had not come yet
        std::string directory;
        bool selected = false;
        bool operator==(const Kept& o) const {
            return tab == o.tab && terminal == o.terminal && directory == o.directory && selected == o.selected;
        }
    };
    // Terminal tabs are numbered from here: the window's other tabs are numbered from 1 up, and never get this far.
    static constexpr std::uint64_t kFirstTab = std::uint64_t{1} << 40;
    static constexpr std::size_t kMostRestored = 32;    // new shells at a launch, v1.0.80's
    // Before the first follow(): at the server's first state, those of its run still there have their own tabs, and those
    // of an earlier run a new shell each, in the directory it was in. `select`: the one that was selected is again, unless
    // the tabs came from an engine before, with their selection.
    void restore(std::vector<Kept> kept, bool select = true);
    // New tabs are numbered past `tab`, whose place is remembered still.
    void number_past(std::uint64_t tab) { next_tab_ = tab < UINT64_MAX ? std::max(next_tab_, tab + 1) : next_tab_; }
    // Once more after the AIs' tabs came and one of them was selected: the restored tab that was selected.
    void show_restored(window::WindowShell& shell, double now_s);
    // Whether the last window was on a terminal whose tab is still to come.
    bool brings_selected() const {
        return std::any_of(restored_.begin(), restored_.end(), [](const Kept& k) { return k.selected; });
    }
    // The terminals now, in the strip's order; nothing before restore's were taken up.
    std::optional<std::vector<Kept>> kept(const window::WindowShell& shell) const;

    struct Tab {
        std::string opener;                 // this window's name for it; empty for one adopted
        terminals::TerminalId terminal = 0; // 0 while it waits
        std::uint32_t epoch = 0;            // the server's run when the state first held it
        std::string directory;              // where its shell was asked to start
        std::string problem;                // why it shows no shell, a code: "restarted", or a refusal's
        terminals::TerminalRef view;        // its screen as last brought; null until this window's link first does
        terminals::InputBytes held;         // typed while it waits, for its shell or for the first of its screen
        std::uint32_t columns = 0, rows = 0;            // the extent its view has, 0 before it was laid out
        std::uint32_t sent_columns = 0, sent_rows = 0;  // the last extent the server was told
    };
    const std::map<std::uint64_t, Tab>& tabs() const { return tabs_; }
    const Tab* find(std::uint64_t tab) const;
    bool served() const { return link_.served(); }
    // Another number each time a terminal's screen, or the list of them, was brought in anew.
    std::uint64_t seen() const { return seen_; }
    // The tab shown before the one that is, of those still there; 0 for none.
    std::uint64_t shown_before(const window::WindowShell& shell) const;

    // Typed into the tab's shell, or its view's new extent; false when there is no such tab or no shell to take it.
    bool input(std::uint64_t tab, std::string_view bytes);
    bool resize(std::uint64_t tab, std::uint32_t columns, std::uint32_t rows);

private:
    std::uint64_t add_tab(window::WindowShell& shell, const std::string& title, std::uint64_t id = 0);
    void take_up(window::WindowShell& shell, double now_s);
    void forget_restored(std::uint64_t tab);
    std::string next_opener();
    void adopt(window::WindowShell& shell);
    void bind(window::WindowShell& shell, std::uint64_t tab, Tab& t, const terminals::TerminalRef& view);
    void bring(Tab& t, const terminals::TerminalRef& view);
    void send_extent(Tab& t);
    void remove(window::WindowShell& shell, std::uint64_t tab, double now_s);
    void note_shown(const window::WindowShell& shell);

    terminals::TerminalWindowLink& link_;
    std::uint64_t seen_ = 0;                // the link's revision last taken in
    std::uint64_t next_tab_;
    std::uint64_t next_name_ = 1;
    std::map<std::uint64_t, Tab> tabs_;
    // Closed by this window, each with its opener as it was then, until the state no longer holds it, or holds it under
    // another's: a reopen's.
    std::map<terminals::TerminalId, std::string> closing_;
    std::vector<Kept> restored_;            // to take up
    bool taken_up_ = false;
    std::uint64_t restored_selected_ = 0;
    std::set<std::string> orphans_;                         // openers of tabs closed while they waited
    std::vector<std::string> reopening_;                    // openers of the reopens asked for, in that order
    std::vector<std::uint64_t> shown_;                      // the tabs shown, each once, the last one last
    std::map<terminals::TerminalId, std::size_t> places_;   // of closed terminals, among the terminals' tabs
    std::uint32_t columns_ = 0, rows_ = 0;                  // the extent a view last had: a new terminal starts with it
};

}  // namespace nexus::app::engine
