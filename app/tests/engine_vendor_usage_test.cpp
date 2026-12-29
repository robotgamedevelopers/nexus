// A person's look at what a Codex or an Antigravity account has used (app/engine/vendor_usage.h), through the real engine:
// /usage in an idle conversation to the one card. Made-up tokens, a stand-in process host and Cloud Code, the job
// coordinator's manual executor: no socket, no thread, no real program. POSIX only (the token's file).
#include "app/drivers/child_process.h"
#include "app/drivers/json.h"
#include "app/engine/async_jobs.h"
#include "app/engine/engine.h"
#include "app/engine/import_hold.h"
#include "app/engine/vendor_usage.h"
#include "app/outbound/tests/check.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <random>
#include <set>

#include <sys/resource.h>
#include <unistd.h>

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
    std::string refuses;                                                // the words account/read is refused in
    Host() {
        set_reply_handler([this](std::string_view line) -> std::vector<std::string> {
            drv::JsonValue doc;
            if (!drv::parse_json(line, doc).is_ok()) return {};
            const std::string method = doc.get_str("method").value_or("");
            asked.push_back(method);
            if (!refuses.empty() && method == "account/read") {
                drv::JsonValue::Object error;
                error["code"] = -32000;
                error["message"] = refuses;
                drv::JsonValue::Object reply;
                reply["id"] = doc.get_i64("id").value_or(0);
                reply["error"] = drv::JsonValue(std::move(error));
                return {drv::JsonValue(std::move(reply)).dump()};
            }
            const std::string said = doc.get("id") == nullptr ? std::string() : answers ? answers(method) : refuses.empty() ? "" : "{}";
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
    std::string refused_path;                                   // so is this path, whatever the token
    std::vector<std::uint64_t> given;                           // the time each was given
    std::uint64_t* clock = nullptr;                             // for one that takes all of it
    int status = 200;
    std::string quota;
    std::string error = "{}";
    Answer post(const std::string& path, const vault::SecretBytes& token, const std::string& body,
                std::uint64_t timeout_ms, const std::atomic<bool>&) override {
        given.push_back(timeout_ms);
        if (clock != nullptr) *clock += timeout_ms;
        posts.emplace_back(path, std::string(token.view_utf8()));
        if (path == refused_path || refused.count(posts.back().second) != 0) return {401, "{}", {}};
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
    engine::EngineConfig cfg;
    int prompts = 0;

    explicit Rig(drv::Harness which) : harness(which) {
        const std::string name(drv::harness_name(which));
        base = fs::temp_directory_path() / ("nexus-vendor-usage-" + std::to_string(std::random_device{}()));
        fs::create_directories(base / "nexus-config");
        fs::create_directories(base / "bin");
        put("nexus-config/accounts.json", R"({"version":3,"owner":"pat","accounts":[{"name":"work","provider":")" + name +
                                              R"(","billing":"subscription"},{"name":"spare","provider":")" + name +
                                              R"(","billing":"subscription"}]})");
        put("nexus-config/ais.json", R"({"version":2,"ais":[{"name":"boss","accounts":["work"],"admin":true},{"name":"emma","accounts":["work","spare"]}]})");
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
        cfg.state_dir = base.string();
        cfg.repo_root = NEXUS_TEST_REPO_ROOT;
        cfg.driver_process_host_override = &host;
        cfg.clock_override = &clock;
        cfg.async_jobs_manual_executor = true;
        cfg.wall_exec_bin = (base / "bin/nexus-wall-exec").string();
        cfg.cloud_code_endpoint_override = cloud;
        cfg.allow_window_prompt = [](const std::string&, const std::string&) { return true; };
        open();
        session("7");
        session("8");
    }
    void open() {
        if (eng) eng->close();
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        const auto st = eng->open();
        CHECK_MSG(st.ok(), st.what);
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
    void session(const std::string& id, const std::string& account = "work") {
        drv::SessionConfig cfg;
        cfg.session_id = id;
        cfg.ai_name = "emma";
        cfg.harness = harness;
        cfg.account = account;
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
        for (int before = -1; before != ran;) {     // the end of one job may start the next
            before = ran;
            while (eng->shared_async_jobs()->run_next_manual_work()) ++ran;
            (void)eng->drain_async_completions();
        }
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

const char* const kQuota = R"({"buckets":[{"modelId":"gemini-4-carbon","remainingFraction":0.8,"resetTime":"2027-01-20T00:00:00Z"},
    {"modelId":"gemini-4-carbon","remainingFraction":0.75},{"modelId":"claude-opus-5-5","remainingFraction":0.59},
    {"modelId":"off","remainingFraction":0,"disabled":true}]})";

// /usage in an idle conversation: Codex's program, started for it alone and ended, and one card, which
// shows what is known at once and is written again.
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
    CHECK((r.shown() == Shown{card(0), card(0), card(0)}) && (r.shown("8") == Shown{card(0)}));
    CHECK(r.look() == 1);
    CHECK((r.shown() == Shown{card(0), card(0), card(42)}) && (r.shown("8") == Shown{card(42)}));
    CHECK(r.started() == 2);

    // Its conversation goes on with another harness meanwhile: the card keeps the lines of the one it was asked of.
    codex_says(r, 19, 55);
    r.clock.now += 3 * kHour;
    r.ask("8");
    (void)r.eng->tick_bus();
    auto moved = r.eng->drivers().session("8")->config;
    moved.harness = drv::Harness::Claude;
    moved.account = "spare";
    CHECK(r.eng->drivers().create_or_update_session(moved).is_ok());
    CHECK(r.look() == 1 && (r.shown("8") == Shown{card(42), card(55)}));
}

// A server brought over from v1, before the person's word (import_hold.h): the window's choice of an account and a /usage start no
// program and ask no provider, with a login that would be renewed too. With the word they are answered.
void an_import_that_is_held_asks_nobody() {
    for (const auto which : {drv::Harness::Codex, drv::Harness::Antigravity}) {
        Rig r(which);
        r.cloud->quota = kQuota;
        codex_says(r, 19, 42);
        if (which == drv::Harness::Antigravity) r.token("made-up-old", "2020-01-01T00:00:00Z");
        CHECK(r.eng->store().transact([](store::Transaction& tx) {
            return tx.put(engine::kImportHoldKind, engine::kImportHoldKey, store::Bytes{'1'});
        }).is_ok());
        r.open();
        CHECK(r.eng->import_held() && r.eng->drivers().session("7") != nullptr);
        for (int day = 0; day < 3; ++day) {
            r.eng->account_chosen("7");
            r.ask();
            CHECK(r.look(24 * kHour) == 0);
            CHECK(r.started() == 0 && r.cloud->posts.empty() && r.shown().empty());
        }
        drv::LookLaunch out;
        const auto st = r.eng->drivers().look_launch("7", out);
        CHECK_MSG(!st.is_ok() && st.message().find("waits for its person's word") != std::string::npos, st.message());
        if (which == drv::Harness::Antigravity) r.token("made-up-live", "2099-01-01T00:00:00Z");
        r.put(engine::kImportGoFile, "");
        for (int i = 0; i < 3; ++i) (void)r.look(1000);
        CHECK(!r.eng->import_held());       // and what was asked meanwhile is answered, by one lookup
        CHECK(!r.shown().empty() && (which == drv::Harness::Codex ? r.started() == 1 : r.started() == 0 && r.cloud->posts.size() == 2));
    }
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
        CHECK(r.look() == 2 && (r.shown() == Shown{card(41)}));     // asked, renewed and asked again
        CHECK((r.host.asked == std::vector<std::string>{"initialize", "session/new"}));
        CHECK(r.started() == 1 && r.host.running() == 0 && r.cloud->posts.back().second == "made-up-new");
        CHECK(r.cloud->posts.size() == (refused ? 3u : 2u));
    }
    {   // Renewed, and refused all the same: once.
        Rig r(drv::Harness::Antigravity);
        r.host.answers = [](const std::string&) { return std::string("{}"); };
        r.cloud->refused = {"made-up-live"};
        r.ask();
        CHECK(r.look() == 2 && r.shown().empty() && r.started() == 1 && r.cloud->posts.size() == 2);
    }
    {   // Google wants the account verified: a new token would be refused the same way.
        Rig r(drv::Harness::Antigravity);
        r.cloud->status = 403;
        r.cloud->error = R"({"error":{"details":[{"reason":"VALIDATION_REQUIRED"}]}})";
        r.ask();
        CHECK(r.look() == 1 && r.shown().empty() && r.started() == 0 && r.cloud->posts.size() == 1);
    }
}

// An AI's home holds one account's login. A conversation on another account asks nobody: the login there is not its
// own, and nobody asked about the account whose it is.
void another_accounts_login_is_never_used() {
    for (const auto which : {drv::Harness::Antigravity, drv::Harness::Codex}) {
        Rig r(which);
        r.cloud->quota = kQuota;
        codex_says(r, 19, 42);
        r.session("7", "spare");
        r.ask();
        CHECK(r.look() == 0 && r.look(1000) == 0);
        CHECK(r.cloud->posts.empty() && r.started() == 0 && r.shown().empty());
        r.ask("8");         // the one whose login it is
        CHECK(r.look() == 1 && r.shown("8").size() == 1 && r.shown().empty());
    }
}

// A look writes nothing in the home but for a program it starts, whose settings and agents it needs.
void nothing_is_written_for_a_live_token() {
    Rig r(drv::Harness::Antigravity);
    r.cloud->quota = kQuota;
    const auto files = [&] {
        std::set<std::string> out;
        for (const auto& e : fs::recursive_directory_iterator(r.home)) out.insert(e.path().string());
        return out;
    };
    const auto before = files();
    r.ask();
    CHECK(r.look() == 1 && r.shown().size() == 1);
    const auto after = files();
    for (const auto& f : after) CHECK_MSG(before.count(f) != 0, f);
    r.host.answers = [&](const std::string& method) -> std::string {
        if (method == "session/new") r.token("made-up-new", "2099-01-01T00:00:00Z");
        return "{}";
    };
    r.token("made-up-old", "2020-01-01T00:00:00Z");
    r.ask();
    CHECK(r.look(kHour) == 2 && r.shown().size() == 2 && files() != before);
}

// A reading's models take the place of the ones kept: one that Google no longer names is not in the card for ever. A
// name that cannot be kept costs the others nothing.
void a_model_that_is_gone_leaves_the_card() {
    Rig r(drv::Harness::Antigravity);
    r.cloud->quota = R"({"buckets":[{"modelId":"old","remainingFraction":0},{"modelId":"kept","remainingFraction":0.9}]})";
    r.ask();
    CHECK(r.look() == 1 && (r.shown() == Shown{card(100)}));
    r.cloud->quota = "{\"buckets\":[{\"modelId\":\"" + std::string(300, 'x') + "\",\"remainingFraction\":0.05},"
                     R"({"modelId":" kept  too ","remainingFraction":0.7},{"modelId":"kept","remainingFraction":0.8}]})";
    r.ask();
    CHECK(r.look(kHour) == 1 && r.shown().back() == card(30));
}

// However slow Google and the program are, the whole look ends while the person still looks at the card.
void a_slow_look_ends_in_time() {
    Rig home(drv::Harness::Antigravity);
    Host host;
    host.answers = [](const std::string&) { return std::string("{}"); };
    const auto cloud = std::make_shared<Cloud>();
    std::uint64_t now = 1000;
    cloud->clock = &now;
    cloud->refused_path = "/v1internal:retrieveUserQuota";
    engine::VendorLook look;
    look.host = &host;
    look.home = home.home;
    look.cloud = cloud;
    look.clock_ms = [&] { return now += 500; };
    look.until_ms = now + engine::VendorLook::kLookMs;
    look.now_s = kNow / 1000;
    const std::atomic<bool> cancel{false};
    CHECK(engine::look_antigravity(look, cancel).renew);
    look.launch = std::make_shared<drv::LookLaunch>();
    look.launch->spec.argv = {"/made/up"};
    const auto got = engine::look_antigravity(look, cancel);
    CHECK(!got.read && !got.renew);
    CHECK_MSG(now <= look.until_ms + 1000, std::to_string(now));
    CHECK(engine::VendorLook::kLookMs < 20000 && !cloud->given.empty());
    CHECK(cloud->given.size() >= 3 && cloud->given.back() < engine::VendorLook::kCallMs);
    for (const std::uint64_t ms : cloud->given) CHECK(ms <= engine::VendorLook::kCallMs);
}

// What stderr is given while this lives.
class Said {
public:
    Said() : file_(std::tmpfile()), was_(::dup(2)) {
        std::fflush(stderr);
        ::dup2(::fileno(file_), 2);
    }
    ~Said() { (void)text(); }
    std::string text() {
        if (was_ >= 0) {
            std::fflush(stderr);
            ::dup2(was_, 2);
            ::close(was_);
            was_ = -1;
            std::rewind(file_);
            char buf[4096];
            for (std::size_t n = 0; (n = std::fread(buf, 1, sizeof buf, file_)) > 0;) text_.append(buf, n);
            std::fclose(file_);
        }
        return text_;
    }

private:
    std::FILE* file_;
    int was_;
    std::string text_;
};

// What a program says of its refusal goes to the log with nothing in it that looks like a credential.
void a_refusal_is_logged_without_a_token() {
    Rig r(drv::Harness::Codex);
    const std::string token = "made-up-credential-0123456789abcdef";
    r.eng->shared_redactor()->add_secret_view("MADE_UP", token);
    r.host.refuses = "bad token " + token;
    Said said;
    r.ask();
    CHECK(r.look() == 1 && r.shown().empty());
    const std::string log = said.text();
    CHECK_MSG(log.find("usage lookup failed") != std::string::npos && log.find("bad token") != std::string::npos, log);
    CHECK(log.find(token) == std::string::npos);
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
    look.until_ms = 1000000;
    std::atomic<bool> cancel{false};
    const auto got = engine::look_codex(look, cancel);
    CHECK(!got.read && got.why == "its program did not answer in time" && host.running() == 0);
    CHECK(now < 20000);
    look.until_ms = now + 3000;     // and never past the end of the whole look
    CHECK(!engine::look_codex(look, cancel).read && now < look.until_ms + 3000);
    look.until_ms = 1000000;
    cancel.store(true);
    CHECK(engine::look_codex(look, cancel).why == "it was cut" && host.running() == 0);
    look.launch.reset();
    CHECK(engine::look_codex(look, cancel).why == "its program cannot be started");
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
    std::uint64_t took_ms = 0;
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
        look.until_ms = look.clock_ms() + 2000;
        const std::atomic<bool> cancel{false};
        const auto began = look.clock_ms();
        auto got = engine::look_codex(look, cancel);
        took_ms = look.clock_ms() - began;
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
    // One that writes without end, on either stream, is cut on time and none of it is kept.
    for (const char* script : {"exec /usr/bin/yes 'a line of no use, over and over'\n", "/usr/bin/yes 'a line of no use, over and over' >&2\nexit 0\n"}) {
        const auto spray = look_at("#!/bin/sh\n" + std::string(script));
        CHECK_MSG(!spray.read && spray.why == "its program did not answer in time" && took_ms < 6000,
                  spray.why + " after " + std::to_string(took_ms) + " ms");
    }
    struct rusage use {};
    CHECK(::getrusage(RUSAGE_SELF, &use) == 0);
#if defined(__APPLE__)
    const long most_mb = use.ru_maxrss / (1024 * 1024);
#else
    const long most_mb = use.ru_maxrss / 1024;
#endif
    CHECK_MSG(most_mb < 600, std::to_string(most_mb) + " MB");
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
    an_import_that_is_held_asks_nobody();
    codex_that_fails_draws_nothing_new();
    antigravity_is_looked_up();
    another_accounts_login_is_never_used();
    nothing_is_written_for_a_live_token();
    a_model_that_is_gone_leaves_the_card();
    a_slow_look_ends_in_time();
    a_refusal_is_logged_without_a_token();
    return check::finish("engine_vendor_usage_test");
}
