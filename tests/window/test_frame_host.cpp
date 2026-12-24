// Unit tests of the window's frame code around the AI tabs (src/frame_host.h FrameHost::takeAIs), over a fake
// link: no window, no Prax tree, no clock. A tab the AIs select (the saved one arriving, or another after the one
// that showed went) is no choice of the person's: the view's next round (view.h selected) must not see a change of the
// selected tab, so that it neither saves the selection nor ends the saved tab's wait. A selection the person made is
// read by the round as before. And text from outside as a log line holds it (loggable).

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "style.h"
#include "setting_shown.h"
#include "test_link_port.h"
#include "touch_attention.h"

namespace {

using namespace nexus;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

using test::FakeLink;

struct Window {
    Model model{{}};
    View view;
    FakeLink link;
    FrameHost host;
    int chosen = 0;     // the times the round would have taken a selection for the person's

    explicit Window(const std::string& savedAI) {
        view.model = &model;
        host.model = &model;
        host.view = &view;
        host.strip = sync::AIStrip({}, savedAI, {});
        host.connect(&link, "studio");
        if (model.tab_count() != 0) view.selectedId = model.tab(model.active()).id;
    }

    // What the view's round does after its strips (view.cpp): a selected tab other than the one at the round before
    // is the person's choice.
    void round() {
        if (model.tab_count() != 0 && model.tab(model.active()).id != view.selectedId) {
            view.selectedId = model.tab(model.active()).id;
            ++chosen;
            host.personSelected();
        }
    }

    std::size_t tabOf(const std::string& name) const {
        for (std::size_t i = 0; i < model.tab_count(); ++i) {
            if (model.tab(i).name == name) {
                return i;
            }
        }
        return model.tab_count();
    }
};

// The tab that showed goes: the one the strip shows in its place is not taken for the person's choice.
void removedTabIsNoChoice() {
    Window w("");
    w.link.ais({"ada", "bo"});
    w.host.pollLink();
    w.round();
    CHECK(w.chosen == 0);
    // The person chooses bo, then ada, then bo (ada shows first: the server lists no dashboard).
    CHECK(w.model.select_tab(w.tabOf("bo")));
    w.round();
    CHECK(w.model.select_tab(w.tabOf("ada")));
    w.round();
    CHECK(w.model.select_tab(w.tabOf("bo")));
    w.round();
    CHECK(w.chosen == 3);
    // bo goes from the server's AIs: ada shows again, by the strip, not by the person.
    w.link.ais({"ada"});
    w.host.pollLink();
    CHECK(w.model.tab(w.model.active()).name == "ada");
    w.round();
    CHECK(w.chosen == 3);
}

// The saved tab arrives and the strip selects it: not the person's choice either; a later choice is.
void savedTabArrivingIsNoChoice() {
    Window w("bo");
    CHECK(w.host.strip.pending());
    w.link.ais({"ada", "bo"});
    w.host.pollLink();
    CHECK(w.model.tab(w.model.active()).name == "bo" && !w.host.strip.pending());
    w.round();
    CHECK(w.chosen == 0);
    CHECK(w.model.select_tab(w.tabOf("ada")));
    w.round();
    CHECK(w.chosen == 1);
}

// While the saved tab waits, AIs that bring no tab of its AI's and select nothing leave it waiting.
void waitOutlastsOtherAIs() {
    Window w("cy");
    LinkState s;
    s.phase = sync::LinkPhase::Connected;
    s.sessions = sync::Sessions();     // an older server's state: no list, no session
    w.link.state = s;
    w.link.changed = true;
    w.host.pollLink();
    w.round();
    CHECK(w.chosen == 0 && w.host.strip.pending());
}

// Text from outside, as a log line holds it: control bytes, bytes 0x7f and above, and the backslash escaped; at most 80
// bytes, cut between two characters, never inside an escape.
void loggableEscapesAndCuts() {
    CHECK(loggable("ada") == "ada");
    CHECK(loggable("a\nb\x1b[2J") == "a\\x0ab\\x1b[2J");
    CHECK(loggable("caf\xc3\xa9") == "caf\\xc3\\xa9");
    CHECK(loggable("a\\b") == "a\\x5cb");
    CHECK(loggable("\x7f") == "\\x7f");
    CHECK(loggable(std::string(80, 'a')) == std::string(80, 'a'));
    CHECK(loggable(std::string(100, 'a')) == std::string(80, 'a') + "...");
    // An escape that would pass 80 bytes is left out whole.
    CHECK(loggable(std::string(78, 'a') + "\xff" + "b") == std::string(78, 'a') + "...");
    CHECK(loggable(std::string(76, 'a') + "\xff" + "b") == std::string(76, 'a') + "\\xff...");
    CHECK(loggable("").empty());
}

// The names of the dashboard tabs, in strip order.
std::vector<std::string> dashboardTabs(const Model& model) {
    std::vector<std::string> names;
    for (std::size_t i = 0; i < model.tab_count(); ++i)
        if (model.tab(i).kind == TabKind::Dashboard) names.push_back(model.tab(i).name);
    return names;
}

// The server's list of dashboards is the window's dashboard tabs: none, one, several, in its order, at the head of the
// strip and labelled with each one's name; each tab's address is the one the server gave for it; a dashboard that
// leaves the list loses its tab, and an address that changes is the new one.
void dashboardsAreTheServersList() {
    Window w("");
    w.link.ais({"ada"});
    w.host.pollLink();
    CHECK(dashboardTabs(w.model).empty() && w.model.tab_count() == 1);
    CHECK(w.host.dashboardUrl("Dashboard").empty());

    w.link.dashboards({{"Dashboard", "http://100.64.0.10:8080/"}});
    w.host.pollLink();
    CHECK(dashboardTabs(w.model) == std::vector<std::string>{"Dashboard"});
    CHECK(w.model.tab(0).kind == TabKind::Dashboard && w.model.tab(1).name == "ada");
    CHECK(w.host.dashboardUrl("Dashboard") == "http://100.64.0.10:8080/");

    w.link.dashboards({{"Dashboard", "http://100.64.0.10:8080/"}, {"Builds", "https://ci.test/"},
        {"Costs", "http://costs.test:9000/"}});
    w.host.pollLink();
    CHECK((dashboardTabs(w.model) == std::vector<std::string>{"Dashboard", "Builds", "Costs"}));
    CHECK(w.model.tab(3).name == "ada");
    CHECK(w.host.dashboardUrl("Builds") == "https://ci.test/" && w.host.dashboardUrl("Costs") == "http://costs.test:9000/");

    // The same names, one address moved: the same tabs, the new address.
    w.link.dashboards({{"Dashboard", "http://100.64.0.10:8080/"}, {"Builds", "https://ci.test/next/"},
        {"Costs", "http://costs.test:9000/"}});
    w.host.pollLink();
    CHECK((dashboardTabs(w.model) == std::vector<std::string>{"Dashboard", "Builds", "Costs"}));
    CHECK(w.host.dashboardUrl("Builds") == "https://ci.test/next/");

    w.link.dashboards({{"Dashboard", "http://100.64.0.10:8080/"}, {"Costs", "http://costs.test:9001/"}});
    w.host.pollLink();
    CHECK((dashboardTabs(w.model) == std::vector<std::string>{"Dashboard", "Costs"}));
    CHECK(w.host.dashboardUrl("Builds").empty() && w.host.dashboardUrl("Costs") == "http://costs.test:9001/");

    w.link.dashboards({});
    w.host.pollLink();
    CHECK(dashboardTabs(w.model).empty() && w.model.tab_count() == 1 && w.model.tab(0).name == "ada");
    CHECK(w.host.dashboardUrl("Dashboard").empty());
}

void dashboardProfilesSurviveRenames() {
    Window w("");
    policy::Host profile("client");
    w.view.windowApp.update(profile, "dashboard", "", false, false, 0, 2);
    const auto look = [&](const std::string& label) {
        return w.view.windowApp.surface.dashboardStyle(w.host.dashboardId(label));
    };
    w.link.dashboards({{"Dashboard", "https://board.test/", "sprint"}});
    w.host.pollLink();
    CHECK(look("Dashboard").style == "@sprint" && look("Dashboard").script == "@sprint");
    w.link.dashboards({{"Work queue", "https://board.test/", "sprint"}, {"Dashboard", "https://other.test/"},
        {"Copy", "https://copy.test/", "sprint"}});
    w.host.pollLink();
    CHECK(look("Work queue").style == "@sprint" && look("Work queue").script == "@sprint");
    CHECK(w.host.dashboardId("Dashboard") == "Dashboard" && look("Dashboard") == DashboardStyle{});
    CHECK(w.host.dashboardUrl("Copy").empty());
}

// A dashboard the window cannot show (a bad address), a name given twice, and one past the most a window shows get no
// tab; the rest of the list does.
void aDashboardTheWindowCannotShowHasNoTab() {
    Window w("");
    std::vector<sync::Dashboard> list{{"Bad", "ftp://files.test/"}, {"Good", "http://good.test/"},
        {"Good", "http://other.test/"}};
    for (std::size_t i = 0; i < sync::kDashboardsMax; ++i) list.push_back({"D" + std::to_string(i), "http://d.test/"});
    w.link.dashboards(list);
    w.host.pollLink();
    const std::vector<std::string> tabs = dashboardTabs(w.model);
    CHECK(tabs.size() == sync::kDashboardsMax);
    CHECK(!tabs.empty() && tabs.front() == "Good" && tabs.back() == "D" + std::to_string(sync::kDashboardsMax - 2));
    CHECK(w.host.dashboardUrl("Bad").empty() && w.host.dashboardUrl("Good") == "http://good.test/");
    CHECK(w.host.dashboardUrl("D" + std::to_string(sync::kDashboardsMax - 1)).empty());
}

// A window that starts with a dashboard tab (an older window's, or a model built with one) loses it when the first
// state the server sends lists none.
void theFirstStateWithNoDashboardsLeavesNoTab() {
    Window w("");
    CHECK(w.model.add_dashboard("Old"));
    w.link.ais({"ada"});
    w.host.pollLink();
    CHECK(dashboardTabs(w.model).empty());
}

void extensionTargetsItsConfiguredConversation() {
    Window w("");
    CHECK(!w.view.requestService("tools", "one two").empty());
    auto session = std::make_shared<sync::SessionView>();
    session->id = 42;
    session->info.aiName = "tools";
    w.link.ais({"tools"});
    w.link.state.sessions = sync::Sessions({session});
    w.link.state.sessions.setAIs({sync::ServerAI{"tools"}});
    w.host.pollLink();
    const auto count = w.link.sent.size();
    CHECK(!w.view.requestService("absent", "one two").empty() && w.link.sent.size() == count);
    CHECK(w.view.requestService("tools", "one two").empty() && w.link.sent.size() == count + 1);
    CHECK(w.link.sent.back().kind == sync::ActionKind::Send && w.link.sent.back().session == 42 &&
        w.link.sent.back().text == "one two");
}

void accountCommandsUseTheActiveConversation() {
    Window w("Ada");
    auto convo = std::make_shared<sync::SessionView>();
    convo->id = 19;
    convo->info.aiName = "Ada";
    convo->info.account = "work";
    w.link.state.phase = sync::LinkPhase::Connected;
    w.link.state.sessions = sync::Sessions({convo});
    w.link.state.sessions.setAIs({{"Ada", {{"work", "Work"}, {"home", ""}}}, {"Bo"}});
    w.link.changed = true;
    w.host.pollLink();
    CHECK(w.view.accountCaption() == "Account · Work");
    w.link.sent.clear();
    w.view.accountCommand("next");
    w.view.accountCommand("previous");
    CHECK(w.link.sent.size() == 2 && w.link.sent[0].session == 19 && w.link.sent[0].text == "+next" &&
          w.link.sent[0].kind == sync::ActionKind::SetAccount && w.link.sent[1].text == "+previous");
    // A switch waits for the updated session, without arming any sign-in.
    w.link.changed = true;
    w.host.pollLink();
    CHECK(!w.host.signIn.opener.armed());
    auto switched = std::make_shared<sync::SessionView>(*convo);
    switched->info.account = "home";
    w.link.state.sessions = sync::Sessions({switched});
    w.link.state.sessions.setAIs({{"Ada", {{"work", "Work"}, {"home", ""}}}, {"Bo"}});
    w.link.changed = true;
    w.host.pollLink();
    CHECK(w.view.accountCaption() == "Account · home");
    sync::SignInOffer other;
    other.id = 10; other.account = "work"; other.provider = "claude";
    auto wanted = other;
    wanted.id = 11; wanted.account = "home";
    w.link.state.sessions.setOffers({other, wanted});
    w.link.changed = true;
    w.host.pollLink();
    w.host.signIn.shown();
    w.host.signIn.step();
    CHECK(w.link.sent.size() == 2);
    CHECK((w.view.signInAccount() == SignInAccount{"home", "", "", "", "Ada"}));
    CHECK(w.view.activateSignIn());
    CHECK(w.view.activateSignIn());
    CHECK(w.link.sent.size() == 3 && w.link.sent.back().kind == sync::ActionKind::SignInClaim &&
          w.link.sent.back().request == 11 && w.link.sent.back().session == 19 && w.link.sent.back().account == "home");
    // Explicit selection can reopen a browser page that was closed or rejected.
    wanted.opener = w.host.signIn.opener.token();
    wanted.host = "studio";
    wanted.url = sync::SecretValue("https://claude.com/cai/oauth/authorize?client_id=test"
        "&redirect_uri=http%3A%2F%2Flocalhost%3A54545%2Fcallback&state=fakeStHostXq7wP2");
    int pages = 0;
    w.host.signIn.openUrl = [&](const std::string& url) { CHECK(url == wanted.url.bytes()); ++pages; };
    w.host.signIn.local = "studio";
    w.link.state.sessions.setOffers({other, wanted});
    w.link.changed = true;
    w.host.pollLink();
    w.host.signIn.step();
    CHECK(pages == 1);
    const auto actions = w.link.sent.size();
    CHECK(w.view.activateSignIn());
    CHECK(pages == 2 && w.link.sent.size() == actions);
    w.host.signIn.step();
    CHECK(pages == 2);
    // An older server advertises AIs without choices; no relative command is sent.
    w.link.state.sessions.setAIs({{"Ada"}, {"Bo"}});
    w.link.changed = true;
    w.host.pollLink();
    w.view.accountCommand("next");
    CHECK(w.link.sent.size() == actions && w.view.accountCaption().empty());
}

void accountPickerRechecksTheServerRoster() {
    Window w("chat");
    std::vector<sync::AccountChoice> choices{{"first", "Personal"}, {"second", "Work", true}, {"third", ""}};
    const auto publish = [&](sync::SessionId id, const std::string& account) {
        auto session = std::make_shared<sync::SessionView>();
        session->id = id;
        session->info = {"chat", "codex", account, "", ""};
        w.link.state.phase = sync::LinkPhase::Connected;
        w.link.state.sessions = sync::Sessions({session});
        w.link.state.sessions.setAIs({{"chat", choices}});
        w.link.changed = true;
        w.host.pollLink();
    };
    publish(8, "");
    w.link.sent.clear();
    const auto highlighted = [&]() -> std::string {
        if (!w.view.accountPicker) return {};
        const auto& p = *w.view.accountPicker;
        return p.highlighted < p.options.size() ? p.options[p.highlighted].name : std::string();
    };
    w.view.pickerCommand("next");
    CHECK(highlighted() == "first");
    w.view.pickerCommand("cancel");
    w.view.pickerCommand("previous");
    CHECK(highlighted() == "third" && w.link.sent.empty());
    w.view.chooseAccount("unlinked");
    CHECK(w.link.sent.empty());
    w.view.pickerCommand("cancel");

    publish(8, "first");
    w.view.pickerCommand("open");
    CHECK(highlighted() == "first");
    w.view.pickerCommand("confirm");       // already the confirmed account
    CHECK(w.link.sent.empty() && !w.view.accountPicker);
    w.view.pickerCommand("next");
    CHECK(highlighted() == "second");
    choices.erase(choices.begin() + 1);
    publish(8, "first");
    w.view.chooseAccount("second");        // click from an older rendered roster
    CHECK(w.link.sent.empty());
    w.view.pickerCommand("cancel");

    w.view.pickerCommand("next");
    CHECK(highlighted() == "third");
    publish(9, "first");
    w.view.pickerCommand("confirm");       // cannot confirm the choice for the old session
    CHECK(w.link.sent.empty());
}

void automaticAccountIsASelectionMode() {
    sync::SessionView session;
    session.id = 31;
    session.info.account = "auto";
    session.info.autoAccount = true;
    sync::ServerAI roster{"chat", {{"auto"}, {"work"}}, true};
    auto picker = AccountPicker::open(2, session, roster, 0);
    CHECK(picker && picker->options.size() == 3);
    if (!picker || picker->options.size() != 3) return;
    CHECK(picker->highlighted == 0 && picker->current == sync::kAutoAccountTarget);
    CHECK(picker->rowLabel(picker->options[0], "auto") == "auto");
    CHECK(picker->rowLabel(picker->options[1], "auto") == "auto (account)");
    CHECK(!picker->choice(sync::kAutoAccountTarget));
    CHECK(picker->choice("auto") == "auto");  // pin the actual account named "auto"

    session.info.account = "work";
    CHECK(!picker->refresh(2, session, roster));  // the server rotated while the menu was open
    roster.accounts.resize(1);
    picker = AccountPicker::open(2, session, roster, 0);
    CHECK(picker && picker->options.size() == 1 && !picker->choice(sync::kAutoAccountTarget));
}

void savedStateShowsTheSelectedEmailWithoutStartingSignIn() {
    Model model({}, {"sprint"});
    View view;
    view.model = &model;
    FrameHost host;
    host.model = &model;
    host.view = &view;
    host.strip = sync::AIStrip({}, "Ada", {});
    auto conversation = std::make_shared<sync::SessionView>();
    conversation->id = 42;
    conversation->info = {"Ada", "codex", "second", "", ""};
    sync::Sessions saved({conversation});
    saved.setAIs({{"Ada", {{"first", "Home", true, "home@example.test"}, {"second", "Work", true, "work@example.test"}}}});
    host.showState(saved, false);
    CHECK((view.signInAccount() == SignInAccount{"second", "Work", "work@example.test", "codex", "Ada"}));
    CHECK(!view.activateSignIn() && !host.signIn.opener.armed());
}

void logoutUsesTheConfirmedAccountAndReturnsToSignIn() {
    Window w("chat");
    auto snapshot = [&](const std::string& harness, const std::string& account, bool needsSignIn, std::uint64_t next, bool automatic = false) {
        auto session = std::make_shared<sync::SessionView>();
        session->id = 31;
        session->info = {"chat", harness, account, "", ""};
        session->info.autoAccount = automatic;
        w.link.state.phase = sync::LinkPhase::Connected;
        w.link.state.sessions = sync::Sessions({session});
        w.link.state.sessions.setAIs({{"chat", {{"home", "Home", false}, {"work", "Work", needsSignIn}}}});
        w.link.state.sessions.setNextAction(next);
        w.link.changed = true;
        w.host.pollLink();
    };
    snapshot("claude", "home", false, 1);
    w.link.sent.clear();
    const auto i = w.model.active();
    w.model.set_draft(i, "/logout");
    w.view.submit(i, true);
    w.view.submit(i, false);
    CHECK(w.link.sent.empty() && w.model.tab(i).draft == "/logout");
    w.view.accountCommand("next");
    CHECK(!w.view.signOut() && w.link.sent.size() == 1);
    snapshot("claude", "work", false, 9);
    CHECK(w.view.signOut() && w.link.sent.size() == 2);
    CHECK(w.link.sent.back().kind == sync::ActionKind::SignOut && w.link.sent.back().session == 31 &&
          w.link.sent.back().account == "work" && w.link.sent.back().text.empty());
    CHECK(!w.view.signOut() && w.link.sent.size() == 2);
    snapshot("claude", "work", true, 10);
    CHECK(w.view.signInAccount().name == "work");
    CHECK(w.view.signOut() && w.link.sent.size() == 3);
    snapshot("muse", "work", false, 11);
    CHECK(w.view.signOut() && w.link.sent.size() == 4);
    snapshot("claude", "work", false, 12, true);
    CHECK(w.view.signOut() && w.link.sent.back().account == "work");
    snapshot("claude", "unlinked", false, 13);
    CHECK(!w.view.signOut() && w.link.sent.size() == 5);
}

// The sign-in and sign-out sentences the window says are the profile's (ui_text), never C++ near-copies of them: a
// sign-out with no link to the server says connect_sign_out (from /logout and from the account card alike), and a
// sign-in that only a window on the server's machine can open (a mock harness's private page, from a window off that
// machine) says sign_in_server_machine, from the card's row and from Enter alike. Plant: "Reconnect to the nexus server
// before signing out." and "Open nexus on the server machine to sign in to <account>." worded in C++.
void signInSentencesAreThePolicys() {
    {
        Window w("chat");
        w.view.windowApp.surface.words.connect_sign_out = "Sign-out needs the server (fixture).";
        CHECK(!w.view.signOut() && w.view.problem == "Sign-out needs the server (fixture).");
        w.view.problem.clear();
        std::string account, shown, next;
        CHECK(!w.view.logoutTarget(account, shown, next) && w.view.problem == "Sign-out needs the server (fixture).");
    }
    Window w("chat");
    w.view.windowApp.surface.words.sign_in_server_machine = "Sign in from the server's machine (fixture).";
    auto session = std::make_shared<sync::SessionView>();
    session->id = 10;
    session->info = {"chat", "mock", "personal", "", ""};
    w.link.state.phase = sync::LinkPhase::Connected;
    w.link.state.sessions = sync::Sessions({session});
    w.link.state.sessions.setAIs({{"chat", {{"personal", "Personal", true}}}});
    w.link.state.sessions.setNextAction(1);
    w.link.changed = true;
    w.host.pollLink();
    const auto tab = w.model.tab(w.model.active()).id;
    w.link.sent.clear();
    w.view.accountAction("sign_in:personal");
    CHECK(w.link.sent.empty() && w.view.signInFeedback(tab) == "Sign in from the server's machine (fixture).");
    w.view.windowApp.surface.words.sign_in_server_machine = "Only on the server's machine (fixture).";
    CHECK(w.view.activateSignIn() && w.link.sent.empty());
    CHECK(w.view.signInFeedback(tab) == "Only on the server's machine (fixture).");
}

// Opening a page already claimed elsewhere must use the same profile words as reopening it.
// Change the words between the card and Enter so stale feedback cannot satisfy the next check.
void signInOwnerSentencesFollowTheProfile() {
    Window w("chat");
    auto session = std::make_shared<sync::SessionView>();
    session->id = 10;
    session->info = {"chat", "claude", "personal", "", ""};
    w.link.state.phase = sync::LinkPhase::Connected;
    w.link.state.sessions = sync::Sessions({session});
    w.link.state.sessions.setAIs({{"chat", {{"personal", "Personal", true}}}});
    w.link.state.sessions.setNextAction(1);
    auto offer = sync::SignInOffer{.id = 41, .account = "personal", .provider = "claude", .opener = "elsewhere"};
    w.link.state.sessions.setOffers({offer});
    w.link.changed = true;
    w.host.pollLink();
    const auto tab = w.model.tab(w.model.active()).id;
    auto& words = w.view.windowApp.surface.words;
    CHECK(words.sign_in_other_window == "This sign-in is open in another nexus window.");
    CHECK(words.sign_in_other_tab == "Continue this sign-in in the tab that started it.");
    w.link.sent.clear();
    words.sign_in_other_window = "Another window (card).";
    w.view.accountAction("sign_in:personal");
    CHECK(w.view.signInFeedback(tab) == "Another window (card).");
    words.sign_in_other_window = "Another window (Enter).";
    CHECK(w.view.activateSignIn());
    CHECK(w.view.signInFeedback(tab) == "Another window (Enter).");
    CHECK(w.link.sent.empty());

    offer.opener = w.host.signIn.opener.token();
    w.link.state.sessions.setOffers({offer});
    w.link.changed = true;
    w.host.pollLink();
    w.host.signIn.claimSessions["personal"] = 11;
    words.sign_in_other_tab = "Another tab (Enter).";
    CHECK(w.view.activateSignIn());
    CHECK(w.view.signInFeedback(tab) == "Another tab (Enter).");
    CHECK(w.link.sent.empty());
}

void remoteSignInCardClaimsTheSelectedAccount() {
    for (const std::string harness : {"codex", "antigravity"}) {
        Window w("chat");
        auto session = std::make_shared<sync::SessionView>();
        session->id = 10;
        session->info = {"chat", harness, "personal", "", ""};
        w.link.state.phase = sync::LinkPhase::Connected;
        w.link.state.sessions = sync::Sessions({session});
        w.link.state.sessions.setAIs({{"chat", {{"personal", "Personal", true}}}});
        w.link.state.sessions.setNextAction(1);
        w.link.changed = true;
        w.host.pollLink();
        w.host.signIn.forwardPage = [](const auto&, auto, bool, auto) -> std::unique_ptr<SignInForward> {
            CHECK(false); // A claim has no page or port yet.
            return {};
        };
        w.model.set_draft(w.model.active(), "keep my draft");
        w.link.sent.clear();
        w.view.accountAction("sign_in:personal");
        CHECK(w.link.sent.size() == 1 && w.link.sent.back().kind == sync::ActionKind::SignInClaim &&
              w.link.sent.back().pastesCode && w.link.sent.back().account == "personal" && w.link.sent.back().session == 10);
        CHECK(w.model.tab(w.model.active()).draft == "keep my draft");
        // The server counted the claim without granting it. A second click must reach it.
        w.link.state.sessions.setNextAction(w.link.sent.size() + 1);
        w.link.changed = true;
        w.host.pollLink();
        w.view.accountAction("sign_in:personal");
        CHECK(w.link.sent.size() == 2 && w.link.sent.back().kind == sync::ActionKind::SignInClaim);
    }
}

void signInFeedbackStaysInItsSession() {
    Window w("emma");
    auto emma = std::make_shared<sync::SessionView>();
    emma->id = 10;
    emma->info = {"emma", "antigravity", "personal", "", ""};
    auto rowan = std::make_shared<sync::SessionView>();
    rowan->id = 11;
    rowan->info = {"rowan", "claude", "other", "", ""};
    w.link.state.phase = sync::LinkPhase::Connected;
    w.link.state.loopback = true;
    w.link.state.sessions = sync::Sessions({emma, rowan});
    w.link.state.sessions.setAIs({{"emma", {{"personal", "", true}}}, {"rowan", {{"other", "", false}}}});
    w.link.changed = true;
    w.host.pollLink();
    w.view.accountAction("sign_in:personal");
    w.view.accountAction("sign_in:personal");
    const auto owner = w.model.tab(w.tabOf("emma")).id;
    CHECK(w.view.signInFeedback(owner).empty());   // no "Signing in to …" caption (2026-12-04)
    CHECK(w.model.select_tab(w.tabOf("rowan")));
    w.round();
    CHECK(w.view.signInFeedback(w.model.tab(w.model.active()).id).empty() && w.view.problem.empty());
    CHECK(w.view.signInFeedback(owner).empty());   // no "Signing in to …" caption (2026-12-04)

    w.model.select_tab(w.tabOf("emma"));
    auto& state = w.link.state.sessions;
    const auto token = w.host.signIn.opener.token();
    w.host.signIn.openUrl = [](const auto&) {};
    state.setOffers({sync::SignInOffer{.id = 33, .account = "personal", .provider = "antigravity",
        .opener = token, .host = "studio", .url = sync::SecretValue("https://accounts.google.com/o/oauth2/auth?test=1"),
        .codeWanted = true}});
    w.link.changed = true;
    w.host.pollBackground();
    CHECK(w.host.secrets.showing() != nullptr);
    w.host.secrets.type("4/fixture-only");
    w.host.secrets.submit();
    w.host.pollBackground();
    CHECK(w.view.signInFeedback(owner).find("Code submitted") == std::string_view::npos);   // no caption (2026-12-04)
    w.model.select_tab(w.tabOf("rowan"));
    state.setOffers({sync::SignInOffer{.id = 34, .account = "personal", .provider = "antigravity"}});
    w.link.changed = true;
    w.host.pollBackground();
    CHECK(w.view.signInFeedback(owner).find("fresh Google sign-in") != std::string_view::npos);
    CHECK(w.view.signInFeedback(w.model.tab(w.model.active()).id).empty());

    // Recovery may finish on another link after the original claim has already ended.
    state.setAIs({{"emma", {{"personal", "", false}}}, {"rowan", {{"other", "", false}}}});
    state.setOffers({});
    w.link.changed = true;
    w.host.pollBackground();
    CHECK(w.view.signInFeedback(owner).empty());

}

// Every sign-in notice has an end (Glenn, 2026-12-01: "the notice about sign-in is stuck on my screen. DO NOT DO
// THIS"; sync/sign_in_notices.h, models/SignInNotice.tla). /switch to an account with no login, and its sign-in fails:
// "did not finish" shows in that tab alone, a key in another tab leaves it, and the person's next key in its own tab
// ends it. A modifier pressed alone does not. Plant: drop the personActed call in FrameHost::event; the notice stays.
void signInNoticeEndsOnTheNextKey() {
    Window w("chat");
    auto chat = std::make_shared<sync::SessionView>();
    chat->id = 37;
    chat->info = {"chat", "claude", "first", "", ""};
    auto other = std::make_shared<sync::SessionView>();
    other->id = 38;
    other->info = {"other", "claude", "first", "", ""};
    auto publish = [&] {
        w.link.state.phase = sync::LinkPhase::Connected;
        w.link.state.sessions = sync::Sessions({std::make_shared<sync::SessionView>(*chat),
                                                std::make_shared<sync::SessionView>(*other)});
        w.link.state.sessions.setAIs({{"chat", {{"first", "First", false}, {"second", "Second", true}}},
                                      {"other", {{"first", "First", false}}}});
        w.link.state.sessions.setNextAction(w.link.sent.size() + 1);
        w.link.changed = true;
        w.host.pollBackground();
    };
    const auto key = [&](PrAppKey k) {
        PrAppEvent e{};
        e.kind = PrAppEventKind_KeyDown;
        e.keyboard.key = k;
        w.host.event(e);
    };
    publish();
    CHECK(w.model.select_tab(w.tabOf("chat")));
    const auto owner = w.model.tab(w.tabOf("chat")).id;
    w.view.selectAccount("second");
    CHECK(w.link.sent.back().kind == sync::ActionKind::SignInClaim && w.link.sent.back().account == "second");
    CHECK(w.view.signInFeedback(owner).empty()   /* no "Signing in to …" caption (2026-12-04) */);
    publish();      // the server took the claim and opened no sign-in: it failed
    CHECK(w.view.signInFeedback(owner).find("did not finish") != std::string_view::npos);
    publish();      // frames go by: it is not a progress notice, so only an action ends it
    CHECK(w.view.signInFeedback(owner).find("did not finish") != std::string_view::npos);
    CHECK(w.model.select_tab(w.tabOf("other")));
    key(PrAppKey('H'));
    CHECK(w.view.signInFeedback(owner).find("did not finish") != std::string_view::npos);
    CHECK(w.model.select_tab(w.tabOf("chat")));
    key(PrAppKey_Shift);
    CHECK(w.view.signInFeedback(owner).find("did not finish") != std::string_view::npos);
    key(PrAppKey('H'));
    CHECK(w.view.signInFeedback(owner).empty());
    // Escape ends one too.
    w.view.selectAccount("second");
    publish();
    CHECK(!w.view.signInFeedback(owner).empty());
    key(PrAppKey_Escape);
    CHECK(w.view.signInFeedback(owner).empty());
}

// A sign-in that ends as another account is no failure (Glenn, 2026-12-01: "nexus says 'sign in with this account', i
// go to the browser and sign in to that account. the end."): the person signed in as "third" in the browser while
// "second" was the one picked, the server kept the login under third and moved the conversation there
// (Hub::signInEnrolledAs), and the window says nothing of a sign-in that "did not finish". Plant: drop landedElsewhere
// in FrameHost::settleLogin; the "did not finish" notice shows.
void signInAsAnotherAccountSaysNothing() {
    Window w("chat");
    auto chat = std::make_shared<sync::SessionView>();
    chat->id = 37;
    chat->info = {"chat", "claude", "first", "", ""};
    bool thirdNeeds = true;
    auto publish = [&] {
        w.link.state.phase = sync::LinkPhase::Connected;
        w.link.state.sessions = sync::Sessions({std::make_shared<sync::SessionView>(*chat)});
        w.link.state.sessions.setAIs({{"chat", {{"first", "First", false}, {"second", "Second", true},
                                                {"third", "Third", thirdNeeds}}}});
        w.link.state.sessions.setNextAction(w.link.sent.size() + 1);
        w.link.changed = true;
        w.host.pollBackground();
    };
    publish();
    CHECK(w.model.select_tab(w.tabOf("chat")));
    const auto owner = w.model.tab(w.tabOf("chat")).id;
    w.view.selectAccount("second");
    CHECK(w.link.sent.back().kind == sync::ActionKind::SignInClaim && w.link.sent.back().account == "second");
    CHECK(w.view.signInFeedback(owner).empty()   /* no "Signing in to …" caption (2026-12-04) */);
    // The server: second's sign-in ended, third is signed in, and the conversation is on third.
    chat->info.account = "third";
    thirdNeeds = false;
    publish();
    CHECK(w.view.signInFeedback(owner).empty());
    publish();
    CHECK(w.view.signInFeedback(owner).empty());
}

// Claude's authorize page takes whichever account the browser is signed in to Claude as, and says so only in small
// print (Glenn, 2026-12-01, of "Logged in as glenn@mas-bandwidth.com" under an Authorize meant for
// glenn.fiedler@gmail.com: "it's a footgun"). A Claude sign-in opened while another of the AI's accounts is signed in
// already goes to Claude's choose-the-account page with the wanted email, not straight to Authorize; a first account's
// sign-in, another harness's, and the try after one that asked and did not finish open the address as it is. Plant:
// return {} from FrameHost::chooseAccountFirst; the first check fails.
void claudeSignInAsksForTheAccount() {
    const std::string url = "https://claude.com/cai/oauth/authorize?code=true&client_id=c1&redirect_uri=http%3A%2F%2F"
                            "localhost%3A49862%2Fcallback&state=S1&login_hint=second%40example.test";
    const std::string asked = "https://claude.ai/login?email=second%40example.test&selectAccount=true&returnTo="
                              "%2Foauth%2Fauthorize%3Fcode%3Dtrue%26client_id%3Dc1%26redirect_uri%3Dhttp%253A%252F"
                              "%252Flocalhost%253A49862%252Fcallback%26state%3DS1";
    Window w("chat");
    auto chat = std::make_shared<sync::SessionView>();
    chat->id = 37;
    chat->info = {"chat", "claude", "first", "", ""};
    bool firstNeeds = false;
    auto publish = [&] {
        w.link.state.phase = sync::LinkPhase::Connected;
        w.link.state.sessions = sync::Sessions({std::make_shared<sync::SessionView>(*chat)});
        w.link.state.sessions.setAIs({{"chat", {{"first", "First", firstNeeds, "first@example.test"},
                                                {"second", "Second", true, "second@example.test"},
                                                {"bare", "Bare", true}}}});
        w.link.state.sessions.setNextAction(w.link.sent.size() + 1);
        w.link.changed = true;
        w.host.pollBackground();
    };
    publish();
    CHECK(w.model.select_tab(w.tabOf("chat")));
    // first is signed in, second is being signed in: the browser is asked for second's account.
    CHECK(w.host.signIn.browserUrl("claude", "second", url) == asked);
    // Not for another harness's page, nor an account with no email to ask for.
    CHECK(w.host.signIn.browserUrl("codex", "second", url) == url);
    CHECK(w.host.signIn.browserUrl("claude", "bare", url) == url);
    // No other account signed in: nothing in the browser to mistake, so the address as it is.
    firstNeeds = true;
    publish();
    CHECK(w.host.signIn.browserUrl("claude", "second", url) == url);
    firstNeeds = false;
    publish();
    // A try that asked and did not finish: the next try opens the address as it is, and the one after asks again.
    w.view.selectAccount("second");
    CHECK(w.link.sent.back().kind == sync::ActionKind::SignInClaim && w.link.sent.back().account == "second");
    CHECK(w.host.signIn.browserUrl("claude", "second", url) == asked);
    publish();      // the server took the claim and opened no sign-in: it failed
    CHECK(w.host.signIn.browserUrl("claude", "second", url) == url);
    w.view.selectAccount("second");
    publish();      // and the plain try failed too
    CHECK(w.host.signIn.browserUrl("claude", "second", url) == asked);
}

// The account it was signing in to is unlinked from the AI while its sign-in runs: the login is dropped, and no caption
// stands, before or after (no "Signing in to …" since 2026-12-04; the sweep of the progress notices that remain, a
// reopened sign-in's, is sync/sign_in_notices.h's, walked by sign_in_notice_walk against models/SignInNotice.tla).
void signInProgressEndsWithItsFlow() {
    Window w("chat");
    auto chat = std::make_shared<sync::SessionView>();
    chat->id = 37;
    chat->info = {"chat", "claude", "first", "", ""};
    bool linked = true;
    auto publish = [&] {
        w.link.state.phase = sync::LinkPhase::Connected;
        w.link.state.sessions = sync::Sessions({std::make_shared<sync::SessionView>(*chat)});
        if (linked) w.link.state.sessions.setAIs({{"chat", {{"first", "First", false}, {"second", "Second", true}}}});
        else w.link.state.sessions.setAIs({{"chat", {{"first", "First", false}}}});
        w.link.state.sessions.setNextAction(w.link.sent.size() + 1);
        w.link.changed = true;
        w.host.pollBackground();
    };
    publish();
    const auto owner = w.model.tab(w.model.active()).id;
    w.view.selectAccount("second");
    CHECK(w.view.signInFeedback(owner).empty()   /* no "Signing in to …" caption (2026-12-04) */);
    linked = false;
    publish();
    CHECK(w.view.signInFeedback(owner).empty());
}

// Picking another account while a sign-in is pending in the tab starts the new one at once and drops the old one; it
// never answers "Finish the pending account sign-in first." (Glenn, 2026-12-01: "NO i don't want that.").
void pickingAnotherAccountReplacesThePendingSignIn() {
    Window w("chat");
    auto chat = std::make_shared<sync::SessionView>();
    chat->id = 37;
    chat->info = {"chat", "claude", "first", "", ""};
    auto publish = [&] {
        w.link.state.phase = sync::LinkPhase::Connected;
        w.link.state.sessions = sync::Sessions({std::make_shared<sync::SessionView>(*chat)});
        w.link.state.sessions.setAIs({{"chat", {{"first", "First", false}, {"second", "Second", true},
                                                {"third", "Third", true}}}});
        w.link.state.sessions.setNextAction(w.link.sent.size() + 1);
        w.link.changed = true;
        w.host.pollBackground();
    };
    publish();
    const auto owner = w.model.tab(w.model.active()).id;
    w.view.selectAccount("second");
    CHECK(w.link.sent.back().kind == sync::ActionKind::SignInClaim && w.link.sent.back().account == "second");
    const auto sent = w.link.sent.size();
    w.view.selectAccount("third");
    CHECK(w.link.sent.size() == sent + 1);
    CHECK(w.link.sent.back().kind == sync::ActionKind::SignInClaim && w.link.sent.back().account == "third");
    CHECK(w.view.signInFeedback(owner).find("Finish the pending") == std::string_view::npos);
    CHECK(w.view.signInFeedback(owner).empty()   /* no "Signing in to …" caption (2026-12-04) */);
    // And back again: the first choice is not stuck as pending either.
    w.view.selectAccount("second");
    CHECK(w.link.sent.back().kind == sync::ActionKind::SignInClaim && w.link.sent.back().account == "second");
}

// While a tab signs in to an account, the sign-in card highlights that account, never the one the session was on
// (Glenn, 2026-12-01: "Signing in to glenn.fiedler@gmail.com…" under a highlighted rowan@mas-bandwidth.com). Both
// ways in: Enter on the card (sign_in:) and /account. Plant: drop signingIn from FrameHost::previewAccounts; the
// highlight stays on "first".
void signInCardHighlightsTheAccountBeingSignedIn() {
    Window w("chat");
    auto chat = std::make_shared<sync::SessionView>();
    chat->id = 37;
    chat->info = {"chat", "claude", "first", "", ""};
    std::string offered;    // the account whose flow the server opened for this window, once claimed
    auto publish = [&] {
        w.link.state.phase = sync::LinkPhase::Connected;
        w.link.state.sessions = sync::Sessions({std::make_shared<sync::SessionView>(*chat)});
        w.link.state.sessions.setAIs({{"chat", {{"first", "First", true}, {"second", "Second", true},
                                                {"third", "Third", true}}}});
        if (!offered.empty())
            w.link.state.sessions.setOffers({sync::SignInOffer{.id = 41, .account = offered, .provider = "claude",
                                                                .opener = w.host.signIn.opener.token()}});
        w.link.state.sessions.setNextAction(w.link.sent.size() + 1);
        w.link.changed = true;
        w.host.pollBackground();
    };
    const auto highlighted = [&] {
        const auto picker = w.view.previewAccounts(0);
        return picker ? picker->options.at(picker->highlighted).name : std::string("(none)");
    };
    publish();
    CHECK(highlighted() == "first");                    // nothing pending: the session's account
    w.view.accountAction("sign_in:second");
    CHECK(w.link.sent.back().kind == sync::ActionKind::SignInClaim && w.link.sent.back().account == "second");
    CHECK(w.host.signingIn(37) == "second");
    CHECK(highlighted() == "second");
    offered = "second";
    publish();                                          // frames go by while the browser is open
    CHECK(w.host.signingIn(37) == "second");
    CHECK(highlighted() == "second");
    // The arrows step from the account being signed in.
    w.view.pickerCommand("next");
    CHECK(w.view.accountPicker && w.view.accountPicker->options.at(w.view.accountPicker->highlighted).name == "third");
    w.view.pickerCommand("cancel");
    w.view.selectAccount("third");                      // a newer pick replaces it, and the card follows
    CHECK(highlighted() == "third");
}

// A Codex conversation on a signed-out account, its sign-in card up, is taken back to a signed-in account of the same
// AI from the card: its row, its Enter (the picker's confirm, with the shipped centered card and sign-in on select), and
// the /account card's row (2026-12-04: stella on codex-main, signed out, with codex-space signed in; "via /select i
// couldn't get her back"). Each sends the switch, from the account the conversation is on. A signed-out other account
// is signed in first and switched to once signed in. Plant: FrameHost::accountAction's "sign_in:" and chooseAccount
// call startLogin(target) with no select, as before the fix: a signed-in row ends the sign-in notice and sends nothing.
void signInCardSwitchesToASignedInAccount() {
    const auto start = [](Window& w) {
        auto stella = std::make_shared<sync::SessionView>();
        stella->id = 2;
        stella->info = {"stella", "codex", "codex-main", "", ""};
        w.link.state.phase = sync::LinkPhase::Connected;
        w.link.state.loopback = true;   // the window on the server's machine, as on the Studio: it opens the page
        w.link.state.sessions = sync::Sessions({stella});
        w.link.state.sessions.setAIs({{"stella", {{"codex-main", "", true, "glenn@mas-bandwidth.test"},
                                                  {"codex-space", "", false, "glenn@spacegame.test"},
                                                  {"codex-third", "", true, "third@spacegame.test"}}}});
        w.link.state.sessions.setNextAction(w.link.sent.size() + 1);
        w.link.changed = true;
        w.host.pollLink();
        CHECK(w.view.signInAccount().name == "codex-main");     // the card is up, on the signed-out account
        w.link.sent.clear();
    };
    const auto switched = [](const Window& w) {
        return w.link.sent.size() == 1 && w.link.sent.back().kind == sync::ActionKind::SetAccount &&
               w.link.sent.back().session == 2 && w.link.sent.back().text == "codex-space" &&
               w.link.sent.back().account == "codex-main";
    };
    {   // A click on the card's row, or its Enter: both are "sign_in:<account>" (client/accounts.star).
        Window w("stella");
        start(w);
        w.view.accountAction("sign_in:codex-space");
        CHECK(switched(w));
    }
    {   // The picker's Enter on the centered card that signs in on select (the shipped config).
        Window w("stella");
        w.view.windowApp.centeredAccounts = true;
        w.view.windowApp.signInOnSelect = true;
        start(w);
        w.view.pickerCommand("open");
        w.view.pickerCommand("next");
        CHECK(w.view.accountPicker && w.view.accountPicker->options.at(w.view.accountPicker->highlighted).name ==
                                          "codex-space");
        w.view.pickerCommand("confirm");
        CHECK(switched(w));
    }
    {   // The /account card's row, and /account <account>: the same.
        Window w("stella");
        start(w);
        w.view.selectAccount("codex-space");
        CHECK(switched(w));
    }
    {   // The picker was open before the server discovered the target had lost its login.
        Window w("stella");
        start(w);
        w.view.selectAccount("codex-space");
        CHECK(switched(w));
        auto publish = [&](bool needs, unsigned next) {
            w.link.state.sessions.setAIs({{"stella", {{"codex-main", "", true}, {"codex-space", "", needs}}}});
            w.link.state.sessions.setNextAction(next);
            w.link.changed = true;
            w.host.pollLink();
        };
        publish(true, 2);
        CHECK(w.link.sent.size() == 2 && w.link.sent.back().kind == sync::ActionKind::SignInClaim &&
              w.link.sent.back().account == "codex-space" && w.link.sent.back().session == 2);
        publish(true, 2);
        CHECK(w.link.sent.size() == 2);
        publish(false, 3);
        CHECK(w.link.sent.size() == 3 && w.link.sent.back().kind == sync::ActionKind::SetAccount &&
              w.link.sent.back().text == "codex-space" && w.link.sent.back().account == "codex-main");
    }
    {   // A saved login switched immediately, then ChatGPT refused its first turn.
        Window w("stella");
        start(w);
        w.view.selectAccount("codex-space");
        auto session = std::make_shared<sync::SessionView>(*w.link.state.sessions.find(2));
        session->info.account = "codex-space";
        w.link.state.sessions = sync::Sessions({session});
        auto publish = [&](bool refused) {
            w.link.state.sessions.setAIs({{"stella", {{"codex-main", "", false}, {"codex-space", "", refused}}}});
            w.link.state.sessions.setNextAction(2);
            w.link.changed = true;
            w.host.pollLink();
        };
        publish(false);
        CHECK(w.link.sent.size() == 1);
        publish(true);
        publish(true);
        CHECK(w.link.sent.size() == 2 && w.link.sent.back().kind == sync::ActionKind::SignInClaim &&
              w.link.sent.back().account == "codex-space" && w.link.sent.back().session == 2);
    }
    {   // A signed-out other account: signed in first, and the conversation moves once it is.
        Window w("stella");
        start(w);
        w.view.accountAction("sign_in:codex-third");
        CHECK(w.link.sent.size() == 1 && w.link.sent.back().kind == sync::ActionKind::SignInClaim &&
              w.link.sent.back().account == "codex-third");
        CHECK(w.host.signingIn(2) == "codex-third");
    }
    {   // The conversation's own signed-out account: its sign-in alone, no switch.
        Window w("stella");
        start(w);
        w.view.accountAction("sign_in:codex-main");
        CHECK(w.link.sent.size() == 1 && w.link.sent.back().kind == sync::ActionKind::SignInClaim &&
              w.link.sent.back().account == "codex-main");
    }
}

// A fresh install is the primary conversation and no AIs (setup makes it alone; the server says "1 account and 0 AIs"):
// its tab still has the sign-in card, which lists the account its session is on, and Enter on the card signs in to it.
// On a cold Ubuntu and a cold Windows machine the window came up after setup with an empty tab and no card: the card's
// options came from the server's list of AIs, where the primary conversation is not. Plant: activeAccountRoster
// without the primary conversation's own roster; the picker is empty and the card's action sends nothing.
void aFreshPrimaryConversationHasItsSignInCard() {
    Window w(kPrimaryChat);
    auto chat = std::make_shared<sync::SessionView>();
    chat->id = 1;
    chat->info = {kPrimaryChat, "claude", "main", "", ""};
    chat->info.primaryAccount = sync::AccountChoice{"main", "main", true};
    auto publish = [&] {
        w.link.state.phase = sync::LinkPhase::Connected;
        w.link.state.sessions = sync::Sessions({std::make_shared<sync::SessionView>(*chat)});    // and no AIs
        w.link.state.sessions.setNextAction(w.link.sent.size() + 1);
        w.link.changed = true;
        w.host.pollBackground();
    };
    publish();
    CHECK(w.model.tab_count() == 1 && w.model.tab(0).primaryChat());
    if (w.model.tab_count() != 1) return;
    CHECK(w.view.signInAccount().name == "main");       // the card is asked for
    const auto picker = w.view.previewAccounts(0);      // and has its one account to list
    CHECK(picker.has_value());
    CHECK(picker && picker->options.size() == 1 && picker->options[0].name == "main" && picker->current == "main");
    // Enter on the card: the sign-in is claimed for that account.
    const std::size_t before = w.link.sent.size();
    w.view.accountAction("sign_in:main");
    CHECK(w.link.sent.size() > before);
    CHECK(w.link.sent.size() > before && w.link.sent.back().kind == sync::ActionKind::SignInClaim &&
          w.link.sent.back().account == "main");
    // Signed in: nothing to sign in to, and the account is still the tab's one choice.
    chat->info.primaryAccount->needsSignIn = false;
    publish();
    CHECK(w.view.signInAccount().name.empty());
    const auto after = w.view.previewAccounts(0);
    CHECK(after && after->options.size() == 1 && after->options[0].name == "main");
    // A session on another account than the one the server names for it has no roster made up for it.
    chat->info.account = "other";
    publish();
    CHECK(!w.view.previewAccounts(0).has_value());
}

// A sign-in that reopened a flow this window held ends with that flow (models/WindowLogin.tla FlowLive, witness
// WLoginReopen). Before, the flow ending unsigned left it pending for good: "Signing in to" highlighted, and once the
// account was signed in some other way, the conversation was switched to it long after the person had given up.
// Plant: drop `login.flow = offer->id` from FrameHost::startLogin; signingIn stays "second" and a switch is sent.
void reopenedSignInEndsWithItsFlow() {
    Window w("chat");
    auto chat = std::make_shared<sync::SessionView>();
    chat->id = 37;
    chat->info = {"chat", "claude", "first", "", ""};
    bool secondNeeds = true;
    std::vector<sync::SignInOffer> offers;
    auto publish = [&] {
        w.link.state.phase = sync::LinkPhase::Connected;
        w.link.state.sessions = sync::Sessions({std::make_shared<sync::SessionView>(*chat)});
        w.link.state.sessions.setAIs({{"chat", {{"first", "First", false}, {"second", "Second", secondNeeds},
                                                {"third", "Third", true}}}});
        w.link.state.sessions.setOffers(offers);
        w.link.state.sessions.setNextAction(w.link.sent.size() + 1);
        w.link.changed = true;
        w.host.pollLink();
    };
    publish();
    const auto mine = w.host.signIn.opener.token();
    w.view.selectAccount("second");                     // claims "second"; the server opens its flow for this window
    offers = {sync::SignInOffer{.id = 41, .account = "second", .provider = "claude", .opener = mine}};
    publish();
    w.view.loginAccount("third");                       // a newer pick: "second"'s claim is dropped, its flow stays
    w.view.selectAccount("second");                     // back again: it reopens flow 41, sending nothing
    CHECK(w.host.signingIn(37) == "second");
    CHECK(w.host.loginTrace(37).action == 0 && w.host.loginTrace(37).flow == 41);
    offers = {sync::SignInOffer{.id = 42, .account = "second", .provider = "claude", .opener = ""}};
    publish();                                          // flow 41 expired; the server offers a fresh one to any window
    CHECK(w.host.signingIn(37).empty());
    const auto sent = w.link.sent.size();
    secondNeeds = false;
    offers.clear();
    publish();                                          // "second" signed in another way: nothing moves
    CHECK(w.link.sent.size() == sent);
    for (std::size_t i = sent; i < w.link.sent.size(); ++i) CHECK(w.link.sent[i].kind != sync::ActionKind::SetAccount);
}

// A switch the native window's relay cut never reaches the server, so the tab stops waiting for it (models/
// WindowLogin.tla SelectionSettles, witness WLoginStuckCut). Before, the account menu, picker and card stayed hidden
// until some later action happened to be applied. Plant: drop the erase in FrameHost::pollLink's cut handling.
void cutSwitchIsNotWaitedFor() {
    Window w("chat");
    auto chat = std::make_shared<sync::SessionView>();
    chat->id = 37;
    chat->info = {"chat", "claude", "first", "", ""};
    auto publish = [&](std::uint64_t next) {
        w.link.state.phase = sync::LinkPhase::Connected;
        w.link.state.cut.clear();
        w.link.state.sessions = sync::Sessions({std::make_shared<sync::SessionView>(*chat)});
        w.link.state.sessions.setAIs({{"chat", {{"first", "First", false}, {"second", "Second", false}}}});
        w.link.state.sessions.setNextAction(next);
        w.link.changed = true;
        w.host.pollLink();
    };
    publish(1);
    w.view.switchAccount("second");
    CHECK(!w.link.sent.empty() && w.link.sent.back().kind == sync::ActionKind::SetAccount);
    const auto number = w.link.sent.size();
    CHECK(w.host.loginTrace(37).selection == number);
    CHECK(!w.view.accountMenuRows());                   // hidden while the switch is in flight
    LinkState lost = w.link.state;
    lost.phase = sync::LinkPhase::Failed;
    lost.problem = "nexus-link-relay in WSL2 ended (exit 1)";
    lost.cut = {number};
    w.link.state = lost;
    w.link.changed = true;
    w.host.pollLink();
    publish(number);                                    // back: the server never applied it
    CHECK(w.host.loginTrace(37).selection == 0);
    CHECK(w.view.accountMenuRows().has_value());
}

void enterDuringAccountSwitchWaitsForServerState() {
    Window w("chat");
    auto session = std::make_shared<sync::SessionView>();
    session->id = 10;
    session->info = {"chat", "grok", "first", "", ""};
    auto snapshot = [&](std::uint64_t next, bool switchAccount) {
        auto current = std::make_shared<sync::SessionView>(*session);
        if (switchAccount) current->info.account = "second";
        w.link.state.phase = sync::LinkPhase::Connected;
        w.link.state.loopback = true;
        w.link.state.sessions = sync::Sessions({current});
        w.link.state.sessions.setAIs({{"chat", {{"first", "", false}, {"second", "", true}}}});
        w.link.state.sessions.setNextAction(next);
        w.link.changed = true;
        w.host.pollLink();
    };
    snapshot(1, false);
    w.link.sent.clear();
    const auto tab = w.model.active();
    w.model.set_draft(tab, "must survive");
    w.view.accountCommand("next");
    snapshot(1, false); // transport activity before the server has applied selection
    w.view.submit(tab, false);
    CHECK(w.link.sent.size() == 1 && w.model.tab(tab).draft == "must survive");
    snapshot(2, true);
    w.view.submit(tab, false);
    CHECK(w.link.sent.size() == 2 && w.link.sent.back().kind == sync::ActionKind::SignInClaim &&
          w.link.sent.back().account == "second" && w.model.tab(tab).draft == "must survive");
    // A fork's account command may leave the current account unchanged.
    snapshot(3, false);
    w.view.accountCommand("stay");
    snapshot(4, false);
    w.view.submit(tab, false);
    CHECK(w.link.sent.size() == 4 && w.link.sent.back().kind == sync::ActionKind::Send);
}

void remoteSlotEnrollment(bool cancelSupported) {
    Window w("chat");
    auto session = std::make_shared<sync::SessionView>();
    session->id = 37;
    session->info = {"chat", "claude", "first", "", ""};
    std::vector<sync::SignInOffer> offers;
    bool secondUnsigned = true;
    auto publish = [&] {
        w.link.state.phase = sync::LinkPhase::Connected;
        w.link.state.sessions = sync::Sessions({std::make_shared<sync::SessionView>(*session)});
        w.link.state.sessions.setAIs({{"chat", {{"first", "First", false}, {"second", "Second", secondUnsigned}}}});
        w.link.state.sessions.setOffers(offers);
        w.link.state.sessions.setNextAction(w.link.sent.size() + 1);
        w.link.changed = true;
        w.host.pollBackground();
    };
    sync::SignInOffer second;
    second.id = 2; second.account = "second"; second.provider = "claude"; second.host = "studio";
    second.cancelSupported = cancelSupported;
    second.opener = w.host.signIn.opener.token();
    second.url = sync::SecretValue("https://claude.com/cai/oauth/authorize?client_id=test"
        "&redirect_uri=http%3A%2F%2Flocalhost%3A54546%2Fcallback&state=fakeSecond");
    w.host.signIn.local = "laptop";
    w.host.signIn.openGate = [](const sync::SignInTarget&) { return std::unique_ptr<SignInGate>(); };
    std::vector<std::string> pages;
    w.host.signIn.openUrl = [&](const std::string& url) { pages.push_back(url); };
    publish();
    w.model.set_draft(w.model.active(), "keep my draft");
    const auto beforeEnrollment = w.link.sent.size();
    w.view.loginAccount("second");
    CHECK(w.link.sent.size() == beforeEnrollment + 1 && w.link.sent.back().kind == sync::ActionKind::SignInClaim);
    CHECK(w.link.sent.back().account == "second");
    offers = {second}; publish();
    CHECK(pages.size() == 1 && pages.back() == second.url.bytes());
    CHECK(w.host.signIn.opener.gate() == second.id);
    // Server completion is processed while hidden, with no renderer or frame build.
    secondUnsigned = false; offers.clear(); publish();
    CHECK(w.view.signInAccount().name.empty() && w.view.problem.empty());
    CHECK(!w.host.signIn.opener.gate());
    for (const auto& action : w.link.sent) {
        CHECK(action.kind != sync::ActionKind::SignOut && action.kind != sync::ActionKind::SetAccount);
    }
    CHECK(w.model.tab(w.model.active()).draft == "keep my draft");
}

void goalCancellationWaitsForServer() {
    Window w("chat");
    auto session = std::make_shared<sync::SessionView>();
    session->id = 37;
    session->info = {"chat", "claude", "first", "", ""};
    session->info.goal = "keep going";
    auto publish = [&] {
        w.link.state.phase = sync::LinkPhase::Connected;
        w.link.state.sessions = sync::Sessions({std::make_shared<sync::SessionView>(*session)});
        w.link.state.sessions.setAIs({{"chat", {{"first", "First", false}}}});
        w.link.changed = true;
        w.host.pollBackground();
    };
    publish();
    const auto tab = w.model.tab(w.model.active()).id;
    CHECK(w.view.goal(tab) == "keep going");
    w.view.cancelGoal();
    CHECK(w.link.sent.back().kind == sync::ActionKind::Send && w.link.sent.back().text == "/goal clear");
    CHECK(w.link.sent.back().session == 37 && w.view.goal(tab) == "keep going");
    session->info.goal.clear(); publish();
    CHECK(w.view.goal(tab).empty());
    session->info.goal = "another goal"; publish();
    const auto count = w.link.sent.size();
    w.host.phase = sync::LinkPhase::Failed;
    w.view.cancelGoal();
    CHECK(w.link.sent.size() == count && w.view.goal(tab) == "another goal");
    CHECK(w.view.problem.find("Reconnect") != std::string::npos);
}

void explicitSignInKeepsTheDraft() {
    Window w("chat");
    auto session = std::make_shared<sync::SessionView>();
    session->id = 37;
    session->info = {"chat", "grok", "work", "", ""};
    w.link.state.phase = sync::LinkPhase::Connected;
    w.link.state.loopback = true;
    w.link.state.sessions = sync::Sessions({session});
    w.link.state.sessions.setAIs({{"chat", {{"work", "Work", true, "work@example.test"}, {"other", "Other", true, "other@example.test"}}}});
    w.link.changed = true;
    w.host.pollLink();
    w.link.sent.clear();
    const auto i = w.model.active();
    CHECK((w.view.signInAccount() == SignInAccount{"work", "Work", "work@example.test", "grok", "chat"}));
    w.view.submit(i, false);
    CHECK(w.model.tab(i).draft.empty());
    w.model.set_draft(i, "  keep this draft  ");
    w.view.submit(i, false);
    CHECK(w.model.tab(i).draft == "  keep this draft  ");
    CHECK(w.link.sent.size() == 1 && w.link.sent.front().kind == sync::ActionKind::SignInClaim &&
          w.link.sent.front().session == 37 && w.link.sent.front().account == "work" && !w.link.sent.front().request);
    w.link.state.sessions.setAIs({{"chat", {{"work", "Work", false}, {"other", "Other", true}}}});
    w.link.changed = true;
    w.host.pollLink();
    CHECK(w.view.signInAccount().name.empty() && !w.view.activateSignIn());
    w.view.submit(i, false);
    CHECK(w.link.sent.size() == 2 && w.link.sent.back().kind == sync::ActionKind::Send &&
          w.link.sent.back().text == "  keep this draft  " && w.model.tab(i).draft.empty());
}

void dismissedAIRemainsLocal() {
    Window w("");
    w.link.ais({"ada"});
    w.host.pollLink();
    const auto i = w.tabOf("ada");
    CHECK(w.model.set_draft(i, "keep my draft"));
    w.view.dismissAI(w.model.tab(i));
    CHECK(w.model.dismiss_tab(i));
    CHECK(!w.host.strip.hasAIs());
    CHECK(w.host.strip.kept().at("ada") == "keep my draft");
    w.link.ais({"bo", "ada"});
    w.host.pollLink();
    CHECK(w.tabOf("ada") == w.model.tab_count());
    CHECK(w.tabOf("bo") < w.model.tab_count());
}


// Locked (View::lockScreen), the host takes and drops every input but the lock screen's own: a typed key, text, a
// paste, a scroll and a drop never reach the board, a terminal or the prompt. The pointer and unmodified Return and
// Escape go on to the lock screen; events that are not input (a wake, a timer) pass. Unlocked, the same key goes on.
void lockedHostDropsInput() {
    Window w("");
    const auto make = [](PrAppEventKind kind, PrAppKey key = 0, PrAppModifierFlags modifiers = 0) {
        PrAppEvent e{};
        e.kind = kind;
        e.keyboard.key = key;
        e.modifiers = modifiers;
        return e;
    };
    w.view.lockScreen = View::LockScreen{"nexus is locked", ""};
    CHECK(w.host.event(make(PrAppEventKind_KeyDown, PrAppKey('a'))));
    CHECK(w.host.event(make(PrAppEventKind_Text)));
    CHECK(w.host.event(make(PrAppEventKind_Paste)));
    CHECK(w.host.event(make(PrAppEventKind_Scroll)));
    CHECK(w.host.event(make(PrAppEventKind_Drop)));
    CHECK(w.host.event(make(PrAppEventKind_CompositionUpdate)));
    CHECK(w.host.event(make(PrAppEventKind_Gesture)));
    CHECK(w.host.event(make(PrAppEventKind_TrackpadTouches)));
    CHECK(w.host.event(make(PrAppEventKind_DragEnter)));
    CHECK(w.host.event(make(PrAppEventKind_DragOver)));
    CHECK(w.host.event(make(PrAppEventKind_DragLeave)));
    CHECK(w.host.event(make(PrAppEventKind_DragPromise)));
    CHECK(w.host.event(make(PrAppEventKind_KeyDown, PrAppKey_Enter, PrAppModifierFlag_Shift)));
    CHECK(w.host.event(make(PrAppEventKind_KeyDown, PrAppKey('t'), style::kCommand)));
    CHECK(!w.host.event(make(PrAppEventKind_KeyDown, PrAppKey_Enter)));
    CHECK(!w.host.event(make(PrAppEventKind_KeyUp, PrAppKey_Escape)));
    CHECK(!w.host.event(make(PrAppEventKind_KeyDown, PrAppKey_Enter, PrAppModifierFlag_CapsLock)));
    CHECK(!w.host.event(make(PrAppEventKind_PointerDown)));
    CHECK(!w.host.event(make(PrAppEventKind_Wake)));
    CHECK(!w.host.event(make(PrAppEventKind_Timer)));
    w.view.lockScreen.reset();
    CHECK(!w.host.event(make(PrAppEventKind_KeyDown, PrAppKey('a'))));
}
// A link that lost actions before the server acknowledged them (LinkState::cut, the native window's link in WSL2 that
// ended): shown whatever the link's phase, never silent. A message among them goes back to its tab as a pending
// message; the problem line says how many were lost and that none was sent again.
void cutActionsAreShown() {
    Window w("");
    w.link.ais({"ada"});
    w.host.pollLink();
    const auto i = w.tabOf("ada");
    const auto id = w.model.tab(i).id;
    w.view.outgoing.push_back({id, 2, "hello across"});
    w.view.outgoing.push_back({id, 4, "still on its way"});
    LinkState s = w.link.state;
    s.phase = sync::LinkPhase::Failed;
    s.problem = "nexus-link-relay in WSL2 ended (exit 1)";
    s.cut = {2, 3};
    w.link.state = s;
    w.link.changed = true;
    w.host.pollLink();
    CHECK(w.model.tab(i).held == "hello across");
    CHECK(w.view.outgoing.size() == 1 && w.view.outgoing.front().action == 4);
    CHECK(w.view.problem.find("acknowledged 2 actions") != std::string::npos);
    CHECK(w.view.problem.find("not sent again") != std::string::npos);
    CHECK(w.view.problem.find("among them are back") != std::string::npos);
    // Each cut comes in one poll: a later state without one leaves the tab and the line as they are.
    s.cut.clear();
    s.phase = sync::LinkPhase::Connected;
    w.link.state = s;
    w.link.changed = true;
    w.host.pollLink();
    CHECK(w.model.tab(i).held == "hello across");
    CHECK(w.view.problem.find("acknowledged 2 actions") != std::string::npos);
    // One cut action, a message: the line says it is back.
    w.view.outgoing.push_back({id, 5, "again"});
    s.cut = {5};
    w.link.state = s;
    w.link.changed = true;
    w.host.pollLink();
    CHECK(w.model.tab(i).held == "again\n\nhello across");
    CHECK(w.view.problem.find("acknowledged 1 action from") != std::string::npos);
    CHECK(w.view.problem.find("The message is back in its tab") != std::string::npos);
}

} // namespace

// Attention (sync/attention.h): the window reports the session it views (its selected AI tab while the person can see
// it, else none) once per change, mends a server that forgot it once, posts a notification for a "needs you" mark the
// person is not looking at (and never for the first state's old marks or the session in view), withdraws it when the
// mark is read anywhere, and a click on it selects that AI's tab.
// A phone or a tablet sees its window only while the app is active and unlocked (touch_attention.h): in the background,
// inactive under a system sheet, or behind its own lock, a session that needs the person notifies, through the same
// FrameHost path attentionReportsViewsAndNotifies walks. Plant: attending in the background.
void touchAttendingIsActiveAndUnlocked() {
    CHECK(touchAttending(true, true));
    CHECK(!touchAttending(false, true));     // inactive or in the background
    CHECK(!touchAttending(true, false));     // its own lock screen is over it
    CHECK(!touchAttending(false, false));
}

void attentionReportsViewsAndNotifies() {
    Window w("ada");
    bool looking = false;
    std::vector<FrameHost::Notice> posted;
    std::vector<sync::SessionId> withdrawn;
    w.host.attending = [&] { return looking; };
    w.host.notify = [&](const FrameHost::Notice& n) { posted.push_back(n); };
    w.host.withdrawNotice = [&](sync::SessionId s) { withdrawn.push_back(s); };
    sync::AttentionMark adaMark, boMark;
    sync::SessionId believed = 0;
    auto publish = [&] {
        auto ada = std::make_shared<sync::SessionView>();
        ada->id = 11;
        ada->info.aiName = "ada";
        ada->attention = adaMark;
        auto bo = std::make_shared<sync::SessionView>();
        bo->id = 12;
        bo->info.aiName = "bo";
        bo->attention = boMark;
        w.link.state.phase = sync::LinkPhase::Connected;
        w.link.state.sessions = sync::Sessions({ada, bo});
        w.link.state.sessions.setAIs({{"ada"}, {"bo"}});
        w.link.state.sessions.setViewing(believed);
        w.link.state.sessions.setNextAction(w.link.sent.size() + 1);     // every action applied
        w.link.changed = true;
        w.host.pollBackground();
    };
    const auto views = [&] {
        std::vector<sync::SessionId> out;
        for (const auto& a : w.link.sent) if (a.kind == sync::ActionKind::View) out.push_back(a.session);
        return out;
    };
    boMark = {sync::AttentionLevel::NeedsYou, sync::AttentionReason::Question, 5, "Old question?"};
    publish();
    // Hidden: it views nothing, and says nothing; the first state's mark is from before and posts nothing.
    CHECK(views().empty() && posted.empty());
    CHECK(w.model.tab(w.model.active()).name == "ada");
    // Shown: it views ada's session, once.
    looking = true;
    w.host.stepAttention(1000);
    w.host.stepAttention(1001);
    CHECK((views() == std::vector<sync::SessionId>{11}));
    believed = 11;
    publish();
    CHECK(views().size() == 1);
    // bo asks something new: posted, in the policy's words, with bo's own question as its body.
    boMark = {sync::AttentionLevel::NeedsYou, sync::AttentionReason::Question, 6, "Which fix should I land?"};
    publish();
    CHECK(posted.size() == 1 && posted[0].session == 12 && posted[0].title == "Bo has a question" &&
          posted[0].body == "Which fix should I land?");
    CHECK(posted[0].sound && posted[0].whenActive);     // the shipped ui_flags: today's sound, shown while active
    // A mark on the session in view posts nothing (the server would not set one; a state in flight may).
    adaMark = {sync::AttentionLevel::NeedsYou, sync::AttentionReason::Finished, 7, ""};
    publish();
    CHECK(posted.size() == 1);
    adaMark = {};
    // Read on another window: bo's mark clears, and its notification is withdrawn.
    boMark = {};
    publish();
    CHECK((withdrawn == std::vector<sync::SessionId>{12}));
    // The server restarted: it believes nothing, having applied everything: mended once.
    believed = 0;
    publish();
    publish();
    CHECK((views() == std::vector<sync::SessionId>{11, 11}));
    believed = 11;
    publish();
    // A click on a notification of bo's: bo's tab, and the window views it.
    CHECK(w.host.showSession(12));
    CHECK(w.model.tab(w.model.active()).name == "bo");
    w.host.stepAttention(2000);
    CHECK(views().back() == 12);
    CHECK(!w.host.showSession(99));
    // Hidden again: it views nothing.
    looking = false;
    w.host.stepAttention(3000);
    CHECK(views().back() == 0);
}

// A notification of another of an AI's sessions (Command-N, AGENTS.md "Sessions") than the one its tab shows: the click
// makes the tab show that session (Mirror::show) and the window views it, so its mark clears; it never lands on the
// AI's other session, whose View would leave the mark standing. Plant: drop the Mirror::show pass in showSession.
void notificationClickShowsItsSession() {
    Window w("ada");
    w.host.attending = [] { return true; };
    std::vector<FrameHost::Notice> posted;
    w.host.notify = [&](const FrameHost::Notice& n) { posted.push_back(n); };
    sync::AttentionMark secondMark;
    sync::SessionId believed = 0;
    auto publish = [&] {
        auto first = std::make_shared<sync::SessionView>();
        first->id = 11;
        first->info.aiName = "ada";
        auto bo = std::make_shared<sync::SessionView>();
        bo->id = 12;
        bo->info.aiName = "bo";
        auto second = std::make_shared<sync::SessionView>();
        second->id = 13;
        second->info.aiName = "ada";
        second->attention = secondMark;
        w.link.state.phase = sync::LinkPhase::Connected;
        w.link.state.sessions = sync::Sessions({first, bo, second});
        w.link.state.sessions.setAIs({{"ada"}, {"bo"}});
        w.link.state.sessions.setViewing(believed);
        w.link.state.sessions.setNextAction(w.link.sent.size() + 1);
        w.link.changed = true;
        w.host.pollBackground();
    };
    const auto views = [&] {
        std::vector<sync::SessionId> out;
        for (const auto& a : w.link.sent) if (a.kind == sync::ActionKind::View) out.push_back(a.session);
        return out;
    };
    publish();
    w.host.stepAttention(1000);
    believed = 11;
    publish();
    const std::size_t ada = w.tabOf("ada");
    CHECK(w.host.mirror.session(w.model.tab(ada).id) == 11);
    // ada's second session asks something, and the person is on bo's tab.
    w.model.select_tab(w.tabOf("bo"));
    w.host.stepAttention(1500);
    believed = 12;
    secondMark = {sync::AttentionLevel::NeedsYou, sync::AttentionReason::Question, 4, "Which branch?"};
    publish();
    CHECK(posted.size() == 1 && posted[0].session == 13);
    // The click: ada's tab, showing the session that asked, and the window views that session.
    CHECK(w.host.showSession(13));
    CHECK(w.model.active() == ada);
    CHECK(w.host.mirror.session(w.model.tab(ada).id) == 13);
    w.host.stepAttention(2000);
    CHECK(views().back() == 13);
    // A session no tab of its AI can show is no click.
    CHECK(!w.host.showSession(99));
}

// The notification's sound and whether it shows while nexus is active are the profile's (ui_flags notification_sound,
// notification_when_active), carried with each post. Plant: drop either assignment in stepAttention.
void notificationFlagsAreCarried() {
    for (const bool on : {false, true}) {
        Window w("ada");
        w.view.windowApp.surface.flags.notification_sound = on;
        w.view.windowApp.surface.flags.notification_when_active = !on;
        std::vector<FrameHost::Notice> posted;
        w.host.attending = [] { return true; };
        w.host.notify = [&](const FrameHost::Notice& n) { posted.push_back(n); };
        sync::AttentionMark boMark{sync::AttentionLevel::NeedsYou, sync::AttentionReason::Question, 5, "Old?"};
        auto publish = [&] {
            auto ada = std::make_shared<sync::SessionView>();
            ada->id = 11;
            ada->info.aiName = "ada";
            auto bo = std::make_shared<sync::SessionView>();
            bo->id = 12;
            bo->info.aiName = "bo";
            bo->attention = boMark;
            w.link.state.phase = sync::LinkPhase::Connected;
            w.link.state.sessions = sync::Sessions({ada, bo});
            w.link.state.sessions.setAIs({{"ada"}, {"bo"}});
            w.link.state.sessions.setViewing(11);
            w.link.state.sessions.setNextAction(w.link.sent.size() + 1);
            w.link.changed = true;
            w.host.pollBackground();
        };
        publish();
        w.host.stepAttention(1000);
        boMark = {sync::AttentionLevel::NeedsYou, sync::AttentionReason::Question, 6, "New?"};
        publish();
        CHECK(posted.size() == 1);
        if (!posted.empty()) CHECK(posted[0].sound == on && posted[0].whenActive == !on);
    }
}

// One sound per person action, by which sound it is (Glenn, 2026-12-02: "I'm hearing sort of a double sound when i send
// a queued bubble"; "Both, as feedback"). A queued bubble the turn's end takes by itself makes the send blip once, when
// its prompt shows. One an empty Enter takes (view->takeQueue) sounded the nudge as the view planned it (test_input.cpp
// emptyEnterWhileWorkingTakesTheQueue), so its merged prompt makes no blip: one queued prompt, three merged into one
// bubble, and a server state that comes over several polls (the take applied before its entry lands) alike. Plant:
// drop the takes_ mark in FrameHost::pollLink, and the blip comes after the nudge.
struct SoundWindow {
    Window w{"ada"};
    std::vector<std::string> played;
    std::size_t persons = 0;
    std::vector<std::string> queue;
    sync::Activity activity = sync::Activity::Working;

    SoundWindow() {
        auto& sounds = w.view.windowApp.surface;
        sounds.sendChirp = Chirp{520, 690, 65, 0.045f};
        sounds.nudgeChirp = Chirp{660, 990, 220, 0.053f, false, 2};
        w.view.playChirp = [this](const Chirp& cue) {
            auto& s = w.view.windowApp.surface;
            played.push_back(&cue == &s.nudgeChirp ? "nudge" : &cue == &s.sendChirp ? "send" : "other");
        };
        publish(1);
        CHECK(w.model.tab_count() != 0 && w.model.tab(w.model.active()).name == "ada");
        played.clear();
    }

    // The server's state as the link hands it to the window: ada's session, `persons` sent entries, the queue.
    void publish(std::uint64_t next) {
        auto session = std::make_shared<sync::SessionView>();
        session->id = 7;
        session->info.aiName = "ada";
        session->activity = activity;
        for (std::size_t i = 0; i < persons; ++i)
            session->entries.push_back(std::make_shared<const sync::SessionEntry>(
                sync::SessionEntry{EntryKind::Person, "p" + std::to_string(i)}));
        session->queue = queue;
        w.link.state.phase = sync::LinkPhase::Connected;
        w.link.state.sessions = sync::Sessions({session});
        w.link.state.sessions.setAIs({sync::ServerAI{"ada"}});
        w.link.state.sessions.setNextAction(next);
        w.link.changed = true;
        w.host.pollLink();
    }
    std::uint64_t applied() const { return w.link.sent.size() + 1; }
};

void queuedBubbleSentByTheEmptyEnterSoundsOneSend() {
    for (const std::size_t queued : {std::size_t{1}, std::size_t{3}}) {
        // In one state: the take applied, the queue gone and the merged prompt shown together (a driver that steers).
        SoundWindow s;
        s.persons = 1;
        s.publish(s.applied());
        s.played.clear();
        s.queue.assign(queued, "q");
        s.publish(s.applied());
        CHECK(s.played.empty());                    // queueing is no send
        s.w.view.takeQueue();
        CHECK(!s.w.link.sent.empty() && s.w.link.sent.back().kind == sync::ActionKind::TakeQueue &&
              s.w.link.sent.back().session == 7);
        s.queue.clear();
        s.persons = 2;                              // the queued prompts, merged: one bubble
        s.publish(s.applied());
        std::printf("take of %zu queued, one state: played %zu:", queued, s.played.size());
        for (const auto& p : s.played) std::printf(" %s", p.c_str());
        std::printf("\n");
        CHECK(s.played.empty());                    // the take's one sound was the nudge

        // Over several polls: the take applied first (a driver that does not steer stops the turn, and the prompt
        // goes at its end), then the queue leaves, then the merged prompt lands.
        SoundWindow t;
        t.queue.assign(queued, "q");
        t.publish(t.applied());
        t.w.view.takeQueue();
        const std::uint64_t take = t.w.link.sent.size();
        t.publish(take);                            // not applied yet
        t.publish(take + 1);                        // applied: the turn stopping
        t.queue.clear();
        t.publish(take + 1);
        t.persons = 1;
        t.publish(take + 1);
        t.publish(take + 1);                        // the same state again
        std::printf("take of %zu queued, several polls: played %zu:", queued, t.played.size());
        for (const auto& p : t.played) std::printf(" %s", p.c_str());
        std::printf("\n");
        CHECK(t.played.empty());
        // The next prompt the person sends blipped on the press (view.cpp, before submit; Glenn, 2026-12-02: "every
        // effect and sound should be triggered *immediately*"): its entry showing from the server is silent.
        t.w.model.set_draft(t.w.model.active(), "next");
        t.w.view.submit(t.w.model.active(), false);
        t.persons = 2;
        t.publish(t.applied());
        CHECK(t.played.empty());
    }
}

void queuedBubbleSentAtTheTurnsEndSoundsOneSend() {
    // No Enter: the turn ends and the server takes the queued prompt itself, in one state.
    SoundWindow s;
    s.queue = {"q1"};
    s.publish(s.applied());
    s.queue.clear();
    s.persons = 1;
    s.publish(s.applied());
    CHECK((s.played == std::vector<std::string>{"send"}));
    // and the next queued prompt at the next turn's end, over several polls (the queue first, then the entry).
    s.played.clear();
    s.queue = {"q2"};
    s.publish(s.applied());
    s.queue.clear();
    s.publish(s.applied());
    s.persons = 2;
    s.publish(s.applied());
    s.publish(s.applied());
    CHECK((s.played == std::vector<std::string>{"send"}));
    // An empty Enter's take sent just before the turn's end took the queue itself: the prompt that shows is the take's
    // (its nudge sounded), and the person's next prompt blips as ever.
    s.played.clear();
    s.queue = {"q3"};
    s.publish(s.applied());
    s.w.view.takeQueue();
    const std::uint64_t take = s.w.link.sent.size();
    s.queue.clear();
    s.persons = 3;
    s.publish(take);                                // the turn's end took it before the take arrived
    s.publish(take + 1);                            // the take, applied, found nothing
    s.persons = 4;
    s.publish(take + 1);                            // the next prompt to show blips as ever
    CHECK((s.played == std::vector<std::string>{"send"}));
}

// The person's stop drops the queue (Glenn, 2026-12-10, ~05:05 ET: "stop clears queued prompts"; "its a blank slate.
// tabula rasa."): the window sends Command-Escape's stop as ever, and the server's state that follows has no queue. The
// queued bubbles go in that one state and stay gone through every frame after it (no flicker back), nothing of them
// reaches the transcript, and no sound plays: there is no cue for prompts a stop drops, and none is added.
void stopEmptiesTheQueuedBubblesAtOnce() {
    SoundWindow s;
    s.persons = 1;
    s.queue = {"q1", "q2"};
    s.publish(s.applied());
    const auto tab = [&]() -> const Tab& { return s.w.model.tab(s.w.model.active()); };
    CHECK(tab().queue.size() == 2);
    const std::size_t entries = tab().transcript.size();
    s.played.clear();
    s.w.view.stop();
    CHECK(!s.w.link.sent.empty() && s.w.link.sent.back().kind == sync::ActionKind::Stop &&
          s.w.link.sent.back().session == 7 && s.w.link.sent.back().text.empty());
    // Before the server answers, the window changes nothing (a stop is the server's to decide).
    CHECK(tab().queue.size() == 2);
    // The server's answer, the blank slate: the queue gone, the turn stopped. Then later frames of the same state.
    s.queue.clear();
    s.activity = sync::Activity::Idle;
    for (int frame = 0; frame < 4; ++frame) {
        s.publish(s.applied());
        CHECK(tab().queue.empty());
        CHECK(tab().transcript.size() == entries);
        for (const Entry& e : tab().transcript) CHECK(e.text != "q1" && e.text != "q2");
    }
    CHECK(s.played.empty());
}

// GuardSpec in WindowLogin.tla. Drop !accountSelections_.contains(id) in settleLogin and the
// enrollment of b sends a second switch before the direct switch to c is answered.
void directSwitchDuringLogin() {
    Window w("chat");
    const auto publish = [&](bool needs, bool offered, std::uint64_t next) {
        auto chat = std::make_shared<sync::SessionView>();
        chat->id = 37;
        chat->info = {"chat", "claude", "a", "", ""};
        w.link.state.phase = sync::LinkPhase::Connected;
        w.link.state.sessions = sync::Sessions({chat});
        w.link.state.sessions.setAIs({{"chat", {{"a", "", false}, {"b", "", needs}, {"c", "", false}}}});
        if (offered)
            w.link.state.sessions.setOffers({sync::SignInOffer{.id = 1, .account = "b", .provider = "claude",
                                                                .opener = w.host.signIn.opener.token()}});
        w.link.state.sessions.setNextAction(next);
        w.link.changed = true;
        w.host.pollLink();
    };
    publish(true, false, 1);
    w.view.selectAccount("b");
    CHECK(!w.link.sent.empty() && w.link.sent.back().kind == sync::ActionKind::SignInClaim);
    const auto next = w.link.sent.size() + 1;
    publish(true, true, next);
    w.view.accountAction("select:c");
    CHECK(w.link.sent.size() == next && w.link.sent.back().kind == sync::ActionKind::SetAccount &&
          w.link.sent.back().text == "c" && w.link.sent.back().account.empty());
    CHECK(w.host.loginTrace(37).account == "b" && w.host.loginTrace(37).selection == next);
    publish(false, false, next);
    CHECK(w.host.loginTrace(37).account.empty() && w.host.loginTrace(37).selection == next);
    CHECK(w.link.sent.size() == next);
}

// The account caption follows the press, not the server (Glenn, 2026-12-02: every visual change driven by input happens
// on the input event): a switch, by the account menu or by /account <account>, shows the new account at once, in the
// caption and as the /account card's current row; the server's refusal puts the old one back the moment it answers, and
// its acceptance keeps the new one. Plant: read session->info.account in accountCaption (not shownAccount); the caption
// waits for the server and the first check after the switch fails.
void accountSwitchShowsOnThePress() {
    Window w("chat");
    auto chat = std::make_shared<sync::SessionView>();
    chat->id = 41;
    chat->info = {"chat", "claude", "first", "", ""};
    auto publish = [&](const std::string& account) {
        auto current = std::make_shared<sync::SessionView>(*chat);
        current->info.account = account;
        w.link.state.phase = sync::LinkPhase::Connected;
        w.link.state.sessions = sync::Sessions({current});
        w.link.state.sessions.setAIs({{"chat", {{"first", "First", false}, {"second", "Second", false}}}});
        w.link.state.sessions.setNextAction(w.link.sent.size() + 1);
        w.link.changed = true;
        w.host.pollLink();
    };
    const auto currentRow = [&] {
        for (const auto& row : w.view.accountLoginRows()) if (row.current) return row.account;
        return std::string();
    };
    publish("first");
    CHECK(w.view.accountCaption() == "Account · First");
    w.view.switchAccount("second");
    CHECK(w.link.sent.back().kind == sync::ActionKind::SetAccount && w.link.sent.back().text == "second");
    CHECK(w.view.accountCaption() == "Account · Second");       // on the press, before any state
    CHECK(currentRow() == "second");
    publish("first");                                           // the server answered and refused: back
    CHECK(w.view.accountCaption() == "Account · First" && currentRow() == "first");
    w.view.selectAccount("second");                             // /account second: signed in, so a switch at once
    CHECK(w.link.sent.back().kind == sync::ActionKind::SetAccount);
    CHECK(w.view.accountCaption() == "Account · Second");
    publish("second");                                          // applied: it stays
    CHECK(w.view.accountCaption() == "Account · Second" && currentRow() == "second");
    // Both direct selection paths supersede the old watch before the next server snapshot.
    CHECK(w.host.loginTrace(41).picked == "second");
    w.view.accountAction("select:first");
    CHECK(w.host.loginTrace(41).picked.empty() && w.link.sent.back().text == "first");
    publish("first");
    w.view.selectAccount("second");
    publish("second");
    CHECK(w.host.loginTrace(41).picked == "second");
    w.view.windowApp.centeredAccounts = false;
    w.view.windowApp.signInOnSelect = false;
    w.view.pickerCommand("open");
    w.view.chooseAccount("first");
    CHECK(w.host.loginTrace(41).picked.empty() && w.link.sent.back().text == "first");
    publish("second");    // refused
    // A relative command names no account ahead of the server: the caption keeps the server's until it answers.
    w.view.accountCommand("next");
    CHECK(w.view.accountCaption() == "Account · Second");
}

// The model and effort the window shows follow the press of /model and /effort (sessionCapabilities: the ui's "model"
// and "effort" the picker and the policy read), when the session's catalog lists the choice; the server's refusal puts
// its own back the moment it answers. A name the catalog does not list (a family the server resolves, a typo) waits
// for the server. Plant: drop the settingSelections_ override in sessionCapabilities; the model waits for the server.
void modelShowsOnThePress() {
    Window w("chat");
    w.view.windowApp.surface.promptCommand = true;  // the policy marks /model and /effort as the window's commands
    auto chat = std::make_shared<sync::SessionView>();
    chat->id = 43;
    chat->info = {"chat", "claude", "first", "opus", "high"};
    chat->info.catalog = R"({"models":{"opus":["low","high"],"sonnet":["medium","high"]},"order":["opus","sonnet"]})";
    auto publish = [&](const std::string& model, const std::string& effort) {
        auto current = std::make_shared<sync::SessionView>(*chat);
        current->info.model = model;
        current->info.effort = effort;
        w.link.state.phase = sync::LinkPhase::Connected;
        w.link.state.sessions = sync::Sessions({current});
        w.link.state.sessions.setAIs({{"chat", {{"first", "First", false}}}});
        w.link.state.sessions.setNextAction(w.link.sent.size() + 1);
        w.link.changed = true;
        w.host.pollLink();
    };
    const auto shown = [&] {
        std::string model, effort, catalog;
        w.view.sessionCapabilities(model, effort, catalog);
        return model + " " + effort;
    };
    const auto send = [&](const std::string& text) {
        w.model.set_draft(w.model.active(), text);
        w.view.submit(w.model.active(), false);
    };
    publish("opus", "high");
    CHECK(shown() == "opus high");
    send("/model sonnet");
    CHECK(w.link.sent.back().kind == sync::ActionKind::Send && w.link.sent.back().text == "/model sonnet");
    CHECK(shown() == "sonnet high");                            // on the press
    publish("opus", "high");                                    // refused: back
    CHECK(shown() == "opus high");
    send("/model sonnet medium");
    CHECK(shown() == "sonnet medium");
    publish("sonnet", "medium");                                // applied: it stays
    CHECK(shown() == "sonnet medium");
    send("/effort high");
    CHECK(shown() == "sonnet high");
    publish("sonnet", "high");
    send("/effort max");                                        // not listed for sonnet: the server answers it
    CHECK(shown() == "sonnet high");
    send("/model son");                                         // a family the server may resolve: waits for it
    CHECK(shown() == "sonnet high");
    // The pure rule (setting_shown.h): only what the catalog lists, effort checked against the model shown.
    CHECK(!settingShown(chat->info.catalog, "opus", "/model"));
    CHECK(!settingShown(chat->info.catalog, "opus", "/model opus high extra"));
    CHECK(!settingShown("", "opus", "/model opus"));
    CHECK(!settingShown(chat->info.catalog, "opus", "/model opus medium"));
    CHECK(settingShown(chat->info.catalog, "opus", "/effort low")->effort == "low");
    CHECK(!settingShown(chat->info.catalog, "sonnet", "/effort low"));
}

// The sign-in card's Enter sends the claim on the press and shows no "Signing in to …" caption (the window's own
// confirmations, 2026-12-04; Glenn, 2026-12-01: "Stop showing me status text in the popup"). Plant: write the progress
// notice in activateSignIn again; the first check after the press fails.
void signInShowsOnThePress() {
    Window w("chat");
    auto chat = std::make_shared<sync::SessionView>();
    chat->id = 45;
    chat->info = {"chat", "codex", "personal", "", ""};
    w.link.state.phase = sync::LinkPhase::Connected;
    w.link.state.loopback = true;    // the window is on the server's machine: it can open the sign-in page
    w.link.state.sessions = sync::Sessions({chat});
    w.link.state.sessions.setAIs({{"chat", {{"personal", "Personal", true}}}});
    w.link.state.sessions.setNextAction(1);
    w.link.changed = true;
    w.host.pollLink();
    const auto owner = w.model.tab(w.model.active()).id;
    CHECK(w.view.signInFeedback(owner).empty());
    w.link.sent.clear();
    CHECK(w.view.activateSignIn());
    CHECK(w.link.sent.size() == 1 && w.link.sent.back().kind == sync::ActionKind::SignInClaim);
    CHECK(w.view.signInFeedback(owner).empty());   // no "Signing in to …" caption (2026-12-04)
    PrAppEvent e{};
    e.kind = PrAppEventKind_KeyDown;
    e.keyboard.key = PrAppKey('H');
    w.host.event(e);
    CHECK(w.view.signInFeedback(owner).empty());                // never sticks
}

// A quiet link draws no "No contact with <host>" caption: the Disconnected card says it a second later, and one
// line saying it twice is chatter (2026-12-04). A failed link still says why, and a link coming up says so.
void aQuietLinkDrawsNoCaption() {
    Window w("Ada");
    w.link.state.phase = sync::LinkPhase::Connected;
    w.link.state.heardMsAgo = 12500;
    w.link.changed = true;
    w.host.pollLink();
    CHECK(w.view.status.empty());
    w.link.state.phase = sync::LinkPhase::Failed;
    w.link.state.problem = "ssh failed";
    w.link.changed = true;
    w.host.pollLink();
    CHECK(w.view.status == "studio: ssh failed");
    w.link.state.phase = sync::LinkPhase::Connecting;
    w.link.state.problem.clear();
    w.link.changed = true;
    w.host.pollLink();
    CHECK(w.view.status == "Connecting to studio");
}

// Sending a prompt on an out-of-credits session turns the cursor blue and hides the "Out of credits" bubble on the
// press itself, ahead of the server's round trip; if the turn ends still out of credits, the bubble returns at once.
void outOfCreditsClearsAndTurnsBlueOnThePress() {
    Window w("chat");
    auto chat = std::make_shared<sync::SessionView>();
    chat->id = 41;
    chat->info = {"chat", "antigravity", "first", "", ""};
    const auto publish = [&](sync::Activity activity, sync::Credits credits) {
        auto current = std::make_shared<sync::SessionView>(*chat);
        current->activity = activity;
        current->credits = std::move(credits);
        w.link.state.phase = sync::LinkPhase::Connected;
        w.link.state.sessions = sync::Sessions({current});
        w.link.state.sessions.setAIs({{"chat", {{"first", "First", false}}}});
        w.link.state.sessions.setNextAction(w.link.sent.size() + 1);
        w.link.changed = true;
        w.host.pollLink();
    };
    const sync::Credits out{true, 1796090400, "person@example.test"};
    publish(sync::Activity::Idle, out);
    const std::size_t idx = w.tabOf("chat");
    const std::size_t tabId = w.model.tab(idx).id;
    // The grey pip under the bubble (Glenn, 2026-12-10, re-5627d95c: "I always want to see the grey pip, even if out
    // of credits.").
    CHECK(w.view.cursor(tabId) == CursorState::Idle);
    CHECK((w.view.outOfCredits(tabId) == std::optional<CreditsShown>{CreditsShown{1796090400, "person@example.test"}}));
    // Frame 1 on the press, before pollLink hears the server: blue working cursor, no "Out of credits" bubble.
    w.model.set_draft(idx, "HI!");
    w.view.submit(idx, false);
    CHECK(w.link.sent.back().kind == sync::ActionKind::Send && w.link.sent.back().text == "HI!");
    CHECK(w.view.cursor(tabId) == CursorState::Busy && cursorLook(w.view.cursor(tabId)) == CursorLook::Pulse);
    CHECK(!w.view.outOfCredits(tabId).has_value());
    // While the server runs the turn (cold trajectory load + tools): stays blue with no bubble.
    publish(sync::Activity::Busy, {});
    CHECK(w.view.cursor(tabId) == CursorState::Busy && !w.view.outOfCredits(tabId).has_value());
    publish(sync::Activity::Working, {});
    CHECK(w.view.cursor(tabId) == CursorState::Working && !w.view.outOfCredits(tabId).has_value());
    // Still out of credits: the turn ends at the limit, and the bubble returns immediately.
    publish(sync::Activity::Idle, out);
    CHECK(w.view.cursor(tabId) == CursorState::Idle);
    CHECK((w.view.outOfCredits(tabId) == std::optional<CreditsShown>{CreditsShown{1796090400, "person@example.test"}}));
    // Try again -> answered: stays cleared and settles to Idle (grey).
    w.model.set_draft(idx, "HI again!");
    w.view.submit(idx, false);
    CHECK(w.view.cursor(tabId) == CursorState::Busy && !w.view.outOfCredits(tabId).has_value());
    publish(sync::Activity::Idle, {});
    CHECK(w.view.cursor(tabId) == CursorState::Idle && cursorLook(w.view.cursor(tabId)) == CursorLook::Grey);
    CHECK(!w.view.outOfCredits(tabId).has_value());
}

int main() {
    signInSentencesAreThePolicys();
    signInOwnerSentencesFollowTheProfile();
    directSwitchDuringLogin();
    accountSwitchShowsOnThePress();
    modelShowsOnThePress();
    signInShowsOnThePress();
    aQuietLinkDrawsNoCaption();
    queuedBubbleSentByTheEmptyEnterSoundsOneSend();
    queuedBubbleSentAtTheTurnsEndSoundsOneSend();
    stopEmptiesTheQueuedBubblesAtOnce();
    attentionReportsViewsAndNotifies();
    touchAttendingIsActiveAndUnlocked();
    notificationFlagsAreCarried();
    notificationClickShowsItsSession();
    dismissedAIRemainsLocal();
    lockedHostDropsInput();
    cutActionsAreShown();
    accountCommandsUseTheActiveConversation();
    automaticAccountIsASelectionMode();
    accountPickerRechecksTheServerRoster();
    goalCancellationWaitsForServer();
    explicitSignInKeepsTheDraft();
    remoteSlotEnrollment(false);
    remoteSlotEnrollment(true);
    remoteSignInCardClaimsTheSelectedAccount();
    signInFeedbackStaysInItsSession();
    signInNoticeEndsOnTheNextKey();
    signInAsAnotherAccountSaysNothing();
    claudeSignInAsksForTheAccount();
    signInProgressEndsWithItsFlow();
    pickingAnotherAccountReplacesThePendingSignIn();
    signInCardHighlightsTheAccountBeingSignedIn();
    signInCardSwitchesToASignedInAccount();
    aFreshPrimaryConversationHasItsSignInCard();
    reopenedSignInEndsWithItsFlow();
    cutSwitchIsNotWaitedFor();
    enterDuringAccountSwitchWaitsForServerState();
    logoutUsesTheConfirmedAccountAndReturnsToSignIn();
    savedStateShowsTheSelectedEmailWithoutStartingSignIn();
    extensionTargetsItsConfiguredConversation();
    dashboardsAreTheServersList();
    dashboardProfilesSurviveRenames();
    aDashboardTheWindowCannotShowHasNoTab();
    theFirstStateWithNoDashboardsLeavesNoTab();
    removedTabIsNoChoice();
    savedTabArrivingIsNoChoice();
    outOfCreditsClearsAndTurnsBlueOnThePress();
    waitOutlastsOtherAIs();
    loggableEscapesAndCuts();
    if (failures != 0) {
        std::fprintf(stderr, "frame_host_unit: %d failed\n", failures);
        return 1;
    }
    std::printf("frame_host_unit: ok\n");
    return 0;
}
