// The shipped client prompt policy (policy/rules/client/window.star, run with no applied bundle) never sends a command
// the window answers (_COMMANDS, "window") to the AI as a prompt (2026-12-01: a typed "/switch <email>" was sent to
// the AI), and never answers one with noise (Glenn, 2026-12-01, of a generic line saying /login was a command and was
// not sent: "Please do not show me noise like this"). Words after a window
// command do the obvious thing (/help anything opens help, /stop anything stops, /quiet on mutes) or get one short line
// saying what is wrong with them; the server's /usage and /info answer with words after them. A server command still
// goes up as the person's text, and a line that is no Nexus command goes as a prompt. Pure logic: no files, no clock,
// no network.
//
// Plants: put back the generic was-not-sent line in prompt_key (the sweep and the
// trailing-word cases go red); delete the window-command answer in prompt_key (the /account and /logout cases send);
// put back /usage's "Use /usage on its own." (the server case goes red).
#include "policy/application.h"
#include "policy/host.h"

#include <cstdio>
#include <regex>
#include <string>
#include <vector>

namespace {
int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

nexus::policy::MessagePlan plan(nexus::policy::Host& host, const char* key, const std::string& text, bool client = true) {
    const std::string ai = "rowan", model = "m";
    const nexus::policy::MessageState state{text, ai, model, 0, false};
    nexus::policy::MessagePlan out;
    std::string why;
    const bool ok = nexus::policy::messagePlan(host, {}, client, key, state, out, why);
    if (!ok) std::fprintf(stderr, "messagePlan(%s): %s\n", text.c_str(), why.c_str());
    CHECK(ok);
    return out;
}

bool sent(const nexus::policy::MessagePlan& p) {
    using nexus::policy::Delivery;
    return p.delivery == Delivery::Send || p.delivery == Delivery::Queue || p.delivery == Delivery::Hold ||
           p.delivery == Delivery::Release;
}

// The noise Glenn asked to be rid of, in any wording it had.
bool noisy(const std::string& line) {
    return line.find("not sent to the AI") != std::string::npos || line.find("is a nexus command") != std::string::npos;
}

bool quiet(const nexus::policy::MessagePlan& p) {
    for (const auto& line : p.notices)
        if (noisy(line)) return false;
    return !p.text || !noisy(*p.text);
}

// Every command the help sheet lists (window.star _COMMANDS: each has a row, explained or not), from app.help.
std::vector<std::string> commands(nexus::policy::Host& host) {
    std::string why;
    const auto sheet = host.decide({}, "app.help", "{}", why);
    CHECK(why.empty());
    std::vector<std::string> out;
    for (std::size_t at = sheet.find("\"id\""); at != std::string::npos; at = sheet.find("\"id\"", at + 4)) {
        const auto open = sheet.find('"', sheet.find(':', at) + 1);
        const auto close = sheet.find('"', open + 1);
        if (open == std::string::npos || close == std::string::npos) break;
        const auto id = sheet.substr(open + 1, close - open - 1);
        if (id.starts_with("/") && id.find(' ') == std::string::npos) {
            bool seen = false;
            for (const auto& c : out) seen |= c == id;
            if (!seen) out.push_back(id);
        }
    }
    return out;
}
} // namespace

int main() {
    using nexus::policy::Delivery;
    nexus::policy::Host host("client");
    const std::vector<std::string> window{"/help", "/account", "/logout", "/quiet",
                                          "/loud", "/secrets", "/stop", "/new", "/terminal", "/close",
                                          "/restart", "/quit", "/merge"};
    for (const char* key : {"Enter", "Command+Enter"}) {
        // The account commands reach prompt_key only when their keys are not bound (a picker is open): never a
        // prompt, one short line, no noise.
        for (const char* text : {"/account a@example.test", "/account", "/account a b"}) {
            const auto p = plan(host, key, text);
            CHECK(!sent(p) && p.delivery == Delivery::None && !p.text);
            CHECK(p.notices.size() == 1 && quiet(p));
        }
        // Every window command with a trailing word: the obvious thing, or one short line; never sent, never noise.
        for (const auto& name : window) {
            const auto p = plan(host, key, name + " extra");
            CHECK(!sent(p) && quiet(p));
            if (name == "/help") CHECK(p.delivery == Delivery::Help);
            else if (name == "/stop") CHECK(p.delivery == Delivery::Stop);
            else if (name == "/new") CHECK(p.delivery == Delivery::NewSession && p.text && *p.text == "extra");
            else CHECK(p.delivery == Delivery::None && p.notices.size() == 1 && p.notices.front().size() < 120 &&
                       p.notices.front().find(name) != std::string::npos);  // one short line naming the command
        }
    }
    // /switch is gone (Glenn, 2026-12-02: "Standardize on /select <account>", "remove switch", "Use /select <email>"),
    // and /login with it ("Maybe there is no need to have two separate commands. They both need to the same thing
    // exactly"), and /select is /account (2026-12-04: change "/switch" to "/account", "which is a much better name"):
    // typed, none is ever sent, and one line says what to type instead. Plant: take "/select" out of _REMOVED_COMMANDS.
    for (const char* text : {"/select", "/select glenn@example.test", "/switch", "/switch glenn@example.test", "/login",
                             "/login glenn@example.test"}) {
        const auto p = plan(host, "Enter", text);
        CHECK(!sent(p) && p.notices.size() == 1 && p.notices.front() == "Use /account <email>.");
    }
    // /quiet on mutes, /quiet off and /loud unmute.
    CHECK(plan(host, "Enter", "/quiet on").delivery == Delivery::Quiet);
    CHECK(plan(host, "Enter", "/quiet off").delivery == Delivery::Loud);
    // The ones prompt_key itself runs still run.
    CHECK(plan(host, "Enter", "/stop").delivery == Delivery::Stop);
    CHECK(plan(host, "Enter", "/quit").delivery == Delivery::Quit);
    CHECK(plan(host, "Enter", "/help").delivery == Delivery::Help);
    // /restart restarts the tab's AI's driver (the window sends it to the server, which decides), /restart window the
    // window; any other word after it is one line naming both, and nothing is sent or restarted. Plant: map "/restart"
    // back to {"op": "restart"}.
    for (const char* key : {"Enter", "Command+Enter"}) {
        CHECK(plan(host, key, "/restart").delivery == Delivery::RestartAI);
        CHECK(plan(host, key, "  /restart  ").delivery == Delivery::RestartAI);
        CHECK(plan(host, key, "/restart window").delivery == Delivery::Restart);
        const auto other = plan(host, key, "/restart now");
        CHECK(!sent(other) && other.delivery == Delivery::None && other.notices.size() == 1 &&
              other.notices.front().find("/restart window") != std::string::npos);
    }
    CHECK(plan(host, "Enter", "/load").delivery == Delivery::Load);
    // /new is Command-N typed, its words the new session's name; /terminal is Command-T typed; /close closes at once
    // (Glenn, 2026-12-08). None is sent, and /new alone names nothing. Plant: drop their rows from prompt_key.
    for (const char* key : {"Enter", "Command+Enter"}) {
        const auto made = plan(host, key, "/new");
        CHECK(made.delivery == Delivery::NewSession && !made.text && made.notices.empty());
        const auto named = plan(host, key, "  /new   the  big refactor ");
        CHECK(named.delivery == Delivery::NewSession && named.text && *named.text == "the big refactor");
        const auto terminal = plan(host, key, "/terminal");
        CHECK(terminal.delivery == Delivery::OpenTerminal && !terminal.text && terminal.notices.empty());
        CHECK(plan(host, key, "/close").delivery == Delivery::Close);
    }
    CHECK(sent(plan(host, "Enter", "/newer things")) && sent(plan(host, "Enter", "/terminals")));
    // No key opens help; /help does (Glenn, 2026-12-05: "I don't believe the help hotkey works. or at least, I can't get
    // it to work. I don't think we need a hotkey for help anyway so please remove it."). On every tab, signed in or
    // not, the window event binds no shortcut to the help command, Command-? (either spelling) is bound to nothing, and
    // the sheet has no help row. Plant: bind help_keys again in window.star's window event.
    for (const char* tab : {"ai", "dashboard", "terminal"}) {
        for (const char* signIn : {"false", "true"}) {
            std::string why;
            const auto window = host.decide({}, "app.window",
                std::string(R"({"tab":")") + tab + R"(","type":"","prompt_open":true,"has_status":false,"active_tab":0,)"
                    R"("account_picker_open":false,"needs_sign_in":)" + signIn + R"(,"tab_count":2,"group":"","ui":{},)"
                    R"("sign_in_account":null})",
                why);
            if (!why.empty()) std::fprintf(stderr, "app.window (%s): %s\n", tab, why.c_str());
            CHECK(why.empty() && window.find("\"shortcuts\"") != std::string::npos);
            const bool help = std::regex_search(window, std::regex(R"re(\[\s*"[^"]*"\s*,\s*"help"\s*\])re"));
            const bool chord = std::regex_search(window, std::regex(R"re("Command\+Shift\+[?/]")re"));
            if (help || chord) std::fprintf(stderr, "a key opens help on the %s tab (sign-in %s)\n", tab, signIn);
            CHECK(!help && !chord);
        }
    }
    // Command-Left/Right wrap round the tab row (Glenn, 2026-12-09: "can you please make it so that the tab menu
    // left/right wraps around selection", "in all cases, including with menu open"): on the first of three tabs
    // Command-Left binds the last, on the last Command-Right the first, and between the ends each binds its neighbour.
    // The open session menu passes the same select_tab binding (view.cpp routeSessionMenu), so this is every case's
    // target. Plant: ship tab_navigation_wrap false again (the ends bind themselves).
    for (const int active : {0, 1, 2}) {
        std::string why;
        const auto window = host.decide({}, "app.window",
            R"({"tab":"ai","type":"","prompt_open":true,"has_status":false,"active_tab":)" + std::to_string(active) +
                R"(,"account_picker_open":false,"needs_sign_in":false,"tab_count":3,"group":"","ui":{},)"
                R"("sign_in_account":null})",
            why);
        CHECK(why.empty());
        const auto bound = [&](const char* chord, int to) {
            return std::regex_search(window, std::regex(std::string(R"re(\[\s*")re") + chord +
                R"re("\s*,\s*"select_tab"\s*,\s*)re" + std::to_string(to) + R"re(\s*\])re"));
        };
        const int left = (active + 2) % 3, right = (active + 1) % 3;
        if (!bound("Command\\+ArrowLeft", left) || !bound("Command\\+ArrowRight", right))
            std::fprintf(stderr, "tab %d: Command-Left/Right do not bind %d and %d\n", active, left, right);
        CHECK(bound("Command\\+ArrowLeft", left) && bound("Command\\+ArrowRight", right));
    }
    {
        std::string why;
        const auto sheet = host.decide({}, "app.help", "{}", why);
        CHECK(why.empty() && sheet.find("\"id\": \"help\"") == std::string::npos &&
              sheet.find("\"id\":\"help\"") == std::string::npos);
    }
    // A server command goes up as the person's text: the server answers it and hands it to no driver.
    CHECK(sent(plan(host, "Enter", "/info")));
    CHECK(sent(plan(host, "Enter", "/model sonnet")));
    // A line that is no Nexus command is a prompt, as before.
    CHECK(sent(plan(host, "Enter", "/review this")));
    CHECK(sent(plan(host, "Enter", "hello /switch")));
    CHECK(sent(plan(host, "Enter", "Hello")));

    // The sweep: every command the help sheet lists, alone and with one or two words after it, on every key the
    // prompt sends: the client policy never says the noise, and a window command is never sent.
    // The exact sets, so a change to either is deliberate: what the sheet lists, in its order, and what is accepted
    // but unlisted (/secrets still works; configuring is done by talking with your AI; /restart,
    // /close and /quit still work, and are left off: Glenn, 2026-12-02, "like closing session, quit window -- these are
    // just ESC").
    auto all = commands(host);
    // /load sits in Conversation after Command-L's row (Glenn, 2026-12-05: "cmd-L and /load are the same!").
    // /help is listed first, in Essentials, since the help key went (2026-12-05).
    // /new and /terminal sit in Tabs, each after its key's row (Glenn, 2026-12-08).
    // /restart sits in Conversation after /stop (2026-12-11); /restart window is the window's, unlisted.
    const std::vector<std::string> listed{"/help", "/update", "/quiet", "/loud", "/new", "/terminal", "/load", "/clear", "/compact", "/merge", "/goal", "/name", "/stop", "/restart", "/account",
                                          "/model", "/effort", "/logout", "/usage", "/agents", "/info"};   // Sound: column one
    CHECK(all == listed);
    if (all != listed)
        for (const auto& c : all) std::fprintf(stderr, "listed: %s\n", c.c_str());
    for (const char* unlisted : {"/secrets", "/close", "/quit"}) all.push_back(unlisted);
    // /select, /switch and /login are gone: none is listed nor run, and each answers with the one form to use.
    for (const auto& c : all) CHECK(c != "/switch" && c != "/select" && c != "/login");
    for (const auto& name : window) {
        bool inSheet = false;   // not `listed`, the vector above (MSVC C4456)
        for (const auto& c : all) inSheet |= c == name;
        CHECK(inSheet);
    }
    for (const auto& name : all) {
        bool isWindow = false;
        for (const auto& w : window) isWindow |= w == name;
        for (const std::string& text : {name, name + " x", name + " x y", name + " glenn@example.test"}) {
            for (const char* key : {"Enter", "Command+Enter"}) {
                const auto p = plan(host, key, text);
                if (!quiet(p)) std::fprintf(stderr, "noise for %s (%s)\n", text.c_str(), key);
                CHECK(quiet(p));
                if (isWindow) CHECK(!sent(p));
            }
        }
    }
    // The server answers its rows with words after them too, and never with the noise.
    nexus::policy::Host server("server");
    for (const auto& name : all) {
        for (const std::string& text : {name, name + " x"}) {
            const auto p = plan(server, "send", text, false);
            CHECK(quiet(p));
        }
    }
    CHECK(plan(server, "send", "/update", false).delivery == nexus::policy::Delivery::UpdateHarness);
    CHECK(plan(server, "send", "/update all", false).delivery == nexus::policy::Delivery::None);
    // /usage with no percentage known answers with nothing at all, and is never sent (AGENTS.md "The usage card").
    const auto usage = plan(server, "send", "/usage now", false);
    CHECK(usage.notices.empty() && usage.delivery == nexus::policy::Delivery::None && !usage.text);
    const auto info = plan(server, "send", "/info please", false);
    CHECK(info.notices.size() == 1 && info.notices.front().starts_with("**Session info**"));
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("window commands: a command the window answers is never sent to the AI, and never answered with noise\n");
    return 0;
}
