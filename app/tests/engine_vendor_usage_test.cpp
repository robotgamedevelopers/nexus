// A person's look at what a Codex or an Antigravity account has used (app/engine/vendor_usage.h), through the real engine:
// /usage in an idle conversation to the one card. Made-up tokens, a stand-in process host and Cloud Code, the job
// coordinator's manual executor: no socket, no thread, no real program. POSIX only (the token's file).
#include "app/drivers/json.h"
#include "app/engine/async_jobs.h"
#include "app/engine/engine.h"
#include "app/engine/vendor_usage.h"
#include "app/outbound/tests/check.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <random>
#include <set>

namespace {

namespace fs = std::filesystem;
namespace drv = nexus::app::drivers;
namespace engine = nexus::app::engine;
namespace bus = nexus::app::bus;
namespace store = nexus::app::store;
namespace sync = nexus::app::sync;
namespace vault = nexus::app::vault;
using Shown = std::vector<std::string>;

constexpr std::uint64_t kNow = 1'800'000'000'000ULL;
constexpr std::uint64_t kHour = 3600ULL * 1000;

class Clock final : public bus::Clock {
public:
    std::uint64_t now = kNow;
    std::uint64_t now_ms() const override { return now; }
};

// A harness's program: each request it was given, by its method, and what it answers.
class Host final : public drv::MockProcessHost {
public:
    std::vector<std::string> asked;
    std::function<std::string(const std::string& method)> answers;      // a result object; empty: no answer
    Host() {
        set_reply_handler([this](std::string_view line) -> std::vector<std::string> {
            drv::JsonValue doc;
            if (!drv::parse_json(line, doc).is_ok()) return {};
            const std::string method = doc.get_str("method").value_or("");
            asked.push_back(method);
            const std::string said = answers && doc.get("id") != nullptr ? answers(method) : std::string();
            if (said.empty()) return {};
            // A notice of its own first, and an answer to nobody: neither is the answer.
            return {R"({"jsonrpc":"2.0","method":"account/updated","params":{}})", R"({"jsonrpc":"2.0","id":999,"result":{}})",
                    "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(doc.get_i64("id").value_or(0)) + ",\"result\":" + said + "}"};
        });
    }
};

class Cloud final : public engine::CloudCodeEndpoint {
public:
    std::vector<std::pair<std::string, std::string>> posts;     // the path and the token
    std::set<std::string> refused;                              // the tokens answered 401
    int status = 200;
    std::string quota;
    std::string error = "{}";
    Answer post(const std::string& path, const vault::SecretBytes& token, const std::string& body,
                const std::atomic<bool>&) override {
        posts.emplace_back(path, std::string(token.view_utf8()));
        if (refused.count(posts.back().second) != 0) return {401, "{}", {}};
        if (status != 200) return {status, error, {}};
        if (path == "/v1internal:loadCodeAssist") return {200, R"({"cloudaicompanionProject":"proj-1"})", {}};
        CHECK(path == "/v1internal:retrieveUserQuota" && body == R"({"project":"proj-1"})");
        return {200, quota, {}};
    }
};

struct Rig {
    fs::path base;
    fs::path binary;
    Clock clock;
    Host host;
    std::shared_ptr<Cloud> cloud = std::make_shared<Cloud>();
    std::unique_ptr<engine::UnifiedServerEngine> eng;
    drv::Harness harness;
    std::string home;
    int prompts = 0;

    explicit Rig(drv::Harness which) : harness(which) {
        const std::string name(drv::harness_name(which));
        base = fs::temp_directory_path() / ("nexus-vendor-usage-" + std::to_string(std::random_device{}()));
        fs::create_directories(base / "nexus-config");
        fs::create_directories(base / "bin");
        put("nexus-config/accounts.json", R"({"version":3,"owner":"pat","accounts":[{"name":"work","provider":")" + name +
                                              R"(","billing":"subscription"}]})");
        put("nexus-config/ais.json", R"({"version":2,"ais":[{"name":"boss","accounts":["work"],"admin":true},{"name":"emma","accounts":["work"]}]})");
        binary = fs::path(base.string() + "-vendor") / "vendor";    // outside the server's own directory, as a real one is
        fs::create_directories(binary.parent_path());
        for (const fs::path& p : {binary, base / "bin/nexus-wall-exec"}) {
            std::ofstream(p) << "#!/bin/sh\nexit 0\n";
            fs::permissions(p, fs::perms::owner_all);
        }
        home = (base / "harness" / name / "emma").string();
        fs::create_directories(home);
        fs::permissions(home, fs::perms::owner_all);
        if (which == drv::Harness::Codex) login(".codex/auth.json", "{}");
        else token("made-up-live", "2099-01-01T00:00:00.123456789Z");
        engine::EngineConfig cfg;
        cfg.state_dir = base.string();
        cfg.repo_root = NEXUS_TEST_REPO_ROOT;
        cfg.driver_process_host_override = &host;
        cfg.clock_override = &clock;
        cfg.async_jobs_manual_executor = true;
        cfg.wall_exec_bin = (base / "bin/nexus-wall-exec").string();
        cfg.cloud_code_endpoint_override = cloud;
        cfg.allow_window_prompt = [](const std::string&, const std::string&) { return true; };
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        const auto st = eng->open();
        CHECK_MSG(st.ok(), st.what);
        session("7");
        session("8");
    }
    ~Rig() {
        if (eng) eng->close();
        std::error_code ec;
        fs::remove_all(base, ec);
        fs::remove_all(binary.parent_path(), ec);
    }
    void put(const char* rel, const std::string& text) { std::ofstream(base / rel) << text; }
    void login(const std::string& rel, const std::string& text) {
        const fs::path path = fs::path(home) / rel;
        fs::create_directories(path.parent_path());
        std::ofstream(path) << text;
        fs::permissions(path, fs::perms::owner_read | fs::perms::owner_write);
    }
    void token(const std::string& value, const std::string& expiry) {
        login(".gemini/antigravity-cli/antigravity-oauth-token",
              R"({"token":{"access_token":")" + value + R"(","refresh_token":"made-up-refresh","expiry":")" + expiry + "\"}}");
    }
    void session(const std::string& id) {
        drv::SessionConfig cfg;
        cfg.session_id = id;
        cfg.ai_name = "emma";
        cfg.harness = harness;
        cfg.account = "work";
        cfg.binary = binary.string();
        cfg.account_home = home;
        cfg.project_dir = (base / "work/emma").string();
        fs::create_directories(cfg.project_dir);
        const auto st = eng->drivers().create_or_update_session(cfg);
        CHECK_MSG(st.is_ok(), st.message());
    }
    void ask(const std::string& session = "7") {
        sync::SyncCommand cmd;
        cmd.name = sync::kCmdSessionSubmitPrompt;
        cmd.client_id = "window";
        cmd.client_epoch = 1;
        cmd.cmd_seq = static_cast<std::uint64_t>(++prompts);
        std::string id;
        CHECK(eng->store().transact([&](store::Transaction& tx) {
            return sync::enqueue_prompt_in_tx(tx, cmd, {session, "/usage"}, id);
        }).is_ok());
    }
    // One look of the loop, and any lookup it started, to its end: how many.
    int look(std::uint64_t later = 0) {
        clock.now += later;
        (void)eng->tick_bus();
        int ran = 0;
        while (eng->shared_async_jobs()->run_next_manual_work()) ++ran;
        (void)eng->drain_async_completions();
        return ran;
    }
    Shown shown(const std::string& session = "7") {
        Shown out;
        for (const auto& item : eng->drivers().session(session)->transcript) out.push_back(item.text);
        return out;
    }
    std::size_t started() const { return host.spawned_specs().size(); }
};

std::string card(int percent) { return "**Usage**\nUsage " + std::to_string(percent) + "% used"; }

void codex_says(Rig& r, int weekly, int five_hours, const std::string& account = R"({"type":"chatgpt","planType":"pro"})") {
    r.host.answers = [=](const std::string& method) -> std::string {
        if (method == "initialize") return "{}";
        if (method == "account/read") return "{\"account\":" + account + "}";
        CHECK(method == "account/rateLimits/read");
        return R"({"rateLimitsByLimitId":{"codex":{"limitId":"codex","primary":{"usedPercent":)" + std::to_string(five_hours) +
               R"(,"windowDurationMins":300},"secondary":{"usedPercent":)" + std::to_string(weekly) +
               R"(,"windowDurationMins":10080}}}})";
    };
}

// /usage in an idle conversation: Codex's program, started for it alone and ended, and one card. An old reading waits.
void codex_is_looked_up() {
    Rig r(drv::Harness::Codex);
    codex_says(r, 0, 0);
    CHECK(r.look(24 * kHour) == 0 && r.started() == 0);     // nobody asks
    r.ask();
    CHECK(r.look() == 1);
    CHECK((r.host.asked == std::vector<std::string>{"initialize", "initialized", "account/read", "account/rateLimits/read"}));
    CHECK(r.started() == 1 && r.host.running() == 0 && !r.eng->drivers().session("7")->driver_alive);
    CHECK((r.shown() == Shown{card(0)}));
    r.ask();
    CHECK(r.look(60000) == 0 && (r.shown() == Shown{card(0), card(0)}));    // within five minutes

    codex_says(r, 19, 42);
    r.clock.now += 3 * kHour;
    r.ask();
    r.ask("8");
    (void)r.eng->tick_bus();
    CHECK(r.shown().size() == 2 && r.shown("8").empty());
    CHECK(r.look() == 1);
    CHECK((r.shown() == Shown{card(0), card(0), card(42)}) && (r.shown("8") == Shown{card(42)}));
    CHECK(r.started() == 2);
}

void codex_that_fails_draws_nothing_new() {
    for (const char* account : {R"({"type":"apiKey"})", R"({"type":"chatgpt","planType":"free"})", "null"}) {
        Rig r(drv::Harness::Codex);
        codex_says(r, 19, 42, account);
        r.ask();
        CHECK(r.look() == 1 && r.shown().empty() && r.host.running() == 0);
        CHECK(r.host.asked.back() == "account/read");
        codex_says(r, 19, 42);
        r.ask();
        CHECK(r.look() == 0 && r.shown().empty());          // the five minutes hold for a failed one
        r.ask();
        CHECK(r.look(5 * 60000) == 1 && (r.shown() == Shown{card(42)}));
    }
    {   // No login: nothing is started.
        Rig r(drv::Harness::Codex);
        codex_says(r, 19, 42);
        fs::remove(fs::path(r.home) / ".codex/auth.json");
        r.ask();
        CHECK(r.look() == 0 && r.shown().empty() && r.started() == 0);
    }
}

const char* const kQuota = R"({"buckets":[{"modelId":"gemini-4-carbon","remainingFraction":0.8,"resetTime":"2027-01-20T00:00:00Z"},
    {"modelId":"gemini-4-carbon","remainingFraction":0.75},{"modelId":"claude-opus-5-5","remainingFraction":0.59},
    {"modelId":"off","remainingFraction":0,"disabled":true}]})";

// Antigravity: Google is asked with the login its program keeps. One that has ended is renewed by the program, once.
void antigravity_is_looked_up() {
    {
        Rig r(drv::Harness::Antigravity);
        r.cloud->quota = kQuota;
        CHECK(r.look(24 * kHour) == 0 && r.cloud->posts.empty());
        r.ask();
        CHECK(r.look() == 1 && (r.shown() == Shown{card(41)}));
        CHECK(r.cloud->posts.size() == 2 && r.cloud->posts[1].second == "made-up-live" && r.started() == 0);
    }
    for (const bool refused : {false, true}) {     // its end has come, or Google refuses it
        Rig r(drv::Harness::Antigravity);
        r.cloud->quota = kQuota;
        r.token("made-up-old", refused ? "2099-01-01T00:00:00Z" : "2020-01-01T00:00:00Z");
        r.cloud->refused = {"made-up-old"};
        r.host.answers = [&](const std::string& method) -> std::string {
            if (method == "session/new") r.token("made-up-new", "2099-01-01T00:00:00Z");
            return "{}";
        };
        r.ask();
        CHECK(r.look() == 1 && (r.shown() == Shown{card(41)}));
        CHECK((r.host.asked == std::vector<std::string>{"initialize", "session/new"}));
        CHECK(r.started() == 1 && r.host.running() == 0 && r.cloud->posts.back().second == "made-up-new");
        CHECK(r.cloud->posts.size() == (refused ? 3u : 2u));
    }
    {   // Renewed, and refused all the same: once.
        Rig r(drv::Harness::Antigravity);
        r.host.answers = [](const std::string&) { return std::string("{}"); };
        r.cloud->refused = {"made-up-live"};
        r.ask();
        CHECK(r.look() == 1 && r.shown().empty() && r.started() == 1 && r.cloud->posts.size() == 2);
    }
    {   // Google wants the account verified: a new token would be refused the same way.
        Rig r(drv::Harness::Antigravity);
        r.cloud->status = 403;
        r.cloud->error = R"({"error":{"details":[{"reason":"VALIDATION_REQUIRED"}]}})";
        r.ask();
        CHECK(r.look() == 1 && r.shown().empty() && r.started() == 0 && r.cloud->posts.size() == 1);
    }
}

// The bound on a program that says nothing, and the job's cancel.
void a_silent_program_is_cut() {
    Host host;
    std::uint64_t now = 5;
    engine::VendorLook look;
    look.host = &host;
    look.launch = std::make_shared<drv::LookLaunch>();
    look.launch->spec.argv = {"/made/up"};
    look.clock_ms = [&] { return now += 1000; };
    std::atomic<bool> cancel{false};
    const auto got = engine::look_codex(look, cancel);
    CHECK(!got.read && got.why == "timed out at 9 s" && host.running() == 0);
    CHECK(now < 20000);
    cancel.store(true);
    CHECK(engine::look_codex(look, cancel).why == "it was cut" && host.running() == 0);
    look.launch.reset();
    look.launch_why = "no wall is set";
    CHECK(engine::look_codex(look, cancel).why == "no wall is set");
}

// Each answer as v1 read it (tests/driver/usage_card_cases.json has the cards).
void the_answers_are_read_as_v1_did() {
    const auto codex = [](const char* body) {
        drv::JsonValue doc;
        CHECK(drv::parse_json(body, doc).is_ok());
        return engine::read_codex_limits(doc);
    };
    const auto both = codex(R"({"rateLimits":{"primary":{"usedPercent":100,"windowDurationMins":300,"resetsAt":1800000600},
        "secondary":{"usedPercent":22,"windowDurationMins":10080},"credits":{"hasCredits":true}}})");
    CHECK(both.weekly == 22 && both.short_window == 100 && both.beyond && both.reset_s == 1800000600);
    const auto other = codex(R"({"rateLimits":{"limitId":"else","primary":{"usedPercent":100,"windowDurationMins":300}}})");
    CHECK(other.read && other.weekly == -1 && other.short_window == -1);
    CHECK(codex(R"({"rateLimits":{"primary":{"usedPercent":101,"windowDurationMins":300}}})").short_window == -1);
    CHECK(codex("{}").read);
    drv::JsonValue doc;
    CHECK(drv::parse_json(kQuota, doc).is_ok());
    const auto agy = engine::read_antigravity_quota(doc);
    CHECK(agy.models.size() == 2 && agy.models[0].model == "claude-opus-5-5" && agy.models[0].used_percent == 41);
    CHECK(agy.models[1].used_percent == 25 && agy.reset_s == 0);
}

// A real program over real pipes: it answers, one that ends at once is said to, and nothing is left of either.
void a_real_program() {
    const fs::path at = fs::temp_directory_path() / ("nexus-vendor-usage-real-" + std::to_string(std::random_device{}()));
    fs::create_directories(at);
    const auto look_at = [&](const std::string& script) {
        std::ofstream(at / "codex") << script;
        fs::permissions(at / "codex", fs::perms::owner_all);
        const auto host = drv::make_os_process_host();
        engine::VendorLook look;
        look.host = host.get();
        look.launch = std::make_shared<drv::LookLaunch>();
        look.launch->spec.argv = {(at / "codex").string()};
        look.launch->spec.env = {{"PATH", "/usr/bin:/bin"}};
        look.clock_ms = [] {
            return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                  std::chrono::steady_clock::now().time_since_epoch())
                                                  .count());
        };
        const std::atomic<bool> cancel{false};
        auto got = engine::look_codex(look, cancel);
        host->reap_at_close();
        return got;
    };
    const auto got = look_at("#!/bin/sh\nwhile read -r l; do case \"$l\" in\n"
                             "*'\"initialize\"'*) echo '{\"id\":1,\"result\":{}}' ;;\n"
                             "*account/read*) echo '{\"id\":2,\"result\":{\"account\":{\"type\":\"chatgpt\",\"planType\":\"plus\"}}}' ;;\n"
                             "*rateLimits*) echo '{\"id\":3,\"result\":{\"rateLimits\":{\"primary\":{\"usedPercent\":19,"
                             "\"windowDurationMins\":10080}}}}' ;;\nesac; done\n");
    CHECK_MSG(got.read && got.weekly == 19, got.why);
    const auto ended = look_at("#!/bin/sh\nexit 3\n");
    CHECK_MSG(!ended.read && ended.why.find("its program ended before it") == 0, ended.why);
    fs::remove_all(at);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--real-program") {
        a_real_program();
        return check::finish("engine_vendor_usage_test --real-program");
    }
    the_answers_are_read_as_v1_did();
    a_silent_program_is_cut();
    codex_is_looked_up();
    codex_that_fails_draws_nothing_new();
    antigravity_is_looked_up();
    return check::finish("engine_vendor_usage_test");
}
