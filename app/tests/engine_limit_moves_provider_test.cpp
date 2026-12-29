// A session at a usage limit goes on with another provider, or on a second account of the same one, through the whole
// engine (app/engine/limit_moves.cpp over app/drivers/limit_moves.cpp and session_account.cpp): Claude to Codex and back,
// two Codex accounts, two Antigravity accounts, an account with no login here, and an account that is gone back to while
// the driver that left it still ends. Each stand-in refuses as its vendor does. Made-up names and logins, no process,
// everything under the test's own directory.
#include "app/drivers/json.h"
#include "app/engine/engine.h"
#include "app/engine/secret_service.h"
#include "app/outbound/tests/check.h"
#include "app/store/fs.h"
#include "claude_token_fixture.h"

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
using Waits = drv::SessionSnapshot::Limit::Waits;

constexpr std::uint64_t kStartMs = 1'800'000'000'000ULL;
constexpr std::string_view kUnfinished = "Continue the unfinished request below";
constexpr std::string_view kSummary = "continues in a fresh harness session";
std::string g_repo;     // for scripts/

class Host final : public drv::MockProcessHost {
public:
    std::vector<std::string> lines;
    std::string agy_prompt;     // the id of the prompt Antigravity was given last
    std::string grok_billing = R"({"subscription_tier":"SuperGrok"})";    // what Grok says of the account, asked at a start and after a refusal
    int conversations = 0;
    int turns = 0;
    const std::thread::id loop = std::this_thread::get_id();
    Host() {
        set_reply_handler([this](std::string_view line) -> std::vector<std::string> {
            lines.emplace_back(line);
            drv::JsonValue doc;
            if (!drv::parse_json(line, doc).is_ok() || doc.get("id") == nullptr) return {};
            const std::string method = doc.get_str("method").value_or("");
            if (method.empty()) return {};
            const std::string id = doc.get("id")->dump();
            std::string result = "{}";
            if (method == "initialize") result = R"({"protocolVersion":1,"agentCapabilities":{}})";
            else if (method == "account/read") result = R"({"account":{"type":"chatgpt","planType":"plus"}})";
            else if (method == "thread/start") result = "{\"thread\":{\"id\":\"thread-" + std::to_string(++conversations) + "\"}}";
            else if (method == "turn/start") result = "{\"turn\":{\"id\":\"t-" + std::to_string(++turns) + "\"}}";
            else if (method == "session/new") result = "{\"sessionId\":\"agy-" + std::to_string(++conversations) + "\"}";
            else if (method == "_x.ai/billing") result = grok_billing;
            else if (method == "session/prompt") {
                agy_prompt = id;
                return {};      // answered when the turn ends
            }
            return {R"({"jsonrpc":"2.0","id":)" + id + ",\"result\":" + result + "}"};
        });
    }
    // A look at an account's usage asks from a thread of its own (vendor_usage.h): it is no driver.
    drv::Status spawn(const drv::HarnessLaunchSpec& spec, const std::vector<int>& fds,
                      std::unique_ptr<drv::ProcessHandle>& out) override {
        if (std::this_thread::get_id() != loop) return drv::Status::refused("no look here");
        return MockProcessHost::spawn(spec, fds, out);
    }
    std::size_t sent(std::string_view words) const {
        std::size_t n = 0;
        for (const auto& l : lines) n += l.find(words) != std::string::npos ? 1u : 0u;
        return n;
    }
    std::string last_with(std::string_view words) const {
        for (auto it = lines.rbegin(); it != lines.rend(); ++it) if (it->find(words) != std::string::npos) return *it;
        return {};
    }
    std::string home() const {      // of the driver started last
        if (spawned_specs().empty()) return {};
        const auto& env = spawned_specs().back().env;
        const auto at = env.find("HOME");
        return at == env.end() ? std::string() : at->second;
    }
};

struct Account {
    std::string name, provider;
    bool login = true;
};

struct Server {
    fs::path base;
    std::vector<Account> accounts;
    std::unique_ptr<Host> host;
    bus::ManualClock clock{kStartMs};
    store::MemFs disk;      // the store's: thousands of commits, none of which has to reach a real disk
    std::unique_ptr<engine::UnifiedServerEngine> eng;
    std::string tab;

    // bo has the accounts, in this order, and starts on the first, whose home is the AI's first one for its provider. Every
    // other account has a home of its own beside it (tab_start.h home_of_account), one of another provider too.
    Server(const std::string& name, std::vector<Account> its) : base(fs::absolute("provider-" + name)), accounts(std::move(its)) {
        fs::remove_all(base);
        for (const char* p : {"claude", "codex", "nexus-wall-exec"}) {
            put(std::string("bin/") + p, "#!/bin/sh\nexit 0\n");
            fs::permissions(base / "bin" / p, fs::perms::owner_all);
        }
        const auto at = [&](const char* p) { return std::string("\"") + p + "\":\"" + (base / "bin" / p).generic_string() + "\""; };
        put("nexus-config/driver-launch.json",
            "{\"version\":1,\"binaries\":{" + at("claude") + "," + at("codex") +
                ",\"antigravity\":\"/bin/sh\",\"grok\":\"/bin/sh\"}}");     // walled, the admin's too: a program its wall can read
        std::string known, linked;
        for (const auto& a : accounts) {
            known += (known.empty() ? "" : ",") + std::string("{\"name\":\"") + a.name + "\",\"provider\":\"" + a.provider +
                     "\",\"billing\":\"subscription\"}";
            linked += (linked.empty() ? "\"" : ",\"") + a.name + "\"";
            if (a.login && a.provider != "claude") put(login(a.name), "of-" + a.name);
        }
        put("nexus-config/accounts.json", "{\"version\":3,\"owner\":\"pat\",\"accounts\":[" + known + "]}");
        put("nexus-config/ais.json", "{\"version\":2,\"ais\":[{\"name\":\"bo\",\"accounts\":[" + linked + "],\"admin\":true}]}");
        test::store_claude_fixture_tokens(base / "nexus-config");
        open();
        tab = eng->drivers().session_ids().front();
    }
    ~Server() {
        if (eng) eng->close();
        std::error_code ec;
        fs::remove_all(base, ec);
    }
    const Account& known(const std::string& account) const {
        for (const auto& a : accounts) if (a.name == account) return a;
        CHECK_MSG(false, account);
        return accounts.front();
    }
    std::string home_below(const std::string& account) const {
        const std::string provider = known(account).provider;
        if (provider == "claude" || account == accounts.front().name) return "harness/" + provider + "/bo";
        return "harness-accounts/" + provider + "/bo/" + account;
    }
    std::string home(const std::string& account) const { return (base / home_below(account)).string(); }
    std::string login(const std::string& account) const {
        const std::string provider = known(account).provider;
        return home_below(account) + (provider == "codex" ? "/.codex/auth.json" : provider == "grok" ? "/.grok/auth.json" : "/.gemini/antigravity-cli/antigravity-oauth-token");
    }
    void put(const std::string& rel, const std::string& text) {
        fs::create_directories((base / rel).parent_path());
        for (fs::path p = (base / rel).parent_path(); p != base; p = p.parent_path()) fs::permissions(p, fs::perms::owner_all);
        std::ofstream(base / rel) << text;
        fs::permissions(base / rel, fs::perms::owner_read | fs::perms::owner_write);
    }
    void logins_stay() const {
        for (const auto& a : accounts) {
            if (a.provider == "claude") continue;
            std::ifstream in(base / login(a.name));
            const std::string text{std::istreambuf_iterator<char>(in), {}};
            CHECK_MSG(text == (a.login ? "of-" + a.name : std::string()), a.name + ": " + text);
        }
    }
    void open() {
        if (eng) eng->close();
        eng.reset();
        host = std::make_unique<Host>();
        engine::EngineConfig cfg;
        cfg.state_dir = base.string();
        cfg.game_dir = g_repo;
        cfg.driver_process_host_override = host.get();
        cfg.clock_override = &clock;
        cfg.store_fs_override = &disk;
        cfg.wall_exec_bin = (base / "bin/nexus-wall-exec").string();
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        const auto st = eng->open();
        CHECK_MSG(st.ok(), st.what);
    }
    const drv::SessionSnapshot& snap() { return *eng->drivers().session(tab); }
    void tick(int times = 30) {
        while (times-- > 0) {
            clock.advance(10);
            (void)eng->tick_bus();
        }
    }
    void send(const std::string& words) {
        CHECK(eng->drivers().submit_prompt(tab, words, nullptr, false, clock.now_ms()).is_ok());
        tick();
    }
    void choose(const std::string& account) {       // the person's own switch, by the sign-in card
        eng->secrets()->hub().report_signed_in(account, true);
        signin::PrivateAction a;
        a.kind = signin::PrivateActionKind::SignInClaim;
        a.session = std::stoull(tab);
        a.account = account;
        const std::string why = eng->secrets()->hub().act("window", a);
        CHECK_MSG(why.empty(), why);
    }
    void codex_turn_ends(const std::string& how) {
        host->enqueue_stdout_all(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"threadId":")" + snap().vendor_session_id +
                                 "\",\"turn\":{\"id\":\"t-" + std::to_string(host->turns) + "\"," + how + "}}}");
    }
    // The open turn is refused for the account's limit, as its vendor says it; reset_s 0: it does not say when it is over.
    void limit(std::uint64_t reset_s = 0) {
        const auto harness = snap().config.harness;
        if (harness == drv::Harness::Claude) {
            host->enqueue_stdout_all(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"five_hour")" +
                                     (reset_s ? ",\"resetsAt\":" + std::to_string(reset_s) : std::string()) + "}}");
            host->enqueue_stdout_all(R"({"type":"result","subtype":"success","is_error":true,"result":"limit reached","session_id":"v"})");
        } else if (harness == drv::Harness::Codex) {
            if (reset_s != 0) {
                host->enqueue_stdout_all(R"({"method":"account/rateLimits/updated","params":{"rateLimits":{"limitId":"codex","primary":)"
                                         R"({"windowDurationMins":300,"usedPercent":100,"resetsAt":)" + std::to_string(reset_s) + "}}}}");
            }
            codex_turn_ends(R"("status":"failed","error":{"message":"You've hit your usage limit.","codexErrorInfo":"usageLimitExceeded"})");
        } else {
            host->enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + host->agy_prompt +
                                     R"(,"error":{"code":-32000,"message":"Individual quota reached. Please upgrade your subscription to increase your limits."}})");
        }
        tick();
    }
    void answer() {
        const auto harness = snap().config.harness;
        if (harness == drv::Harness::Claude)
            host->enqueue_stdout_all(R"({"type":"result","subtype":"success","is_error":false,"result":"x","session_id":"v"})");
        else if (harness == drv::Harness::Codex)
            codex_turn_ends(R"("status":"completed")");
        else
            host->enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + host->agy_prompt + R"(,"result":{"stopReason":"end_turn"}})");
        tick();
    }
    // The session is on `account`, in its home, with its turn open.
    void works_on(const std::string& account, const std::string& where) {
        CHECK_MSG(snap().config.account == account && snap().open_turn != 0,
                  where + ": on " + snap().config.account + ", turn " + std::to_string(snap().open_turn) + ", " + snap().last_error_message);
        CHECK_MSG(snap().config.account_home == home(account), where + ": " + snap().config.account_home);
        if (known(account).provider != "claude") CHECK_MSG(host->home() == home(account), where + ": " + host->home());
    }
    // It waits at the limit, its request first.
    void left(const std::string& account, const std::string& words, const std::string& where) {
        CHECK_MSG(snap().config.account == account && snap().open_turn == 0 && snap().limit.waits == Waits::Left, where);
        CHECK_MSG(!snap().queue.empty() && snap().queue.front().text == words && snap().queue.front().unfinished, where);
    }
};

// Out of Claude the request goes on with Codex, once, told what was said, on Codex's own model; out of that too it waits;
// and when Claude's reset has passed the person's next prompt is what brings it back there.
void claude_to_codex_and_back() {
    Server s("kinds", {{"a", "claude"}, {"c", "codex"}});
    auto cfg = s.snap().config;
    cfg.model = "opus";
    cfg.effort = "high";
    CHECK(s.eng->drivers().create_or_update_session(cfg).is_ok());
    s.send("words-zero");
    s.answer();
    s.send("words-one");
    s.works_on("a", "at first");
    s.limit(kStartMs / 1000 + 3600);
    s.works_on("c", "out of Claude");
    CHECK(s.snap().config.harness == drv::Harness::Codex && s.snap().config.model.empty() && s.snap().config.effort.empty());
    CHECK_MSG(s.host->sent(kUnfinished) == 1, std::to_string(s.host->sent(kUnfinished)));
    const std::string line = s.host->last_with(kUnfinished);
    CHECK_MSG(line.find(kSummary) != std::string::npos && line.find("words-zero") != std::string::npos, line);
    CHECK_MSG(line.find("words-one", line.find(kUnfinished)) != std::string::npos, line);

    s.limit(kStartMs / 1000 + 7200);
    s.left("c", "words-one", "both out");
    s.tick(100);
    CHECK(s.host->sent(kUnfinished) == 1);

    s.clock.advance(3'700'000);     // Claude is back, Codex not
    s.tick();
    s.left("c", "words-one", "another account's reset alone moves nothing");
    s.send("words-two");
    s.works_on("c", "the person's prompt is the check");
    s.limit(kStartMs / 1000 + 7200);
    s.works_on("a", "back to Claude");
    CHECK(s.snap().config.harness == drv::Harness::Claude && s.snap().config.model.empty());
    CHECK_MSG(s.host->sent(kUnfinished) == 3, std::to_string(s.host->sent(kUnfinished)));
    CHECK(s.host->last_with(kUnfinished).find(kSummary) != std::string::npos);
    s.answer();
    CHECK(s.snap().open_turn != 0);     // the second prompt, in its turn
    s.answer();
    CHECK(s.snap().open_turn == 0 && s.snap().queue.empty() && s.snap().limit.idle());
    CHECK(s.host->sent(kUnfinished) == 3);
    s.logins_stay();
}

// Two accounts of one provider, each in the home of its own: the request goes to the second, once, in a conversation of its
// own, on the same model; both out, it waits.
void two_of_one_provider(const std::string& provider) {
    Server s("two-" + provider, {{"one", provider}, {"two", provider}});
    s.send("words-one");
    s.works_on("one", provider);
    const std::string conversation = s.snap().vendor_session_id;
    s.limit();
    s.works_on("two", provider + ", the first out");
    CHECK_MSG(s.host->sent(kUnfinished) == 1, provider + ": " + std::to_string(s.host->sent(kUnfinished)));
    CHECK_MSG(!s.snap().vendor_session_id.empty() && s.snap().vendor_session_id != conversation, s.snap().vendor_session_id);
    s.limit();
    s.left("two", "words-one", provider + ", both out");
    s.tick(100);
    CHECK(s.host->sent(kUnfinished) == 1);
    s.logins_stay();
}

// The limits Grok and Antigravity tell in ways of their own, each of which moves the request as an error does: the quota
// notice that Antigravity gives as its answer, a limit in Grok's completion, and Grok's bare "Internal error" when its
// billing says that the credits are used up.
void limits_told_in_their_own_ways() {
    const auto moves = [](const std::string& where, const std::string& provider, const std::function<void(Server&)>& refused) {
        Server s("own-" + where, {{"one", provider}, {"two", provider}});
        s.send("words-one");
        s.works_on("one", where);
        refused(s);
        s.tick();
        s.works_on("two", where);
        CHECK_MSG(s.host->sent(kUnfinished) == 1, where + ": " + std::to_string(s.host->sent(kUnfinished)));
        for (const auto& t : s.snap().transcript) {
            CHECK_MSG(t.kind != drv::SessionSnapshot::TranscriptItem::Kind::AiText, where + ": the refusal is shown as the AI's words: " + t.text);
        }
        s.logins_stay();
    };
    const auto answers = [](Server& s, const std::string& what) {
        s.host->enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + s.host->agy_prompt + "," + what + "}");
    };
    moves("notice", "antigravity", [&](Server& s) {
        s.host->enqueue_stdout_all(R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":")" + s.snap().vendor_session_id +
                                   R"(","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Individual quota reached. )"
                                   R"(Please upgrade your subscription to increase your limits. Resets in 1h29m53s."}}}})");
        answers(s, R"("result":{"stopReason":"end_turn"})");
    });
    moves("completion", "grok", [&](Server& s) {
        answers(s, R"("result":{"stopReason":"cancelled","_meta":{"errorKind":"usage_limit_reached"}})");
    });
    moves("billing", "grok", [&](Server& s) {
        s.host->grok_billing = R"({"on_demand_enabled":false,"subscription_tier":"SuperGrok","config":{"creditUsagePercent":100,)"
                               R"("currentPeriod":{"start":"2027-01-15T00:00:00Z","end":"2027-01-22T00:00:00Z"}}})";
        answers(s, R"("error":{"code":-32603,"message":"Internal error"})");
    });
}

// An account with no login in its home is passed over; with no other there is nothing to go to, and its home stays empty.
void no_login_no_move() {
    {
        Server s("no-login", {{"one", "codex"}, {"two", "codex", false}});
        s.send("words-one");
        s.limit();
        s.left("one", "words-one", "only one that is not signed in");
        CHECK(s.host->sent(kUnfinished) == 0);
        s.logins_stay();
    }
    Server s("passed-over", {{"a", "claude"}, {"one", "codex", false}, {"two", "codex"}, {"g", "antigravity"}});
    s.send("words-one");
    s.limit();
    s.works_on("two", "over the one that is not signed in");
    s.limit();
    s.works_on("g", "to the third provider");
    CHECK(s.snap().config.harness == drv::Harness::Antigravity && s.host->sent(kUnfinished) == 2);
    s.logins_stay();
}

// The request is held for the driver that left the account a moment ago: first in the queue, nothing sent and nothing
// started. `sent` and `started` are the counts from before.
void held(Server& s, const std::string& words, std::size_t sent, std::size_t started, const std::string& where) {
    CHECK_MSG(s.snap().config.account == "one" && s.snap().open_turn == 0, where + ": on " + s.snap().config.account);
    CHECK_MSG(s.snap().queue.size() == 1 && s.snap().queue.front().text == words && s.snap().queue.front().unfinished, where);
    CHECK_MSG(s.host->spawned_specs().size() == started && s.host->sent(kUnfinished) == sent, where + ": a second driver on one login");
}

void all_done(Server& s, const std::string& where) {
    s.answer();
    CHECK_MSG(s.snap().open_turn == 0 && s.snap().queue.empty() && s.snap().limit.idle(), where);
    s.logins_stay();
}

// Back on an account whose last driver still ends, by the person's choice: the request waits first in the queue, no second
// driver starts on that login, and it goes once when the first has gone, or once with the next server.
void back_while_the_old_driver_ends() {
    for (const bool restart : {false, true}) {
        const std::string where = restart ? "restart" : "person";
        Server s("back-" + where, {{"one", "codex"}, {"two", "codex"}});
        s.host->ignore_term = true;     // it takes all its seconds
        s.send("words-one");
        s.limit(kStartMs / 1000 + 1);
        s.works_on("two", where);
        CHECK_MSG(s.host->running() == 2, where + ": the driver that left still runs");
        const std::size_t started = s.host->spawned_specs().size(), sent = s.host->sent(kUnfinished);
        s.limit();
        s.left("two", "words-one", where);
        s.choose("one");
        s.tick();
        CHECK_MSG(s.eng->drivers().session(s.tab)->account_pinned, where + ": an account the person named is stayed on");
        held(s, "words-one", sent, started, where);
        if (restart) {
            s.open();
            s.tick(60);
            s.works_on("one", where);
            CHECK_MSG(s.host->sent(kUnfinished) == 1, where + ": " + std::to_string(s.host->sent(kUnfinished)));
        } else {
            s.tick(500);
            s.works_on("one", where);
            CHECK_MSG(s.host->spawned_specs().size() == started + 1 && s.host->sent(kUnfinished) == sent + 1,
                      where + ": sent " + std::to_string(s.host->sent(kUnfinished) - sent) + " times");
        }
        all_done(s, where);
    }
}

// An account that said when its limit is over is out until then and no longer (v1 Hub::nextSubscription, knownOut): the five
// minutes are for one that did not say. Here it is back within a second, so the next request refused on the second account
// goes to it, and waits there for the driver that left it.
void back_as_soon_as_its_reset() {
    const std::string where = "server";
    Server s("back-server", {{"one", "codex"}, {"two", "codex"}});
    s.host->ignore_term = true;
    s.send("words-one");
    s.limit(kStartMs / 1000 + 1);
    s.works_on("two", where);
    s.answer();
    s.clock.advance(600);       // past the reset, and the first driver still ends
    s.send("words-two");
    s.works_on("two", where);
    const std::size_t started = s.host->spawned_specs().size(), sent = s.host->sent(kUnfinished);
    s.limit();
    held(s, "words-two", sent, started, where);
    s.tick(500);
    s.works_on("one", where);
    CHECK_MSG(s.host->sent(kUnfinished) == sent + 1, where + ": sent " + std::to_string(s.host->sent(kUnfinished) - sent) + " times");
    all_done(s, where);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    g_repo = argv[1];
    claude_to_codex_and_back();
    two_of_one_provider("codex");
    two_of_one_provider("antigravity");
    limits_told_in_their_own_ways();
    no_login_no_move();
    back_while_the_old_driver_ends();
    back_as_soon_as_its_reset();
    return check::finish("engine_limit_moves_provider_test");
}
