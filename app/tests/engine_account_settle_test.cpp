// What becomes of an AI's stored sessions when nexus-config/ais.json or accounts.json changes between two starts of the
// server, beyond what engine_roster_settings_test's every_tab_is_settled holds (v1.0.80 Hub::settleOne, hub.cpp:3523-3545;
// Supervisor::setAccount, supervisor.cpp:648-691): the AI's own account may be another provider's, an account may change
// provider, a session may come from the retired shared home, and the old account may have been out of credits. Made-up
// names and tokens, a stand-in process host, everything under the test's own directory.
#include "app/engine/driver_holds_feed.h"
#include "app/engine/engine.h"
#include "app/outbound/tests/check.h"
#include "claude_token_fixture.h"

#include <filesystem>
#include <fstream>
#include <memory>

namespace {

namespace fs = std::filesystem;
namespace drv = nexus::app::drivers;
using namespace nexus::app;

class Host final : public drv::MockProcessHost {
public:
    std::vector<std::string> lines;
    Host() {
        set_reply_handler([this](std::string_view line) {
            lines.emplace_back(line);
            return std::vector<std::string>{};
        });
    }
    std::size_t sent(const std::string& words) const {
        std::size_t n = 0;
        for (const auto& l : lines) n += l.find(words) != std::string::npos ? 1u : 0u;
        return n;
    }
};

struct Server {
    fs::path base;
    Host host;
    bus::ManualClock clock;
    std::unique_ptr<engine::UnifiedServerEngine> eng;

    explicit Server(const std::string& name) : base(fs::absolute("settle-" + name)) {
        fs::remove_all(base);
        fs::create_directories(base / "nexus-config");
        fs::create_directories(base / "bin");
        for (const char* p : {"claude", "codex", "nexus-wall-exec"}) {
            put(std::string("bin/") + p, "#!/bin/sh\nexit 0\n");
            fs::permissions(base / "bin" / p, fs::perms::owner_all);
        }
        programs(true);
    }
    ~Server() {
        if (eng) eng->close();
        std::error_code ec;
        fs::remove_all(base, ec);
    }
    void put(const std::string& rel, const std::string& text) { std::ofstream(base / rel) << text; }
    void programs(bool codex) {
        const auto at = [&](const char* p) { return "\"" + (base / "bin" / p).generic_string() + "\""; };
        put("nexus-config/driver-launch.json", "{\"version\":1,\"binaries\":{\"claude\":" + at("claude") +
                                                   (codex ? ",\"codex\":" + at("codex") : std::string()) + "}}");
    }
    // Starts the server afresh: a and b are Claude accounts, c's provider is given, and these are bo's.
    void start(const std::string& bo, const std::string& c = "codex") {
        if (eng) eng->close();
        const auto account = [](const std::string& name, const std::string& provider) {
            return "{\"name\":\"" + name + "\",\"provider\":\"" + provider + "\",\"billing\":\"subscription\"}";
        };
        put("nexus-config/accounts.json", "{\"version\":3,\"owner\":\"pat\",\"accounts\":[" + account("a", "claude") + "," +
                                              account("b", "claude") + "," + account("c", c) + "]}");
        put("nexus-config/ais.json", "{\"version\":2,\"ais\":[{\"name\":\"bo\",\"accounts\":" + bo + ",\"admin\":true}]}");
        test::store_claude_fixture_tokens(base / "nexus-config");
        engine::EngineConfig cfg;
        cfg.state_dir = base.string();
        cfg.driver_process_host_override = &host;
        cfg.clock_override = &clock;
        cfg.wall_exec_bin = (base / "bin/nexus-wall-exec").string();
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        const auto st = eng->open();
        CHECK_MSG(st.ok(), st.what);
    }
    std::string main_tab() {
        const auto ids = eng->drivers().session_ids();
        CHECK(!ids.empty());
        return ids.empty() ? std::string() : ids.front();
    }
    const drv::SessionSnapshot& snap(const std::string& id) { return *eng->drivers().session(id); }
    // A second tab of bo's on `account`, as an import leaves one.
    std::string tab(const std::string& account) {
        std::uint64_t sid = 0;
        CHECK(eng->bus().open_session("bo", sid, {}, "local", true).ok);
        drv::SessionConfig cfg;
        cfg.session_id = std::to_string(sid);
        cfg.ai_name = "bo";
        cfg.harness = drv::Harness::Claude;
        cfg.account = account;
        CHECK(eng->drivers().create_or_update_session(cfg).is_ok());
        return cfg.session_id;
    }
    // Claude's account is at its limit: the event, then the result that ends the turn.
    void limit() {
        host.enqueue_stdout_all(R"({"type":"system","subtype":"init","claude_code_version":"2.1.322","session_id":"v"})");
        host.enqueue_stdout_all(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"five_hour","message":"5h usage limit reached","resetsAt":1800009000}})");
        host.enqueue_stdout_all(R"({"type":"result","subtype":"success","is_error":true,"result":"5h usage limit reached","session_id":"v"})");
    }
    // Polled after an open: the first poll settles what the old driver had, the second starts what waits
    // (DriverSessionManager::start_owed_work).
    void poll_opened(const std::string& id) {
        for (int i = 0; i < 2; ++i) CHECK(eng->drivers().poll_session(id, 0, clock.now_ms()).is_ok());
    }
    void set(const std::string& id, const std::function<void(drv::SessionConfig&)>& change) {
        auto cfg = snap(id).config;
        change(cfg);
        CHECK(eng->drivers().create_or_update_session(cfg).is_ok());
    }
};

// The one account bo has left is another provider's: every tab goes to it, with its program and home and nothing of
// Claude's; its provider changes back, and they follow.
void to_another_provider() {
    Server s("provider");
    s.start(R"(["a","c"])");
    const std::string main_tab = s.main_tab();
    const std::string other = s.tab("a");
    s.set(main_tab, [](auto& c) { c.model = "opus"; c.effort = "high"; });
    // The main tab has a conversation of Claude's.
    CHECK(s.eng->drivers().submit_prompt(main_tab, "words", nullptr, false, s.clock.now_ms()).is_ok());
    s.host.enqueue_stdout_all(R"({"type":"system","subtype":"init","claude_code_version":"2.1.322","session_id":"v"})");
    s.host.enqueue_stdout_all(R"({"type":"result","subtype":"success","is_error":false,"result":"x","session_id":"v"})");
    CHECK(s.eng->drivers().poll_session(main_tab, 0, s.clock.now_ms()).is_ok());
    CHECK(s.snap(main_tab).vendor_session_id == "v" && s.snap(main_tab).open_turn == 0);
    s.start(R"(["c"])");
    for (const std::string& id : {main_tab, other}) {
        const auto& c = s.snap(id).config;
        CHECK(c.account == "c" && c.harness == drv::Harness::Codex);
        CHECK(fs::path(c.binary).filename() == "codex" && c.account_home == (s.base / "harness/codex/bo").string());
        CHECK(c.model.empty() && c.effort.empty());
        CHECK(!c.project_dir.empty());
        CHECK(s.snap(id).vendor_session_id.empty());
    }
    s.start(R"(["c"])", "claude");
    for (const std::string& id : {main_tab, other}) {
        const auto& c = s.snap(id).config;
        CHECK(c.account == "c" && c.harness == drv::Harness::Claude);
        CHECK(fs::path(c.binary).filename() == "claude" && c.account_home == (s.base / "harness/claude/bo").string());
        CHECK(s.eng->drivers().start_driver(id).is_ok());
    }
}

// No program for the new account's harness, or no account at all: the session is not left to run on the one taken away.
void nothing_to_run_on() {
    Server s("nothing");
    s.start(R"(["a","c"])");
    const std::string id = s.main_tab();
    s.programs(false);
    s.start(R"(["c"])");
    CHECK(s.snap(id).config.account == "c" && s.snap(id).config.binary.empty());
    auto st = s.eng->drivers().start_driver(id);
    CHECK_MSG(!st.is_ok() && st.message().find("names no program") != std::string::npos, st.message());
    s.programs(true);
    s.start(R"([])");
    st = s.eng->drivers().start_driver(id);
    CHECK_MSG(!st.is_ok() && st.message().find("no longer one of bo's accounts") != std::string::npos, st.message());
    // The person prompts all the same, and then gives bo an account: the prompt goes on it.
    CHECK(s.eng->drivers().submit_prompt(id, "kept-words", nullptr, false, s.clock.now_ms()).is_ok());
    CHECK(s.host.spawned_specs().empty() && s.snap(id).queue.size() == 1 && s.snap(id).driver_down);
    s.start(R"(["b"])");
    CHECK(s.snap(id).config.account == "b" && !s.snap(id).last_turn_errored);
    s.poll_opened(id);
    CHECK(s.host.sent("kept-words") == 1 && s.snap(id).queue.empty());
}

// A session still on the retired shared accounts/a home whose account becomes b.
void from_the_retired_shared_home() {
    Server s("legacy");
    s.start(R"(["a","b"])");
    const std::string id = s.tab("a");
    s.set(id, [&](auto& c) { c.account_home = (s.base / "accounts/a").string(); });
    s.start(R"(["b"])");
    CHECK(s.snap(id).config.account == "b");
    CHECK(s.snap(id).config.account_home == (s.base / "harness/claude/bo").string());
    CHECK(s.eng->drivers().start_driver(id).is_ok());
}

// a is out of credits with prompts waiting, and is taken from bo: they go on b, asked for by nobody.
void what_waited_for_the_old_account_goes_on() {
    Server s("credits");
    s.clock.set(1'800'000'000'000ULL);
    s.start(R"(["a","b"])");
    const std::string id = s.main_tab();
    const auto now = [&] { return s.clock.now_ms(); };
    CHECK(s.eng->drivers().submit_prompt(id, "first-words", nullptr, false, now()).is_ok());
    CHECK(s.eng->drivers().submit_prompt(id, "second-words", nullptr, false, now()).is_ok());
    s.limit();
    CHECK(s.eng->drivers().poll_session(id, 0, now()).is_ok());
    CHECK(s.snap(id).credits.out() && s.snap(id).driver_down && s.host.sent("second-words") == 0);
    CHECK(s.snap(id).last_error_code == "usage-limit");
    const auto conversation = s.snap(id).queue.size();
    CHECK(conversation == 2);      // what the limit cut, then second-words

    s.start(R"(["b"])");
    CHECK(s.snap(id).config.account == "b" && !s.snap(id).credits.out());
    CHECK(!s.snap(id).driver_down && !s.snap(id).last_turn_errored);
    s.poll_opened(id);
    CHECK(s.host.sent("Continue the unfinished request below") == 1 && s.snap(id).queue.size() == 1);
    s.host.enqueue_stdout_all(R"({"type":"result","subtype":"success","is_error":false,"result":"x","session_id":"w"})");
    CHECK(s.eng->drivers().poll_session(id, 0, now()).is_ok());
    CHECK(s.snap(id).open_turn != 0 && s.snap(id).queue.empty());

    // The new account is out too, and the server knows: nothing is sent to it.
    Server t("credits-both");
    t.clock.set(1'800'000'000'000ULL);
    t.start(R"(["a","b"])");
    const std::string one = t.main_tab();
    const std::string two = t.tab("b");
    t.start(R"(["a","b"])");
    for (const std::string& each : {one, two}) {
        CHECK(t.eng->drivers().submit_prompt(each, "first-words", nullptr, false, t.clock.now_ms()).is_ok());
    }
    CHECK(t.eng->drivers().submit_prompt(one, "waiting-words", nullptr, false, t.clock.now_ms()).is_ok());
    t.limit();
    for (const std::string& each : {one, two}) CHECK(t.eng->drivers().poll_session(each, 0, t.clock.now_ms()).is_ok());
    CHECK(t.snap(one).credits.out() && t.snap(two).credits.out());
    const std::size_t lines = t.host.lines.size();
    t.start(R"(["b"])");
    CHECK(t.snap(one).config.account == "b" && t.snap(one).credits.out());
    t.poll_opened(one);
    CHECK(t.host.lines.size() == lines && t.host.sent("waiting-words") == 0);
    CHECK(t.snap(one).queue.size() == 2 && t.snap(one).driver_down);
}

// Another account of the same harness: the conversation stays with the account that held it, and a fresh one starts. A server
// that opens again on the same account goes on with it.
void another_account_starts_its_own_conversation() {
    Server s("conversation");
    s.start(R"(["a","b"])");
    const std::string id = s.main_tab();
    const auto talk = [&](const char* words, const char* conversation) {
        CHECK(s.eng->drivers().submit_prompt(id, words, nullptr, false, s.clock.now_ms()).is_ok());
        s.host.enqueue_stdout_all(std::string(R"({"type":"system","subtype":"init","claude_code_version":"2.1.322","session_id":")") + conversation + "\"}");
        s.host.enqueue_stdout_all(std::string(R"({"type":"result","subtype":"success","is_error":false,"result":"x","session_id":")") + conversation + "\"}");
        CHECK(s.eng->drivers().poll_session(id, 0, s.clock.now_ms()).is_ok());
        CHECK(s.snap(id).vendor_session_id == conversation && s.snap(id).open_turn == 0);
    };
    const auto resumes = [&] {
        const auto& argv = s.host.spawned_specs().back().argv;
        const auto at = std::find(argv.begin(), argv.end(), "--resume");
        return at == argv.end() || at + 1 == argv.end() ? std::string() : *(at + 1);
    };
    talk("first-words", "of-a");
    s.start(R"(["a","b"])");
    CHECK(s.snap(id).config.account == "a" && s.snap(id).vendor_session_id == "of-a");
    talk("second-words", "of-a");
    CHECK(resumes() == "of-a");
    const auto said = s.snap(id).transcript.size();
    s.start(R"(["b"])");
    CHECK(s.snap(id).config.account == "b" && s.snap(id).vendor_session_id.empty());
    CHECK(s.snap(id).transcript.size() == said);  // the person sees their conversation as it was, and no word of this
    const auto line = [&](const char* words) {
        std::string found;
        for (const auto& l : s.host.lines) if (l.find(words) != std::string::npos) found = l;
        return found;
    };
    talk("third-words", "of-b");
    CHECK(resumes().empty());
    // The AI is told what was said, once, ahead of the prompt.
    CHECK(line("third-words").find("continues in a fresh harness session") != std::string::npos);
    CHECK(line("third-words").find("The person: first-words") != std::string::npos);
    CHECK(line("third-words").find("The person: second-words") != std::string::npos);
    CHECK(line("third-words").find("The person: third-words") == std::string::npos && !s.snap(id).summary_owed);
    talk("fourth-words", "of-b");
    CHECK(line("fourth-words").find("fresh harness session") == std::string::npos);
}

// A closed tab whose account was signed out, with a prompt left in it: a login that lands runs nothing of it.
void a_closed_tab_runs_nothing_when_a_login_lands() {
    for (const bool closed : {true, false}) {
        Server s("closed");
        s.start(R"(["a","b"])");
        const std::string tab = s.tab("b");
        s.start(R"(["a","b"])");
        CHECK(s.eng->drivers().submit_prompt(tab, "first-words", nullptr, false, s.clock.now_ms()).is_ok());
        CHECK(s.eng->drivers().submit_prompt(tab, "left-words", nullptr, false, s.clock.now_ms()).is_ok());
        s.host.enqueue_stdout_all(R"({"type":"system","subtype":"init","claude_code_version":"2.1.322","session_id":"v"})");
        s.host.enqueue_stdout_all(R"({"type":"assistant","error":"authentication_failed","message":{"role":"assistant","content":[{"type":"text","text":"Please run /login"}]},"session_id":"v"})");
        CHECK(s.eng->drivers().poll_session(tab, 0, s.clock.now_ms()).is_ok());
        CHECK(s.snap(tab).sign_in_held && s.snap(tab).queue.size() == 1);
        if (closed) CHECK(s.eng->bus().archive_session(std::stoull(tab)).ok);
        (void)s.eng->drivers().clear_account_sign_in_hold("b", s.clock.now_ms());
        for (int i = 0; i < 4; ++i) (void)s.eng->tick_bus();
        CHECK(!s.snap(tab).sign_in_held && s.host.sent("left-words") == (closed ? 0u : 1u));
    }
}

// One tab of bo's is signed out: bo is not, and another AI's message for the good tab is not held. A closed tab holds nothing.
void one_tabs_hold_is_not_the_ais() {
    Server s("holds");
    s.start(R"(["a","b"])");
    const std::string good = s.main_tab();
    const std::string bad = s.tab("b");
    s.start(R"(["a","b"])");  // the tab has its program
    const auto holds = [&] {
        (void)s.eng->tick_bus();
        const auto closed = [&](const std::string& id) { return s.eng->drivers().tab_is_open(id); };
        return engine::driver_holds_of(s.eng->drivers(), s.clock.now_ms(), closed).at("bo");
    };
    CHECK(holds() == bus::DriverHolds{});
    CHECK(s.eng->drivers().submit_prompt(bad, "words", nullptr, false, s.clock.now_ms()).is_ok());
    s.host.enqueue_stdout_all(R"({"type":"assistant","error":"authentication_failed","message":{"role":"assistant","content":[{"type":"text","text":"Please run /login"}]},"session_id":"v"})");
    s.host.enqueue_stdout_all(R"({"type":"result","subtype":"success","is_error":true,"result":"Please run /login","session_id":"v"})");
    CHECK(s.eng->drivers().poll_session(bad, 0, s.clock.now_ms()).is_ok());
    CHECK(s.snap(bad).sign_in_held && !s.snap(good).sign_in_held);
    const auto one = holds();
    CHECK(!one.signed_out && one.starts_held == 1);  // counted, so that its sign-in tries the mail again
    bus::SendRequest mail;
    mail.from_ai = "bo";
    mail.to = "bo";
    mail.subject = "s";
    mail.body = "mail-for-the-good-tab";
    CHECK(s.eng->bus().send(mail).status.ok);
    for (int i = 0; i < 4; ++i) (void)s.eng->tick_bus();
    CHECK(s.host.sent("mail-for-the-good-tab") == 1);
    // With the good tab closed bo is signed out; with the bad one closed instead, it is not.
    CHECK(s.eng->bus().archive_session(std::stoull(bad)).ok);
    CHECK(holds() == bus::DriverHolds{});
}

}  // namespace

int main() {
    another_account_starts_its_own_conversation();
    one_tabs_hold_is_not_the_ais();
    a_closed_tab_runs_nothing_when_a_login_lands();
    to_another_provider();
    nothing_to_run_on();
    from_the_retired_shared_home();
    what_waited_for_the_old_account_goes_on();
    return check::finish("engine_account_settle_test");
}
