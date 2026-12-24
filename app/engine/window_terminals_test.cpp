// The window's terminal tabs (window_terminals.h) over the real link and the real centre in memory, with shells that are
// the test's: a close and a reopen in one breath, a title no JSON could carry, a restart of the server, a refusal, a tab
// closed while it waits, several reopened at once, another window's, and tabs that came over from an engine before.
#include "app/engine/window_terminals.h"

#include <cstdio>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace nexus::app;
using engine::WindowTerminals;
using terminals::TerminalEffect;
using terminals::TerminalId;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

// What the shells were told, in order, and what they show.
struct Shells {
    std::map<TerminalId, terminals::TerminalRef> views;
    std::vector<std::pair<TerminalId, std::string>> ended;
    std::vector<std::string> told;
    bool changed = false;
    void change(TerminalId id, const std::string& title, const std::string& how = {}) {
        auto v = std::make_shared<terminals::TerminalView>(*views.at(id));
        v->title = title;
        v->ended = how;
        views[id] = v;
        if (!how.empty()) ended.emplace_back(id, how);
        changed = true;
    }
};

class Host final : public terminals::TerminalHost {
public:
    explicit Host(Shells& s) : s_(s) {}
    void post(TerminalEffect e) override {
        const std::string at = std::to_string(static_cast<std::uint32_t>(e.id));
        s_.changed = true;
        switch (e.kind) {
            case TerminalEffect::Kind::Spawn: {
                auto v = std::make_shared<terminals::TerminalView>();
                v->id = e.id;
                v->opener = e.opener;
                v->columns = e.columns;
                v->rows = e.rows;
                v->lines.assign(e.rows, std::make_shared<const std::string>("row"));
                s_.views[e.id] = v;
                break;
            }
            case TerminalEffect::Kind::Write:
                s_.told.push_back(at + "<" + std::string(e.input.begin(), e.input.end()));
                break;
            case TerminalEffect::Kind::Resize:
                s_.told.push_back(at + "=" + std::to_string(e.columns) + "x" + std::to_string(e.rows));
                break;
            case TerminalEffect::Kind::Close: s_.views.erase(e.id); break;
            case TerminalEffect::Kind::None: break;
        }
    }
    bool pull(terminals::TerminalReport& out) override {
        if (!s_.changed) return false;
        s_.changed = false;
        for (const auto& [id, v] : s_.views) out.views.push_back(v);
        out.ended = std::exchange(s_.ended, {});
        return true;
    }

private:
    Shells& s_;
};

struct Rig {
    Shells shells;
    bool no_host = false;
    std::unique_ptr<terminals::TerminalCentre> centre;
    sync::MemoryChannelPair pair;
    std::unique_ptr<terminals::TerminalServerLink> server;
    std::unique_ptr<terminals::TerminalWindowLink> link;
    std::unique_ptr<WindowTerminals> tabs;
    window::WindowShell shell{window::ChromeConfig{}, window::PlatformAuthKind::AppleLocalAuthentication, 600.0, false};

    explicit Rig(std::uint32_t epoch = 3) {
        start(epoch);
        for (std::uint64_t id : {1, 2}) {
            window::TabState ai;
            ai.tab_id = ai.session_id = id;
            ai.group = window::TabGroup::Ai;
            ai.title = "ai" + std::to_string(id);
            CHECK(shell.open_tab(ai).is_ok());
        }
        CHECK(shell.select_tab(1, 0).is_ok());
        window("w");
        pump();
    }
    void start(std::uint32_t epoch) {
        server.reset();
        shells = Shells{};
        centre = std::make_unique<terminals::TerminalCentre>(epoch, [this]() -> std::unique_ptr<terminals::TerminalHost> {
            if (no_host) throw std::runtime_error("none");
            return std::make_unique<Host>(shells);
        }, [] { return std::uint64_t{0}; });
        server = std::make_unique<terminals::TerminalServerLink>(*centre, pair.server_side(), true);
    }
    void window(const char* token) {
        tabs.reset();
        link = std::make_unique<terminals::TerminalWindowLink>(pair.window_side(), token);
        tabs = std::make_unique<WindowTerminals>(*link);
    }
    void pump() {
        for (int i = 0; i < 8; ++i) {
            link->tick();
            tabs->follow(shell, 0);
            server->tick();
        }
        link->tick();
        tabs->follow(shell, 0);
    }
    std::uint64_t active() const { return shell.tab_strip().active_tab_id(); }
    std::uint64_t open() {
        CHECK(tabs->open(shell, "", 0));
        pump();
        return active();
    }
    std::vector<TerminalId> strip() const {
        std::vector<TerminalId> out;
        for (const auto& t : shell.tab_strip().tabs()) {
            if (t.group == window::TabGroup::Terminal) out.push_back(static_cast<std::uint32_t>(t.session_id));
        }
        return out;
    }
    std::string title(std::uint64_t tab) const { return shell.tab_strip().find_tab(tab)->title; }
};

void test_close_and_reopen_at_once() {
    Rig r;
    const auto tab = r.open();
    const TerminalId id = r.tabs->find(tab)->terminal;
    CHECK(id != 0 && r.active() == tab);
    CHECK(r.tabs->close(r.shell, tab, 600, 16, 0));
    r.tabs->reopen();
    r.pump();       // the server's next state is the first after both: it never lacks the terminal
    CHECK(r.strip() == std::vector<TerminalId>{1} && r.tabs->tabs().size() == 1);
    CHECK(r.tabs->find(r.active()) != nullptr && r.tabs->find(r.active())->terminal == id);
    CHECK(r.tabs->input(r.active(), "back"));
    r.pump();
    CHECK(!r.shells.told.empty() && r.shells.told.back() == "1<back");
    // Neither closed tab is one the strip brings back by itself: there is no shell for it.
    CHECK(!r.shell.undo_close_tab(0).is_ok());
}

void test_no_shell_runs_unseen() {
    // The strip loses the tab by itself: its shell ends, and nothing brings the tab back alone.
    Rig r;
    const auto tab = r.open();
    CHECK(r.shell.close_tab(tab, 0).is_ok());
    r.pump();
    CHECK(r.shells.views.empty() && r.tabs->tabs().empty() && r.strip().empty() && !r.shell.undo_close_tab(0).is_ok());
    // A tab from an engine before, closed before the server has spoken: the close is refused, and the tab is back.
    Rig early;
    const auto kept = early.open();
    early.window("w2");
    early.tabs->follow(early.shell, 0);
    CHECK(early.tabs->close(early.shell, kept, 600, 16, 0));
    early.pump();
    CHECK(early.shells.views.size() == 1 && early.strip() == std::vector<TerminalId>{1});
    // Closed once the server has spoken but before its screen came, and brought back at once.
    Rig between;
    const auto back = between.open();
    between.window("w2");
    between.link->tick();
    between.server->tick();
    std::vector<std::uint8_t> wire(1u << 20);
    std::size_t got = 0;
    CHECK(between.pair.window_side().receive(terminals::kChannelTerminals, wire.data(), wire.size(), got).is_ok());
    const std::size_t welcome = 12u + (wire[4] | static_cast<std::size_t>(wire[5]) << 8);      // the first frame alone
    CHECK(welcome < got);
    between.pair.inject_server_to_window(terminals::kChannelTerminals, {wire.data(), welcome});
    between.link->tick();
    CHECK(between.link->linked() && !between.link->current());
    between.tabs->follow(between.shell, 0);
    CHECK(between.tabs->close(between.shell, back, 600, 16, 0));
    between.tabs->reopen();
    between.link->tick();
    between.pair.inject_server_to_window(terminals::kChannelTerminals, {wire.data() + welcome, got - welcome});
    between.pump();
    CHECK(between.strip() == std::vector<TerminalId>{1} && between.tabs->find(between.active()) != nullptr);
    // Closed here and brought back by another window before this one saw it gone.
    Rig two;
    const auto shared = two.open();
    CHECK(two.tabs->close(two.shell, shared, 600, 16, 0));
    two.link->tick();
    two.server->tick();
    terminals::TerminalAction again;
    again.kind = terminals::ActionKind::Reopen;
    again.opener = "other/1";
    CHECK(two.centre->apply("other", 1, again, true));
    two.pump();
    CHECK(two.strip() == std::vector<TerminalId>{1});
}

void test_titles() {
    Rig r;
    const auto tab = r.open();
    const TerminalId id = r.tabs->find(tab)->terminal;
    r.shells.change(id, std::string(511, 'a') + "\xC3\xA9");     // a character across the 512th byte
    r.pump();
    CHECK(r.title(tab) == std::string(511, 'a'));
    r.shells.change(id, "ok \xFF\xC3 \xE2\x82\xAC \xED\xA0\x80 \xC0\x80 \xF0\x9F\x98\x80\xF0\x9F");
    r.pump();
    CHECK(r.title(tab) == "ok  \xE2\x82\xAC   \xF0\x9F\x98\x80");
    // A window that finds such a terminal, too.
    r.shells.change(id, std::string(600, '\xFE'));
    r.pump();
    CHECK(r.title(tab).empty());
}

void test_restart_and_refusal() {
    Rig r;
    const auto tab = r.open();
    r.pair.drop_channel_queues(terminals::kChannelTerminals);
    r.start(4);
    r.link->link_up();
    r.pump();
    CHECK(r.tabs->find(tab)->problem == terminals::kRestarted && !r.tabs->input(tab, "x"));
    r.no_host = true;
    CHECK(r.tabs->open(r.shell, "", 0));
    const auto refused = r.active();
    CHECK(r.tabs->input(refused, "typed"));
    r.pump();
    CHECK(r.tabs->find(refused)->problem == terminals::kNoHost && r.tabs->find(refused)->held.empty());
    CHECK(r.tabs->close(r.shell, refused, 600, 16, 0) && r.tabs->close(r.shell, tab, 600, 16, 0));
    CHECK(r.strip().empty() && r.tabs->tabs().empty());
}

void test_closed_while_it_waits() {
    Rig r;
    CHECK(r.tabs->open(r.shell, "", 0));
    CHECK(r.tabs->close(r.shell, r.active(), 600, 16, 0));
    r.pump();
    CHECK(r.strip().empty() && r.shells.views.empty() && r.centre->book().terminals().empty());
}

void test_reopened_in_order_and_place() {
    Rig r;
    const auto a = r.open(), b = r.open(), c = r.open();
    CHECK(c != b && r.strip() == (std::vector<TerminalId>{1, 2, 3}));
    CHECK(r.tabs->close(r.shell, a, 600, 16, 0) && r.tabs->close(r.shell, b, 600, 16, 0));
    r.tabs->reopen();
    r.tabs->reopen();
    r.pump();
    CHECK(r.strip() == (std::vector<TerminalId>{1, 2, 3}));
    CHECK(r.tabs->find(r.active())->terminal == r.centre->book().terminals().begin()->first);    // the last asked for
}

void test_shown_before() {
    Rig r;
    CHECK(r.shell.select_tab(2, 0).is_ok());
    r.pump();
    const auto a = r.open();
    CHECK(r.tabs->shown_before(r.shell) == 2);
    const auto b = r.open();
    CHECK(r.tabs->shown_before(r.shell) == a && r.tabs->close(r.shell, a, 0, 0, 0));
    CHECK(r.active() == b && r.tabs->shown_before(r.shell) == 2);
}

void test_another_windows() {
    Rig r;
    (void)r.open();
    // This engine is replaced by one that has the strip and nothing else: what is typed and the size its view now has wait
    // for the first screen, the size first.
    const auto tab = r.active();
    const TerminalId id = r.tabs->find(tab)->terminal;
    r.window("w2");
    r.shells.told.clear();
    r.tabs->follow(r.shell, 0);
    CHECK(r.tabs->find(tab) != nullptr && r.tabs->find(tab)->terminal == id);
    CHECK(r.tabs->resize(tab, 120, 40) && r.tabs->input(tab, "early"));
    CHECK(r.tabs->open(r.shell, "", 0) && r.active() != tab);        // and a new tab's id is no other's
    r.pump();
    CHECK(r.shells.told.size() >= 2 && r.shells.told[0] == "1=120x40" && r.shells.told[1] == "1<early");
    CHECK(r.strip() == (std::vector<TerminalId>{1, 2}));
    // A window that has no tab for them gets one each, and stays where it is.
    Rig other;
    (void)other.open();
    other.shell.tab_strip() = window::TabStrip{};
    window::TabState ai;
    ai.tab_id = ai.session_id = 1;
    ai.group = window::TabGroup::Ai;
    ai.title = "ai1";
    CHECK(other.shell.open_tab(ai).is_ok() && other.shell.select_tab(1, 0).is_ok());
    other.window("w3");
    other.pump();
    CHECK(other.strip() == std::vector<TerminalId>{1} && other.active() == 1);
}

}  // namespace

int main() {
    test_close_and_reopen_at_once();
    test_no_shell_runs_unseen();
    test_titles();
    test_restart_and_refusal();
    test_closed_while_it_waits();
    test_reopened_in_order_and_place();
    test_shown_before();
    test_another_windows();
    if (failures != 0) return 1;
    std::printf("app_engine_window_terminals_test: ok\n");
    return 0;
}
