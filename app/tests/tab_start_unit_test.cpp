// tab_start_refusal (app/engine/tab_start.h) against v1.0.80's reasons for a session it does not start
// (src/server/drivers.cpp:687-760), and v2's one of its own: a tab on another account than its AI's home is for.
// Unit test: nothing but values. Made-up names.
#include "app/engine/tab_start.h"

#include <cstdio>
#include <string>

namespace engine = nexus::app::engine;
namespace drv = nexus::app::drivers;

namespace {

int g_checks = 0;
int g_fails = 0;

void check(bool ok, const char* expr, int line, const std::string& got = {}) {
    ++g_checks;
    if (ok) return;
    ++g_fails;
    std::fprintf(stderr, "FAIL line %d: %s\n  got: %s\n", line, expr, got.c_str());
}
#define CHECK(x) check(static_cast<bool>(x), #x, __LINE__)

engine::LaunchRoster roster() {
    engine::LaunchRoster r;
    r.machine = "studio";
    r.host_name = "studio.local";
    r.provider_of = {{"sub", "codex"}, {"spare", "codex"}, {"moon", "claude"}, {"sun", "claude"}, {"gone", "codex"}};
    r.programs = {{"codex", "/bin/codex"}, {"claude", "/bin/claude"}};
    auto& ivy = r.ais["ivy"];
    ivy.accounts = {"sub", "spare", "moon", "sun"};
    ivy.account = "sub";
    ivy.settings.instances = {{"main", "Studio", "/w/ivy"}, {"barn", "studio.local", "/w/barn"}, {"far", "tower", "/w/far"}};
    r.home_account[engine::home_key(drv::Harness::Codex, "ivy")] = "sub";
    return r;
}

drv::SessionConfig tab(drv::Harness harness, const std::string& account, const std::string& instance = {}) {
    drv::SessionConfig c;
    c.session_id = "7";
    c.ai_name = "ivy";
    c.harness = harness;
    c.account = account;
    c.instance = instance;
    return c;
}

void starts(const engine::LaunchRoster& r, const drv::SessionConfig& c, int line) {
    const std::string why = engine::tab_start_refusal(r, c);
    check(why.empty(), "starts", line, why);
}
void refuses(const engine::LaunchRoster& r, const drv::SessionConfig& c, const std::string& words, int line) {
    const std::string why = engine::tab_start_refusal(r, c);
    check(why.find(words) != std::string::npos, words.c_str(), line, why);
}

}  // namespace

int main() {
    using H = drv::Harness;
    const auto r = roster();
    starts(r, tab(H::Codex, "sub"), __LINE__);
    starts(r, tab(H::Codex, "sub", "barn"), __LINE__);        // another instance on this machine
    starts(r, tab(H::Codex, "sub", "no-more"), __LINE__);     // one that is gone: the default
    refuses(r, tab(H::Codex, "sub", "far"), "Session 7 belongs to ivy's instance far, on the machine tower, and this server runs on studio", __LINE__);
    refuses(r, tab(H::Codex, ""), "Session 7 with ivy runs on no account", __LINE__);
    // ais.json's limit_keeps_out that is or holds a directory of the AI's own; one inside it is the wall's to deny.
    {
        auto c = tab(H::Codex, "");
        c.project_dir = "/home/pat/work/ivy";
        c.memory_dir = "/home/pat/memories/ivy";
        c.account_home = "/home/pat/.nexus-v2/harness/codex/ivy";
        const std::string names = "The AI does not start: limit_keeps_out in ais.json names ";
        for (const auto& [entry, rest] : std::vector<std::pair<std::string, std::string>>{
                 {"/home/pat/work/ivy", ", which is the AI's project directory. Change one of the two."},
                 {"/home/pat/work/", ", which holds the AI's project directory, /home/pat/work/ivy. Change one of the two."},
                 {"/home/pat/memories", ", which holds the AI's memory directory, /home/pat/memories/ivy. Change one of the two."},
                 {"/home/pat/.nexus-v2", ", which holds the AI's account's home, "}, {"/", ", which holds the AI's project directory, "}}) {
            c.keep_out = {"/srv/elsewhere", entry};
            refuses(r, c, names + entry + rest, __LINE__);
        }
        auto kept = roster();
        kept.ais["ivy"].settings.cairns_dir = "/home/pat/cairns/ivy";
        c.keep_out = {"/home/pat/cairns"};
        refuses(kept, c, names + "/home/pat/cairns, which holds the AI's cairns directory, /home/pat/cairns/ivy. Change one of the two.", __LINE__);
        refuses(r, c, "Session 7 with ivy runs on no account", __LINE__);  // it names no such directory
        c.keep_out = {"/home/pat/work/ivy/inner", "/home/pat/work/ivyx", "/home/pat/other"};
        refuses(r, c, "Session 7 with ivy runs on no account", __LINE__);
    }
    refuses(r, tab(H::Codex, "gone"), "no longer one of ivy's accounts", __LINE__);
    refuses(r, tab(H::Codex, "moon"), "whose provider is claude, but the session's driver is codex's", __LINE__);

    // Each account has a home of its own: ivy's first Codex home is sub's, and spare's is beside it, not in it.
    starts(r, tab(H::Codex, "spare"), __LINE__);
    const auto home = [&](const engine::LaunchRoster& of, H h, const char* account) {
        return engine::home_of_account("/s", of, h, "ivy", account);
    };
    CHECK(home(r, H::Codex, "sub") == "/s/harness/codex/ivy");
    CHECK(home(r, H::Codex, "spare") == "/s/harness-accounts/codex/ivy/spare");
    CHECK(home(r, H::Grok, "any") == "/s/harness-accounts/grok/ivy/any");  // nobody's first home is not taken for one
    CHECK(home(r, H::Claude, "moon") == "/s/harness/claude/ivy" && home(r, H::Claude, "sun") == home(r, H::Claude, "moon"));
    auto placed = r;
    placed.state_dir = "/s";
    auto spare = tab(H::Codex, "spare");
    spare.account_home = home(r, H::Codex, "sub");
    refuses(placed, spare, "its codex home is another account's", __LINE__);
    spare.account_home = home(r, H::Codex, "spare");
    starts(placed, spare, __LINE__);
    spare.account_home = "/elsewhere";
    starts(placed, spare, __LINE__);
    CHECK(home(r, H::Codex, "../x").empty() && home(r, H::Codex, "a/b").empty());
    // Claude is given its account's own token at each start.
    starts(r, tab(H::Claude, "moon"), __LINE__);
    starts(r, tab(H::Claude, "sun"), __LINE__);
    auto unconfirmed = r;
    const auto key = engine::home_key(H::Codex, "ivy");
    unconfirmed.home_account.erase(key);
    unconfirmed.unconfirmed_homes.insert(key);
    refuses(unconfirmed, tab(H::Codex, "spare"), "whose account could not be confirmed", __LINE__);
    starts(unconfirmed, tab(H::Claude, "moon"), __LINE__);
    CHECK(engine::login_in_home(H::Grok) && engine::login_in_home(H::Antigravity) && engine::login_in_home(H::Muse));
    CHECK(!engine::login_in_home(H::Claude) && !engine::login_in_home(H::Mock));

    auto elsewhere = r;
    elsewhere.ais["ivy"].settings.instances = {{"far", "tower", "/w/far"}};
    refuses(elsewhere, tab(H::Codex, "sub"), "on the machine tower", __LINE__);  // the default itself is elsewhere
    auto no_program = r;
    no_program.programs.erase("codex");
    refuses(no_program, tab(H::Codex, "sub"), "names no program for it", __LINE__);
    no_program.programs.clear();  // no drivers file at all: the tab has the program it was made with
    starts(no_program, tab(H::Codex, "sub"), __LINE__);
    starts(no_program, tab(H::Codex, "spare"), __LINE__);
    auto stranger = tab(H::Codex, "");
    stranger.ai_name = "nobody";
    starts(r, stranger, __LINE__);  // not the roster's to judge
    // A roster with something set aside: who is not in it is not known, and nothing is started on what was.
    auto incomplete = r;
    incomplete.incomplete = true;
    refuses(incomplete, stranger, "what ais.json says of nobody cannot be used", __LINE__);
    refuses(incomplete, tab(H::Codex, "sub", "no-more"), "instance no-more, which ais.json does not name", __LINE__);
    starts(incomplete, tab(H::Codex, "sub", "barn"), __LINE__);
    starts(incomplete, tab(H::Codex, "sub"), __LINE__);
    starts(r, tab(H::Mock, ""), __LINE__);

    std::printf("app_engine_tab_start_unit_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
