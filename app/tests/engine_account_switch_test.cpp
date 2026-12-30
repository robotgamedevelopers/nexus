// A session goes to another of its AI's accounts, as its person chose in the sign-in card (v1.0.80 Hub::set,
// src/sync/hub.cpp:3075-3205; Supervisor::setAccount, src/server/supervisor.cpp:648-691): two accounts of one harness and
// two harnesses, the AI's main tab and another. Each account has a home of its own, with its login; none is moved, and no driver starts in another's.
// Made-up names and logins, a stand-in process host, the clock given, everything under the test's own directory.
#include "app/drivers/json.h"
#include "app/engine/engine.h"
#include "app/engine/secret_service.h"
#include "app/outbound/tests/check.h"
#include "app/store/fs.h"
#include "app/sync/prompt_outbox.h"
#include "app/sync/session_action.h"
#include "app/sync/sync.h"
#include "claude_token_fixture.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <thread>

namespace {

namespace fs = std::filesystem;
namespace drv = nexus::app::drivers;
using namespace nexus::app;

std::string read(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

class Host final : public drv::MockProcessHost {
public:
    std::vector<std::string> lines;
    int threads = 0;
    int turns = 0;          // each has an id of its own: the end of one that is over is not the next one's
    const std::thread::id loop = std::this_thread::get_id();
    std::string goal;       // what Codex answers its thread's goal is
    Host() {
        set_reply_handler([this](std::string_view line) -> std::vector<std::string> {
            lines.emplace_back(line);
            drv::JsonValue doc;
            if (!drv::parse_json(line, doc).is_ok() || !doc.get_u64("id").has_value()) return {};
            const std::string method = doc.get_str("method").value_or("");
            std::string result = "{}";
            if (method == "account/read") result = R"({"account":{"type":"chatgpt","planType":"plus"}})";
            else if (method == "thread/start") result = "{\"thread\":{\"id\":\"thread-" + std::to_string(++threads) + "\"}}";
            else if (method == "thread/resume") result = "{\"thread\":{\"id\":\"" + (doc.get("params") ? doc.get("params")->get_str("threadId").value_or("") : "") + "\"}}";
            else if (method == "turn/start") result = "{\"turn\":{\"id\":\"t-" + std::to_string(++turns) + "\"}}";
            else if (method == "model/list") result = R"({"data":[{"id":"gpt-5.3","model":"gpt-5.3","defaultReasoningEffort":"high","supportedReasoningEfforts":[{"reasoningEffort":"medium"},{"reasoningEffort":"high"}]}]})";
            else if (method != "initialize") return {};
            return {"{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(*doc.get_u64("id")) + ",\"result\":" + result + "}"};
        });
    }
    // Only the server's loop starts drivers. A look at what an account has used (vendor_usage.h) asks from a thread of its own,
    // after every switch: it gets no program here, and is not counted for a driver.
    drv::Status spawn(const drv::HarnessLaunchSpec& spec, const std::vector<int>& fds,
                      std::unique_ptr<drv::ProcessHandle>& out) override {
        if (std::this_thread::get_id() != loop) return drv::Status::refused("no look here");
        return MockProcessHost::spawn(spec, fds, out);
    }
    std::string home(std::size_t back = 0) const {      // of the driver started `back` before the last
        const auto& specs = spawned_specs();
        if (specs.size() <= back) return {};
        const auto& env = specs[specs.size() - 1 - back].env;
        const bool claude = specs[specs.size() - 1 - back].harness == drv::Harness::Claude;     // named by its own place in it
        const auto at = env.find(claude ? "CLAUDE_CONFIG_DIR" : "HOME");
        return at == env.end() ? std::string() : claude ? fs::path(at->second).parent_path().string() : at->second;
    }
    std::string line_with(const std::string& words) const {
        for (auto it = lines.rbegin(); it != lines.rend(); ++it) if (it->find(words) != std::string::npos) return *it;
        return {};
    }
    std::size_t sent(const std::string& words) const {
        return static_cast<std::size_t>(std::count_if(lines.begin(), lines.end(), [&](const auto& l) { return l.find(words) != std::string::npos; }));
    }
};

struct Server {
    fs::path base;
    Host host;
    bus::ManualClock clock;
    store::MemFs disk;      // the store's: thousands of commits, none of which has to reach a real disk
    std::unique_ptr<engine::UnifiedServerEngine> eng;

    explicit Server(const std::string& name) : base(fs::absolute("switch-" + name)) {
        fs::remove_all(base);
        fs::create_directories(base / "nexus-config");
        fs::create_directories(base / "bin");
        for (const char* p : {"claude", "codex", "nexus-wall-exec"}) {
            put(std::string("bin/") + p, "#!/bin/sh\nexit 0\n");
            fs::permissions(base / "bin" / p, fs::perms::owner_all);
        }
        const auto at = [&](const char* p) { return "\"" + (base / "bin" / p).generic_string() + "\""; };
        put("nexus-config/driver-launch.json",
            "{\"version\":1,\"binaries\":{\"claude\":" + at("claude") + ",\"codex\":" + at("codex") + "}}");
        const auto account = [](const std::string& name, const std::string& provider) {
            return "{\"name\":\"" + name + "\",\"provider\":\"" + provider + "\",\"billing\":\"subscription\"}";
        };
        put("nexus-config/accounts.json", "{\"version\":3,\"owner\":\"pat\",\"accounts\":[" + account("one", "codex") + "," +
                                              account("two", "codex") + "," + account("sun", "claude") + "," +
                                              account("moon", "claude") + "," + account("others", "codex") + "]}");
        accounts_of_bo(R"(["one","two","sun","moon"])");
        test::store_claude_fixture_tokens(base / "nexus-config");
        put(login("one"), "of-one");
        put(login("two"), "of-two");
        clock.set(1'800'000'000'000ULL);
        start();
    }
    ~Server() {
        if (eng) eng->close();
        std::error_code ec;
        fs::remove_all(base, ec);
    }
    std::string home(const std::string& account) const {
        if (account == "sun" || account == "moon") return (base / "harness/claude/bo").string();
        return (account == "one" ? base / "harness/codex/bo" : base / "harness-accounts/codex/bo" / account).string();
    }
    static std::string login(const std::string& account) {
        return (account == "one" ? std::string("harness/codex/bo") : "harness-accounts/codex/bo/" + account) + "/.codex/auth.json";
    }
    void put(const std::string& rel, const std::string& text) {
        fs::create_directories((base / rel).parent_path());
        for (fs::path p = (base / rel).parent_path(); p != base; p = p.parent_path()) fs::permissions(p, fs::perms::owner_all);
        std::ofstream(base / rel) << text;
        fs::permissions(base / rel, fs::perms::owner_read | fs::perms::owner_write);
    }
    void accounts_of_bo(const std::string& list) {
        put("nexus-config/ais.json", "{\"version\":2,\"ais\":[{\"name\":\"bo\",\"accounts\":" + list + ",\"admin\":true}," +
                                         R"({"name":"cy","accounts":["others"],"admin":true}]})");
    }
    std::size_t set_aside() const {
        std::size_t n = 0;
        for (const auto& e : fs::directory_iterator(base / "harness/codex")) n += e.path().filename().string().rfind(".aside-", 0) == 0 ? 1u : 0u;
        return n;
    }
    void start() {
        if (eng) eng->close();
        engine::EngineConfig cfg;
        cfg.state_dir = base.string();
        cfg.driver_process_host_override = &host;
        cfg.clock_override = &clock;
        cfg.store_fs_override = &disk;
        cfg.login_reaches_drivers = true;
        cfg.repo_root = NEXUS_REPO_ROOT;    // the scripts: account_choice.star
        cfg.day1_bridge_nova_clis = false;
        cfg.local_roster_window = true;     // the person's own window, which may send session.set_account
        cfg.wall_exec_bin = (base / "bin/nexus-wall-exec").string();
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        const auto st = eng->open();
        CHECK_MSG(st.ok(), st.what);
        (void)eng->tick_bus();      // the first says who is signed in; then these are
        for (const char* account : {"one", "two", "sun", "moon", "others"}) eng->secrets()->hub().report_signed_in(account, true);
    }
    std::string tab_of(const std::string& ai) {
        for (const auto& id : eng->drivers().session_ids()) if (snap(id).config.ai_name == ai) return id;
        return {};
    }
    const drv::SessionSnapshot& snap(const std::string& id) { return *eng->drivers().session(id); }
    void run(int ticks = 60) {
        for (int i = 0; i < ticks; ++i) {
            clock.advance(100);
            (void)eng->tick_bus();
        }
    }
    // As the window asks (act: SignInHub::act_claim): an account that is signed in is gone to at once.
    std::string choose(const std::string& id, const std::string& account) {
        signin::PrivateAction a;
        a.kind = signin::PrivateActionKind::SignInClaim;
        a.session = std::stoull(id);
        a.account = account;
        return eng->secrets()->hub().act("window", a);
    }
    // The switch alone, with no word to the AI to go on: for what stands between the two drivers and their logins.
    void move(const std::string& id, const std::string& account) {
        const auto& now = snap(id).config;
        drv::DriverSessionManager::AccountChange change;
        change.next = {account, now.harness, now.binary, home(account), {}, {}, now.limited, now.api_billed};
        change.pinned = true;
        const auto moved = eng->drivers().set_account(id, std::move(change), clock.now_ms());
        CHECK_MSG(moved.is_ok(), moved.message());
    }
    // After the person's switch the idle AI goes on by itself (v1 src/server/supervisor.cpp:683-690), in a fresh
    // conversation that is told what was said.
    void goes_on(const std::string& id) {
        run();
        CHECK_MSG(snap(id).open_turn != 0, "the AI does not go on after the switch");
        CHECK(host.line_with("Switched to another account. Please continue").find("The person: first-words") != std::string::npos);
        answer(id);
    }
    void prompt(const std::string& id, const std::string& words) {
        CHECK(eng->drivers().submit_prompt(id, words, nullptr, false, clock.now_ms()).is_ok());
        run();
        CHECK_MSG(snap(id).open_turn != 0, words + ": no turn; " + snap(id).last_error_message);
    }
    void answer(const std::string& id) {
        const auto thread = snap(id).vendor_session_id;
        if (snap(id).config.harness == drv::Harness::Claude) {
            host.enqueue_stdout_all(R"({"type":"system","subtype":"init","claude_code_version":"2.1.322","session_id":"v"})");
            host.enqueue_stdout_all(R"({"type":"result","subtype":"success","is_error":false,"result":"x","session_id":"v"})");
        } else {
            host.enqueue_stdout_all(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"threadId":")" + thread +
                                    "\",\"turn\":{\"id\":\"t-" + std::to_string(host.turns) + "\",\"status\":\"completed\"}}}");
        }
        run();
        CHECK_MSG(snap(id).open_turn == 0, "the turn did not end");
    }
    void logins_stay() {
        CHECK(read(base / login("one")) == "of-one" && read(base / login("two")) == "of-two");
    }
};

// Two Codex accounts, on the AI's main tab: there and back.
void between_two_of_one_kind() {
    Server s("codex");
    const std::string id = s.tab_of("bo");
    CHECK(s.snap(id).config.account == "one" && s.snap(id).config.account_home == s.home("one"));
    s.prompt(id, "first-words");
    CHECK_MSG(s.host.home() == s.home("one"), s.host.home());
    s.answer(id);
    const std::size_t started = s.host.spawned_specs().size();

    CHECK(s.choose(id, "two").empty());
    CHECK(s.snap(id).config.account == "two" && s.snap(id).config.account_home == s.home("two"));
    CHECK_MSG(s.host.running() == 2, "the old driver is asked to end, not cut: it may be storing a login it renewed");
    s.goes_on(id);
    s.prompt(id, "second-words");
    CHECK(s.host.spawned_specs().size() == started + 1);
    CHECK_MSG(s.host.home() == s.home("two"), s.host.home());
    CHECK(s.snap(id).vendor_session_id == "thread-2");
    s.answer(id);
    s.logins_stay();

    s.start();      // the next server keeps it there
    CHECK(s.snap(id).config.account == "two" && s.snap(id).config.account_home == s.home("two"));
    CHECK(s.choose(id, "one").empty());
    s.prompt(id, "third-words");
    CHECK(s.snap(id).config.account == "one" && s.host.home() == s.home("one"));
    s.logins_stay();
}

// A turn that runs is not cut for it: the tab goes there once it has ended, and its driver starts in the new account's home.
void a_turn_is_not_cut() {
    Server s("turn");
    const std::string id = s.tab_of("bo");
    s.prompt(id, "first-words");
    const auto turn = s.snap(id).open_turn;
    CHECK(s.choose(id, "two").empty());
    s.run();
    CHECK(s.snap(id).open_turn == turn && s.snap(id).config.account == "one" && s.snap(id).config.account_home == s.home("one"));
    CHECK(s.snap(id).shown_account() == "two" && s.snap(id).shown_config().account_home == s.home("two"));
    s.answer(id);
    CHECK(s.snap(id).config.account == "two" && s.snap(id).config.account_home == s.home("two") && !s.snap(id).next_account);
    s.prompt(id, "second-words");
    CHECK(s.host.home() == s.home("two") && s.host.line_with("second-words").find("The person: first-words") != std::string::npos);
    s.logins_stay();
}

// The person's /account, as the window sends it (session.set_account), on the AI's main tab: by name and by the step, between
// two accounts of one harness and to another harness. The driver that is left is asked to end and not cut.
void the_windows_account_command() {
    Server s("window");
    const std::string id = s.tab_of("bo");
    s.prompt(id, "first-words");
    s.answer(id);
    sync::MemoryChannelPair link;
    CHECK(s.eng->start_sync_channel(link.server_side()).ok());
    {
        sync::WindowSync window(link.window_side());
        const auto pump = [&] {
            for (int n = 0; n < 8; ++n) {
                s.eng->pump_sync();
                CHECK(window.tick().is_ok());
            }
        };
        pump();
        const auto command = [&](const char* account) {
            CHECK(window.send_command(sync::kCmdSessionSetAccount, sync::encode_session_action_payload({id, account})).is_ok());
            pump();
            (void)s.eng->tick_bus();
        };
        const struct { const char* choice; const char* account; } steps[] = {
            {"two", "two"}, {"+previous", "one"}, {"+next", "two"}, {"+next", "sun"}, {"one", "one"}};
        for (const auto& step : steps) {
            const std::size_t lines = s.host.lines.size();
            command(step.choice);
            CHECK_MSG(s.snap(id).config.account == step.account, s.snap(id).config.account);
            CHECK_MSG(s.snap(id).config.account_home == s.home(step.account), s.snap(id).config.account_home);
            CHECK_MSG(s.host.running() >= 1, "the driver it leaves is cut");
            s.run();
            CHECK_MSG(s.host.home() == s.home(step.account), s.host.home());
            bool told = false;
            for (std::size_t i = lines; i < s.host.lines.size(); ++i) told = told || s.host.lines[i].find("The person: first-words") != std::string::npos;
            CHECK_MSG(told, std::string(step.choice) + ": its new conversation is not told of the one before");
            CHECK(s.snap(id).open_turn != 0);       // the AI is asked to go on
            s.answer(id);
        }
        command("others");
        CHECK(s.snap(id).config.account == "one" && !s.snap(id).next_account);
        s.logins_stay();
    }
    s.eng->stop_sync_channel();
}

// The person types /account and the name of the AI's second Codex account: the next prompt runs on it, the conversation goes
// on there from prompt to prompt, and the next morning's server has the tab on it still, in the same conversation.
void the_next_morning_still() {
    Server s("morning");
    const std::string id = s.tab_of("bo");
    s.prompt(id, "first-words");
    s.answer(id);
    {
        sync::MemoryChannelPair link;
        CHECK(s.eng->start_sync_channel(link.server_side()).ok());
        sync::WindowSync window(link.window_side());
        const auto pump = [&] {
            for (int n = 0; n < 8; ++n) {
                s.eng->pump_sync();
                CHECK(window.tick().is_ok());
            }
        };
        pump();
        CHECK(window.send_command(sync::kCmdSessionSetAccount, sync::encode_session_action_payload({id, "two"})).is_ok());
        pump();
        s.run();
        s.eng->stop_sync_channel();
    }
    if (s.snap(id).open_turn != 0) s.answer(id);    // it was asked to go on
    s.prompt(id, "second-words");
    CHECK_MSG(s.host.home() == s.home("two"), s.host.home());
    const std::string thread = s.snap(id).vendor_session_id;
    CHECK(!thread.empty());
    s.answer(id);
    s.start();
    CHECK(s.snap(id).config.account == "two" && s.snap(id).config.account_home == s.home("two"));
    s.prompt(id, "morning-words");
    CHECK_MSG(s.host.home() == s.home("two") && s.host.sent("morning-words") == 1, s.host.home());
    CHECK_MSG(s.snap(id).vendor_session_id == thread, "a fresh conversation instead of the one it had");
    s.logins_stay();
}

// Two tabs of one AI on two accounts of one kind work beside each other, each in its own account's home.
void two_tabs_beside_each_other() {
    Server s("tabs");
    const std::string main_tab = s.tab_of("bo");
    std::uint64_t sid = 0;
    CHECK(s.eng->bus().open_session("bo", sid, {}, "local", true).ok);
    drv::SessionConfig cfg = s.snap(main_tab).config;
    cfg.session_id = std::to_string(sid);
    CHECK(s.eng->drivers().create_or_update_session(cfg).is_ok());
    const std::string other = cfg.session_id;
    CHECK(s.choose(other, "two").empty());
    s.prompt(main_tab, "main-words");
    CHECK(s.host.home() == s.home("one"));
    s.prompt(other, "other-words");
    CHECK(s.host.home() == s.home("two") && s.host.home(1) == s.home("one"));
    CHECK(s.snap(main_tab).open_turn != 0 && s.snap(other).open_turn != 0);
    s.logins_stay();
}

// To Claude, whose login the vault holds, between two of its accounts, and back to Codex; an account that is not the AI's
// is refused, and so is one another AI has.
void between_kinds() {
    Server s("kinds");
    const std::string id = s.tab_of("bo");
    s.prompt(id, "first-words");
    s.answer(id);
    for (const char* account : {"sun", "moon", "two"}) {
        CHECK_MSG(s.choose(id, account).empty(), account);
        s.goes_on(id);
        s.prompt(id, std::string("words-for-") + account);
        CHECK_MSG(s.snap(id).config.account == account, s.snap(id).config.account);
        CHECK_MSG(s.host.home() == s.home(account), s.host.home());
        CHECK(s.snap(id).config.harness == (std::string(account) == "two" ? drv::Harness::Codex : drv::Harness::Claude));
        s.answer(id);
    }
    CHECK(!s.choose(id, "others").empty() && !s.choose(id, "nobodys").empty());
    CHECK(s.snap(id).config.account == "two");
    s.logins_stay();
}

// While a turn of Claude's runs the person goes to a Codex account, and types /model and /effort: they are Codex's, judged by
// what Codex offers and set for it, and Claude's own stay.
void a_setting_for_the_harness_to_come() {
    Server s("settings");
    const std::string id = s.tab_of("bo");
    s.prompt(id, "first-words");    // Codex says what it offers on this account
    s.answer(id);
    CHECK(s.choose(id, "sun").empty());
    s.goes_on(id);
    s.prompt(id, "second-words");
    CHECK(s.choose(id, "one").empty());
    CHECK(s.snap(id).config.harness == drv::Harness::Claude && s.snap(id).shown_harness() == drv::Harness::Codex);
    const auto claudes = s.snap(id).config;
    sync::MemoryChannelPair link;
    CHECK(s.eng->start_sync_channel(link.server_side()).ok());
    {
        sync::WindowSync window(link.window_side());
        const auto pump = [&] {
            for (int n = 0; n < 8; ++n) {
                s.eng->pump_sync();
                CHECK(window.tick().is_ok());
            }
        };
        pump();
        const auto type = [&](const char* words) {
            sync::SubmitPromptRequest typed;
            typed.session_id = id;
            typed.prompt = words;
            CHECK(window.send_command(sync::kCmdSessionSubmitPrompt, sync::encode_submit_prompt_payload(typed)).is_ok());
            pump();
            (void)s.eng->tick_bus();
        };
        type("/effort max");        // Claude's alone
        CHECK_MSG(s.snap(id).shown_effort().empty(), s.snap(id).shown_effort());
        type("/model opus");
        CHECK_MSG(s.snap(id).shown_model().empty(), s.snap(id).shown_model());
        type("/model gpt-5.3 medium");
        CHECK(s.snap(id).shown_model() == "gpt-5.3" && s.snap(id).shown_effort() == "medium");
        CHECK(s.snap(id).config.model == claudes.model && s.snap(id).config.effort == claudes.effort);
    }
    s.eng->stop_sync_channel();
    s.answer(id);
    CHECK(s.snap(id).config.harness == drv::Harness::Codex && s.snap(id).config.model == "gpt-5.3" && s.snap(id).config.effort == "medium");
}

// There and straight back: the driver that left the account may still be storing the login it renewed, so nothing starts on
// that login until it has gone, whoever asks for the start: another AI's message (bus_wake_sink.cpp), or the person.
void back_before_the_old_driver_has_gone() {
    for (const bool mail : {true, false}) {
        Server s(mail ? "back-mail" : "back");
        const std::string id = s.tab_of("bo");
        s.prompt(id, "first-words");
        s.answer(id);
        const std::size_t started = s.host.spawned_specs().size();
        s.move(id, "two");
        s.move(id, "one");
        CHECK(s.host.running() == 1);
        if (mail) CHECK(s.eng->drivers().start_for_message(id).is_ok());
        else CHECK(s.eng->drivers().submit_prompt(id, "second-words", nullptr, false, s.clock.now_ms()).is_ok());
        s.run(3);
        CHECK_MSG(s.host.spawned_specs().size() == started, "a second driver on a login the first may be renewing");
        CHECK(s.host.running() == 1);
        s.run();
        CHECK(s.host.spawned_specs().size() == started + 1 && s.host.home() == s.home("one"));
        if (!mail) CHECK(s.host.sent("second-words") == 1 && s.snap(id).open_turn != 0);
    }
}

// Prompted at once on the account it went to: its own driver starts there, and the one before, which may be storing a login,
// is not cut for it and keeps its seconds. Its end, when it comes, is not the new driver's.
void the_old_driver_keeps_its_seconds() {
    Server s("seconds");
    const std::string id = s.tab_of("bo");
    s.prompt(id, "first-words");
    s.answer(id);
    s.host.ignore_term = true;
    s.move(id, "two");
    CHECK(s.eng->drivers().submit_prompt(id, "second-words", nullptr, false, s.clock.now_ms()).is_ok());
    s.run(5);
    CHECK_MSG(s.host.running() == 2, "the driver of the account before was killed: " + std::to_string(s.host.running()) + " run");
    CHECK(s.host.home() == s.home("two") && s.snap(id).open_turn != 0);
    s.run(60);      // past its seconds: it is ended, and the new one goes on
    CHECK(s.host.running() == 1 && s.snap(id).open_turn != 0 && s.snap(id).driver_alive && s.snap(id).durable_live);
    // Another tab of the AI's on the account that was left waits for it too.
    s.answer(id);
    s.move(id, "one");
    std::uint64_t sid = 0;
    CHECK(s.eng->bus().open_session("bo", sid, {}, "local", true).ok);
    drv::SessionConfig cfg = s.snap(id).config;
    cfg.session_id = std::to_string(sid);
    CHECK(s.eng->drivers().create_or_update_session(cfg).is_ok());
    s.move(cfg.session_id, "two");
    const std::size_t started = s.host.spawned_specs().size();
    CHECK(s.eng->drivers().submit_prompt(cfg.session_id, "other-words", nullptr, false, s.clock.now_ms()).is_ok());
    s.run(5);
    CHECK(s.host.spawned_specs().size() == started && s.host.sent("other-words") == 0);
    s.run(60);
    CHECK(s.host.spawned_specs().size() == started + 1 && s.host.sent("other-words") == 1 && s.host.home() == s.home("two"));
}

// The account is known to be out: the person's prompt goes all the same, as the check, also when it was given while the
// driver of the account before still ended.
void the_persons_prompt_is_the_check() {
    Server s("check");
    const std::string id = s.tab_of("bo");
    s.prompt(id, "first-words");
    s.answer(id);
    CHECK(drv::CreditsBook::record_out(s.eng->store(), "one", s.clock.now_ms() / 1000 + 86'400).is_ok());
    s.move(id, "two");
    s.move(id, "one");
    CHECK(s.host.running() == 1);
    CHECK(s.eng->drivers().submit_prompt(id, "second-words", nullptr, false, s.clock.now_ms()).is_ok());
    s.run();
    CHECK_MSG(s.host.sent("second-words") == 1, "it waits for the reset");
}

// The first account is taken from the AI: its home is set aside once, with its login, and the conversation the AI has on its
// second account, in the home beside it, goes on. Given back, it signs in again.
void the_first_account_leaves() {
    Server s("leaves");
    const std::string id = s.tab_of("bo");
    CHECK(s.choose(id, "two").empty());
    s.prompt(id, "first-words");
    const std::string thread = s.snap(id).vendor_session_id;
    CHECK(!thread.empty());
    s.answer(id);
    s.accounts_of_bo(R"(["two","sun"])");
    for (int i = 0; i < 3; ++i) {
        s.start();
        CHECK_MSG(s.snap(id).vendor_session_id == thread, "the second account's conversation is let go");
        CHECK(s.snap(id).config.account == "two" && s.snap(id).config.account_home == s.home("two"));
        CHECK_MSG(s.set_aside() == 1, std::to_string(s.set_aside()) + " set aside");
        CHECK(read(s.base / Server::login("two")) == "of-two" && !fs::exists(s.base / Server::login("one")));
    }
    s.accounts_of_bo(R"(["one","two","sun"])");
    s.start();
    CHECK(s.snap(id).config.account_home == s.home("two") && s.set_aside() == 1);
    CHECK(s.choose(id, "one").empty());
    CHECK(s.snap(id).config.account == "one" && s.snap(id).config.account_home != s.home("two"));
}

// A stopped AI goes to the account and stays stopped, with another AI's message kept for it.
void a_stopped_ai_stays_stopped() {
    Server s("stopped");
    const std::string id = s.tab_of("bo");
    s.prompt(id, "first-words");
    s.answer(id);
    CHECK(s.eng->drivers().blank_slate(id, nullptr).is_ok());
    CHECK(s.eng->drivers().submit_prompt(id, "mail-words", nullptr, true, s.clock.now_ms()).is_ok());
    const std::size_t started = s.host.spawned_specs().size();
    CHECK(s.choose(id, "two").empty());
    s.run();
    CHECK(s.snap(id).config.account == "two" && s.snap(id).open_turn == 0 && s.snap(id).stopped_by_person);
    CHECK(s.host.spawned_specs().size() == started && s.snap(id).queue.size() == 1);
}

}  // namespace

int main() {
    between_two_of_one_kind();
    a_turn_is_not_cut();
    the_windows_account_command();
    the_next_morning_still();
    two_tabs_beside_each_other();
    between_kinds();
    a_setting_for_the_harness_to_come();
    a_stopped_ai_stays_stopped();
    the_first_account_leaves();
    back_before_the_old_driver_has_gone();
    the_persons_prompt_is_the_check();
    the_old_driver_keeps_its_seconds();
    return check::finish("engine_account_switch_test");
}
