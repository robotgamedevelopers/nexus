// What becomes of an AI's stored sessions when nexus-config/ais.json or accounts.json changes between two starts of the
// server, beyond what engine_roster_settings_test's every_tab_is_settled holds (v1.0.80 Hub::settleOne, hub.cpp:3523-3545;
// Supervisor::setAccount, supervisor.cpp:648-691): the AI's own account may be another provider's, an account may change
// provider, a session may come from the retired shared home, and the old account may have been out of credits. Made-up
// names and tokens, a stand-in process host, everything under the test's own directory.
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
    bool refuses_models = false;    // Claude answers a set_model with an error
    Host() {
        set_reply_handler([this](std::string_view line) {
            lines.emplace_back(line);
            const std::string id = "\"request_id\":\"";
            const auto at = line.find(id);
            if (!refuses_models || line.find("set_model") == std::string_view::npos || at == std::string_view::npos)
                return std::vector<std::string>{};
            const auto from = at + id.size();
            return std::vector<std::string>{R"({"type":"control_response","response":{"subtype":"error","request_id":")" +
                                            std::string(line.substr(from, line.find('"', from) - from)) + R"(","error":"no such model"}})"};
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
        cfg.repo_root = NEXUS_TEST_REPO_ROOT;  // the game's choice and words (scripts/policy/after_limit.star)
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
    // Claude's account, or its model, is at its limit: the event, then the result that ends the turn.
    void limit(const std::string& window = "five_hour", const std::string& resets = "1800009000") {
        host.enqueue_stdout_all(R"({"type":"system","subtype":"init","claude_code_version":"2.1.322","session_id":"v"})");
        host.enqueue_stdout_all(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":")" + window +
                                R"(","message":"usage limit reached","resetsAt":)" + resets + "}}");
        host.enqueue_stdout_all(R"({"type":"result","subtype":"success","is_error":true,"result":"5h usage limit reached","session_id":"v"})");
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
    CHECK(s.eng->drivers().poll_session(id, 0, s.clock.now_ms()).is_ok());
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
    CHECK(conversation == 1);

    s.start(R"(["b"])");
    CHECK(s.snap(id).config.account == "b" && !s.snap(id).credits.out());
    CHECK(!s.snap(id).driver_down && !s.snap(id).last_turn_errored);
    CHECK(s.eng->drivers().poll_session(id, 0, now()).is_ok());
    CHECK(s.host.sent("second-words") == 1 && s.snap(id).queue.empty());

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
    CHECK(t.eng->drivers().poll_session(one, 0, t.clock.now_ms()).is_ok());
    CHECK(t.host.lines.size() == lines && t.host.sent("waiting-words") == 0);
    CHECK(t.snap(one).queue.size() == 1 && t.snap(one).driver_down);
}

std::string last_notice(const drv::SessionSnapshot& s) {
    for (auto it = s.transcript.rbegin(); it != s.transcript.rend(); ++it) {
        if (it->kind == drv::SessionSnapshot::TranscriptItem::Kind::Notice) return it->text;
    }
    return {};
}

// On the automatic choice, an account at its limit: the session moves to the AI's next subscription, and the cut work goes on
// there, in the same conversation; with all of them out it stays. Not on the automatic choice, it stays at once.
void an_account_limit_moves_the_session() {
    for (const bool automatic : {true, false}) {
        Server s(automatic ? "auto" : "pinned");
        s.clock.set(1'800'000'000'000ULL);
        s.start(R"(["a","b"])");
        const std::string id = s.main_tab();
        s.set(id, [&](auto& c) { c.auto_account = automatic; });
        CHECK(s.eng->drivers().submit_prompt(id, "first-words", nullptr, false, s.clock.now_ms()).is_ok());
        s.limit();
        for (int i = 0; i < 4; ++i) (void)s.eng->tick_bus();
        if (!automatic) {
            CHECK(s.snap(id).config.account == "a" && s.snap(id).credits.out() && s.snap(id).open_turn == 0);
            continue;
        }
        CHECK(s.snap(id).config.account == "b" && s.snap(id).config.auto_account && !s.snap(id).credits.out());
        CHECK_MSG(last_notice(s.snap(id)) == "Switched to b", last_notice(s.snap(id)));
        CHECK(s.snap(id).open_turn != 0 && s.host.sent("The session was interrupted. Please continue") == 1);
        CHECK(s.host.sent("first-words") == 1 && !s.snap(id).last_turn_errored);
        // b is out too, and a until its reset: nothing is tried again.
        s.limit();
        const std::size_t lines = s.host.lines.size();
        for (int i = 0; i < 4; ++i) (void)s.eng->tick_bus();
        CHECK(s.snap(id).config.account == "b" && s.snap(id).credits.out() && s.snap(id).driver_down);
        CHECK(s.host.lines.size() == lines && !drv::limit_holds(s.snap(id)));
    }
}

// Both of the AI's accounts are out, a for hours and b for days, with nothing answered in between. Once a's hours have
// passed, the person's prompt goes there: it does not wait for b's days.
void an_account_back_from_its_limit_is_taken() {
    Server s("back");
    s.clock.set(1'800'000'000'000ULL);
    s.start(R"(["a","b"])");
    const std::string id = s.main_tab();
    CHECK(s.snap(id).config.auto_account);      // two subscriptions: the automatic choice is the default, as v1's
    CHECK(s.eng->drivers().submit_prompt(id, "first-words", nullptr, false, s.clock.now_ms()).is_ok());
    s.limit();
    for (int i = 0; i < 4; ++i) (void)s.eng->tick_bus();
    CHECK(s.snap(id).config.account == "b" && s.snap(id).open_turn != 0);
    s.limit("seven_day", "1800600000");
    for (int i = 0; i < 4; ++i) (void)s.eng->tick_bus();
    CHECK(s.snap(id).config.account == "b" && s.snap(id).driver_down);
    s.clock.set(1'800'010'000'000ULL);
    for (int i = 0; i < 4; ++i) (void)s.eng->tick_bus();
    CHECK(s.snap(id).open_turn == 0);
    CHECK(s.eng->drivers().submit_prompt(id, "second-words", nullptr, false, s.clock.now_ms()).is_ok());
    s.limit("seven_day", "1800600000");
    for (int i = 0; i < 4; ++i) (void)s.eng->tick_bus();
    CHECK_MSG(s.snap(id).config.account == "a", s.snap(id).config.account);
    CHECK(s.snap(id).open_turn != 0 && !s.snap(id).driver_down);
}

// The next account is another provider's: its harness has none of the conversation, so the request itself goes again.
void an_account_limit_moves_to_another_provider() {
    Server s("auto-provider");
    s.clock.set(1'800'000'000'000ULL);
    s.start(R"(["a","c"])");
    const std::string id = s.main_tab();
    s.set(id, [](auto& c) { c.auto_account = true; });
    CHECK(s.eng->drivers().submit_prompt(id, "first-words", nullptr, false, s.clock.now_ms()).is_ok());
    s.limit();
    for (int i = 0; i < 4; ++i) (void)s.eng->tick_bus();
    CHECK(s.snap(id).config.account == "c" && s.snap(id).config.harness == drv::Harness::Codex);
    CHECK(fs::path(s.snap(id).config.binary).filename() == "codex" && s.snap(id).vendor_session_id.empty());
    CHECK(s.snap(id).queue.size() == 1 && s.snap(id).queue.front().text == "first-words");  // Codex opens its thread first
}

// Fable's own week is used up: the account goes on, on opus, by itself.
void a_model_limit_goes_to_opus() {
    Server s("fable");
    s.clock.set(1'800'000'000'000ULL);
    s.start(R"(["a","b"])");
    const std::string id = s.main_tab();
    s.set(id, [](auto& c) { c.model = "fable"; });
    CHECK(s.eng->drivers().submit_prompt(id, "first-words", nullptr, false, s.clock.now_ms()).is_ok());
    CHECK(s.eng->drivers().submit_prompt(id, "second-words", nullptr, false, s.clock.now_ms()).is_ok());
    s.limit("seven_day_fable");
    for (int i = 0; i < 4; ++i) (void)s.eng->tick_bus();
    CHECK(s.snap(id).config.account == "a" && s.snap(id).config.model == "opus" && !s.snap(id).credits.out());
    CHECK_MSG(last_notice(s.snap(id)) == "Switched to Opus. Out of Fable credits", last_notice(s.snap(id)));
    CHECK(s.host.sent("set_model") == 1 && s.snap(id).open_turn != 0 && s.snap(id).open_turn_is_wake);
    CHECK(s.host.sent("The session was interrupted. Please continue") == 1 && s.host.sent("second-words") == 0);
    CHECK(s.snap(id).queue.size() == 1);
}

// Claude refuses opus: the session is back on fable and at its limit again. The server switches once; then the choice is the
// person's, and the session says so.
void a_refused_model_is_tried_once() {
    Server s("refused-model");
    s.clock.set(1'800'000'000'000ULL);
    s.start(R"(["a"])");
    const std::string id = s.main_tab();
    s.set(id, [](auto& c) { c.model = "fable"; });
    s.host.refuses_models = true;
    CHECK(s.eng->drivers().submit_prompt(id, "first-words", nullptr, false, s.clock.now_ms()).is_ok());
    for (int round = 0; round < 4; ++round) {
        if (s.snap(id).open_turn != 0) s.limit("seven_day_fable");
        for (int i = 0; i < 4; ++i) (void)s.eng->tick_bus();
    }
    std::size_t switched = 0, left = 0;
    for (const auto& item : s.snap(id).transcript) {
        switched += item.text == "Switched to Opus. Out of Fable credits" ? 1u : 0u;
        left += item.text.find("Choose another with /model") != std::string::npos ? 1u : 0u;
    }
    CHECK(s.snap(id).config.model == "fable" && drv::awaits_choice(s.snap(id)) && s.snap(id).open_turn == 0);
    CHECK_MSG(switched == 1 && left == 1, std::to_string(switched) + " switched, " + std::to_string(left) + " left");
}

}  // namespace

int main() {
    to_another_provider();
    nothing_to_run_on();
    from_the_retired_shared_home();
    what_waited_for_the_old_account_goes_on();
    an_account_limit_moves_the_session();
    an_account_limit_moves_to_another_provider();
    an_account_back_from_its_limit_is_taken();
    a_model_limit_goes_to_opus();
    a_refused_model_is_tried_once();
    return check::finish("engine_account_settle_test");
}
