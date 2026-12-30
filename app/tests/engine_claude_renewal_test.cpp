// A Claude account with an email, from the record the importer leaves in the vault to a started turn, through the real
// engine: which login a start is handed, its renewal on the job coordinator, what waits for it, and who is asked to
// sign in. Made-up tokens, a stand-in process host, a fake provider, the coordinator's manual executor: no socket, no
// thread, no real time. POSIX only (the token's descriptor).
#include "app/engine/async_jobs.h"
#include "app/engine/claude_renewals.h"
#include "app/engine/claude_token.h"
#include "app/engine/claude_usage.h"
#include "app/engine/engine.h"
#include "app/engine/import_hold.h"
#include "app/outbound/tests/check.h"
#include "claude_renewal_rig.h"

#include <cstdio>
#include <fstream>
#include <random>

#include <fcntl.h>
#include <unistd.h>

namespace {

using namespace renewal_rig;
namespace drv = nexus::app::drivers;
using Mood = Provider::Mood;

constexpr double kStart = 1.8e12;
constexpr std::uint64_t kHour = 3600ULL * 1000;
constexpr const char* kLongLived = "made-up-long-lived-token-never-to-be-handed";

class Clock final : public bus::Clock {
public:
    std::uint64_t now = static_cast<std::uint64_t>(kStart);
    std::uint64_t now_ms() const override { return now; }
};

// Claude's stand-in: what each start was handed on its descriptor, and what each turn was sent.
class Host final : public drv::MockProcessHost {
public:
    std::vector<std::string> tokens;
    std::vector<std::string> lines;
    Host() {
        set_reply_handler([this](std::string_view line) {
            lines.emplace_back(line);
            return std::vector<std::string>{};
        });
    }
    drv::Status spawn(const drv::HarnessLaunchSpec& spec, const std::vector<int>& fds,
                      std::unique_ptr<drv::ProcessHandle>& out) override {
        const auto var = spec.env.find("CLAUDE_CODE_OAUTH_TOKEN_FILE_DESCRIPTOR");
        std::string token;
        if (var != spec.env.end()) {
            const int fd = std::atoi(var->second.c_str());
            (void)::fcntl(fd, F_SETFL, O_NONBLOCK);
            char buf[256];
            for (ssize_t n = 0; (n = ::read(fd, buf, sizeof buf)) > 0;) token.append(buf, static_cast<std::size_t>(n));
        }
        if (!token.empty() && token.back() == '\n') token.pop_back();
        tokens.push_back(token);
        return drv::MockProcessHost::spawn(spec, fds, out);
    }
    std::size_t sent(const std::string& words) const {
        std::size_t n = 0;
        for (const auto& l : lines) n += l.find(words) != std::string::npos ? 1u : 0u;
        return n;
    }
};

struct Rig {
    fs::path base;
    Clock clock;
    Host host;
    std::shared_ptr<Wire> wire = std::make_shared<Wire>();
    fake::Backend usage;       // the provider's usage endpoint, and what each request to it bore
    std::vector<std::string> looked;
    int prompts = 0;
    std::unique_ptr<engine::UnifiedServerEngine> eng;
    std::string home;

    // `with_email`: the account's accounts.json entry has one. `record`: verified-claude.json as the importer brings it.
    Rig(bool with_email, const std::string& record, const std::string& email = "Person@Example.test",
        const std::string& spare = {}) {
        base = fs::temp_directory_path() / ("nexus-claude-renewal-" + std::to_string(std::random_device{}()));
        fs::create_directories(base / "nexus-config");
        put("nexus-config/accounts.json", "{\"version\":3,\"owner\":\"pat\",\"accounts\":[{\"name\":\"work\",\"provider\":"
            "\"claude\",\"billing\":\"subscription\"" + (with_email ? ",\"email\":\"" + email + "\"" : std::string()) +
            "},{\"name\":\"spare\",\"provider\":\"claude\",\"billing\":\"subscription\",\"email\":\"spare@example.test\"}]}");
        put("nexus-config/ais.json", "{\"version\":2,\"ais\":[{\"name\":\"emma\",\"accounts\":[\"work\",\"spare\"],\"admin\":true}]}");
        fs::create_directories(base / "bin");
        put("bin/claude", std::string("#!/bin/sh\nexit 0\n# ") + kCli + "\n");
        put("bin/nexus-wall-exec", "#!/bin/sh\nexit 0\n");
        for (const char* p : {"bin/claude", "bin/nexus-wall-exec"}) fs::permissions(base / p, fs::perms::owner_all);
        // The importer's place for both: the server's seat.
        vault::VaultStore store((base / "vault").string());
        vault::PqIdentity server;
        CHECK(store.load().ok());
        CHECK(store.create_seat_identity("server", "server", vault::parse_owner("pat"), server, false, true).ok());
        const auto keep = [&](const char* name, const std::string& value) {
            CHECK(store.accept_secret("server", name, vault::SecretBytes(std::string_view(value)), server).ok());
        };
        if (!record.empty()) keep("ACCT_WORK_VERIFIED_CLAUDE_JSON", record);
        keep("ACCT_WORK_OAUTH_TOKEN", kLongLived);
        if (!spare.empty()) keep("ACCT_SPARE_VERIFIED_CLAUDE_JSON", spare);
        usage.script.on_op = [this](const char* op) {
            if (std::string(op) == "connect") usage.sent.wipe();
            if (std::string(op) == "read" && !usage.sent.str().empty()) {
                looked.push_back(usage.sent.str());
                usage.sent.wipe();
            }
        };
        usage_says(kUsed);
        open();
    }
    static constexpr const char* kUsed =
        R"({"five_hour":{"utilization":12.0},"seven_day":{"utilization":37.2,"resets_at":"2027-01-20T00:00:00Z"},"seven_day_fable":{"utilization":5}})";
    void usage_says(const std::string& body) { usage.script.response = fake::ok_response(body); }
    ~Rig() {
        if (eng) eng->close();
        std::error_code ec;
        fs::remove_all(base, ec);
    }
    void put(const char* rel, const std::string& text) { std::ofstream(base / rel) << text; }

    void open() {
        engine::EngineConfig cfg;
        cfg.state_dir = base.string();
        cfg.repo_root = NEXUS_TEST_REPO_ROOT;  // the scripts' words
        cfg.driver_process_host_override = &host;
        cfg.clock_override = &clock;
        cfg.async_jobs_manual_executor = true;
        cfg.wall_exec_bin = (base / "bin/nexus-wall-exec").string();
        cfg.claude_token_endpoint_override =
            std::make_shared<engine::HttpsTokenEndpoint>(wire->backend, [] { return std::uint64_t{0}; });
        cfg.claude_usage_endpoint_override =
            std::make_shared<engine::HttpsUsageEndpoint>(usage, [] { return std::uint64_t{0}; });
        cfg.allow_window_prompt = [](const std::string&, const std::string&) { return true; };
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        const auto st = eng->open();
        CHECK_MSG(st.ok(), st.what);
        drv::SessionConfig scfg;
        scfg.session_id = "7";
        scfg.ai_name = "emma";
        scfg.harness = drv::Harness::Claude;
        scfg.account = "work";
        scfg.binary = (base / "bin/claude").string();
        scfg.account_home = (base / "harness/claude/emma").string();
        scfg.project_dir = (base / "work/emma").string();
        fs::create_directories(scfg.account_home);
        fs::permissions(scfg.account_home, fs::perms::owner_all);
        fs::create_directories(scfg.project_dir);
        const auto cs = eng->drivers().create_or_update_session(scfg);
        CHECK_MSG(cs.is_ok(), cs.message());
    }
    // The person's /usage, as their window sends it: carried out at the next look of the loop.
    void ask_usage(const std::string& session = "7") {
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
    // Another conversation of the same AI's on the same account.
    void second_session() {
        auto other = snap().config;
        other.session_id = "8";
        const auto cs = eng->drivers().create_or_update_session(other);
        CHECK_MSG(cs.is_ok(), cs.message());
    }
    void move_to(const std::string& account) {
        auto moved = snap().config;
        moved.account = account;
        const auto ms = eng->drivers().create_or_update_session(moved);
        CHECK_MSG(ms.is_ok(), ms.message());
    }
    // What the conversation shows but the prompts and answers.
    std::vector<std::string> shown(const std::string& session = "7") {
        std::vector<std::string> out;
        for (const auto& item : eng->drivers().session(session)->transcript) out.push_back(item.text);
        return out;
    }
    const drv::SessionSnapshot& snap() { return *eng->drivers().session("7"); }
    drv::Status person(const std::string& words) { return eng->drivers().submit_prompt("7", words, nullptr, false, clock.now); }
    // One look of the loop, and any run it started, to its end.
    int look(std::uint64_t later = 0) {
        clock.now += later;
        (void)eng->tick_bus();
        return jobs();
    }
    // A title read shares this queue. It stays unrun. The count is a renewal or a usage lookup, so a second one of those is still seen.
    int jobs() {
        auto async = eng->shared_async_jobs();
        int ran = 0;
        for (;;) {
            std::uint64_t id = 0;
            bool found = false;
            for (const auto& job : async->snapshot_jobs()) {
                if (job.tool_name != "claude-renewal" && job.tool_name != "claude-usage") continue;
                if (job.state != nexus::app::engine::AsyncJobState::running) continue;
                id = job.job_id;
                found = true;
                break;
            }
            if (!found || !async->finish_manual_worker(id)) break;
            ++ran;
        }
        (void)eng->drain_async_completions();
        return ran;
    }
    bool title_unread() {
        for (const auto& job : eng->shared_async_jobs()->snapshot_jobs()) {
            if (job.tool_name != "claude_session_title" || job.replies_delivered != 0) continue;
            if (job.state == nexus::app::engine::AsyncJobState::running ||
                job.state == nexus::app::engine::AsyncJobState::queued)
                return true;
        }
        return false;
    }
    void answer() {
        host.enqueue_stdout_all(R"({"type":"system","subtype":"init","claude_code_version":"2.1.322","session_id":"vend-1"})");
        host.enqueue_stdout_all(R"({"type":"assistant","message":{"role":"assistant","content":[{"type":"text","text":"done"}],"usage":{"input_tokens":1,"output_tokens":3}},"session_id":"vend-1"})");
        host.enqueue_stdout_all(R"({"type":"result","subtype":"success","is_error":false,"result":"done","session_id":"vend-1","usage":{"input_tokens":1,"output_tokens":3}})");
        (void)eng->drivers().poll_session("7", 0, clock.now);
    }
    // As Claude Code says that the provider refused its token.
    void refuse() {
        host.enqueue_stdout_all(R"({"type":"assistant","error":"authentication_failed","message":{"role":"assistant","content":[{"type":"text","text":"Please run /login"}]},"session_id":"vend-1"})");
        host.enqueue_stdout_all(R"({"type":"result","subtype":"success","is_error":true,"result":"Please run /login","session_id":"vend-1"})");
        (void)eng->drivers().poll_session("7", 0, clock.now);
    }
    int grant() {
        const engine::ClaudeSignIn got = stored();
        return std::atoi(std::string(got.refresh_token.view_utf8()).c_str() + std::string("made-up-refresh-token-number-").size());
    }
    engine::RenewalPhase stored_phase() { return stored().phase; }
    engine::ClaudeSignIn stored(const std::string& account = "WORK") {
        vault::VaultStore store((base / "vault").string());
        vault::PqIdentity id;
        vault::SecretBytes rec;
        engine::ClaudeSignIn got;
        std::string why;
        CHECK(store.load(false).ok() && store.load_local_identity("server", id).ok());
        CHECK(store.unwrap_secret({}, "server", "ACCT_" + account + "_VERIFIED_CLAUDE_JSON", id, rec).ok());
        CHECK_MSG(engine::read_claude_sign_in(rec, got, why), why);
        return got;
    }
};

// The importer's record, a start, a turn: with nothing asked of anyone.
void from_the_imported_record_to_a_turn() {
    Rig r(true, record_of(1, kStart));
    CHECK(r.person("hello").is_ok());
    CHECK((r.host.tokens == std::vector<std::string>{access_of(1)}));
    CHECK(r.snap().open_turn == 1 && r.host.sent("hello") == 1);
    r.answer();
    CHECK(r.snap().open_turn == 0 && !r.snap().sign_in_held);
    // What it holds never leaves the server in the clear.
    for (const std::string& t : {access_of(1), refresh_of(1)}) {
        CHECK(r.eng->shared_redactor()->scrub("said " + t).find(t) == std::string::npos);
    }
}

// Which of the two logins (v1 requiresVerifiedEmail): never the long-lived token of an account with an email.
void an_account_with_an_email_never_falls_back() {
    // No driver, the prompt kept, and nothing of a token said.
    const auto refused = [](Rig& r) {
        CHECK(r.person("hello").is_ok());
        CHECK(r.host.tokens.empty() && r.snap().queue.size() == 1);
        CHECK(!r.snap().transcript.empty());
        for (const auto& item : r.snap().transcript) CHECK(item.text.find("made-up") == std::string::npos);
    };
    for (const std::string& record : std::vector<std::string>{"", "{\"version\":1}", record_of(1, kStart, ",\"x\":1}")}) {
        Rig r(true, record);
        refused(r);
    }
    {
        Rig r(true, record_of(1, kStart), "someone.else@example.test");
        refused(r);
        CHECK(r.snap().sign_in_held);
    }
    Rig plain(false, record_of(1, kStart));
    CHECK(plain.person("hello").is_ok());
    CHECK((plain.host.tokens == std::vector<std::string>{kLongLived}));
    CHECK(plain.look(5 * kHour) == 0);
}

// After the switch the stored token may have ended: the first prompt waits for the renewal, in order, and goes.
void a_start_on_an_ended_token_waits_for_the_renewal() {
    Rig r(true, record_of(1, kStart));
    r.clock.now += 9 * kHour;
    CHECK(r.person("first").is_ok());
    CHECK(r.person("second").is_ok());
    CHECK(r.host.tokens.empty() && r.snap().open_turn == 0 && r.snap().queue.size() == 2);
    CHECK(!r.snap().sign_in_held && !r.snap().last_turn_errored);
    // The endpoint cannot be reached: it still waits, tried again at a minute's pace, and nobody is asked.
    r.wire->backend.script.connect_ok = false;
    CHECK(r.look() == 1);
    CHECK(r.look(30000) == 0);
    CHECK(r.look(30000) == 1);
    CHECK(r.host.tokens.empty() && r.snap().queue.size() == 2 && !r.snap().sign_in_held);
    // After the fifth time it says why, once.
    const auto said = [&] {
        int n = 0;
        for (const auto& item : r.snap().transcript) n += item.text.find("has not answered yet") != std::string::npos ? 1 : 0;
        return n;
    };
    CHECK(said() == 0);
    for (int i = 0; i < 4; ++i) CHECK(r.look(60000) == 1);
    CHECK(said() == 1);
    r.wire->backend.script.connect_ok = true;
    CHECK(r.look(60000) == 1);
    CHECK((r.host.tokens == std::vector<std::string>{access_of(2)}));
    CHECK(r.grant() == 2);
    CHECK(r.snap().open_turn != 0 && r.host.sent("first") == 1 && r.host.sent("second") == 0);
    r.answer();
    CHECK(r.host.sent("second") == 1);
    CHECK(r.eng->shared_redactor()->scrub("said " + refresh_of(2)).find(refresh_of(2)) == std::string::npos);
}

// In use: renewed at half its life, never under a turn, and the driver started before is replaced at its next turn.
void renewed_while_idle_and_never_under_a_turn() {
    Rig r(true, record_of(1, kStart));
    CHECK(r.person("prompt-one").is_ok());
    CHECK(r.look(5 * kHour) == 1);
    CHECK(r.grant() == 1 && r.wire->provider.requests == 0);
    r.answer();
    CHECK(r.look(60000) == 1);
    CHECK(r.grant() == 2);
    CHECK(r.title_unread());
    CHECK(r.host.tokens.size() == 1);
    CHECK(r.person("prompt-two").is_ok());
    CHECK(r.host.tokens.size() == 2 && r.host.tokens.back() == access_of(2));
    CHECK(r.host.sent("prompt-two") == 1);
}

// A prompt that comes while the request is out waits: the token it would start on is about to end.
void a_prompt_during_the_renewal_waits() {
    Rig r(true, record_of(1, kStart));
    CHECK(r.person("prompt-one").is_ok());
    r.answer();
    r.clock.now += 5 * kHour;
    bool during = false;
    r.wire->on_answered = [&] {
        during = true;
        CHECK(r.person("prompt-two").is_ok());
        CHECK(r.snap().open_turn == 0 && r.snap().queue.size() == 1);
    };
    CHECK(r.look() == 1);
    CHECK(during);
    CHECK(r.host.sent("prompt-two") == 1 && r.host.tokens.back() == access_of(2));
    CHECK(r.snap().queue.empty());
}

// A refused token is no lost login: it is renewed at once, and the cut turn goes on by itself.
void a_refused_token_is_renewed_before_anyone_is_asked() {
    Rig r(true, record_of(1, kStart));
    CHECK(r.person("prompt-one").is_ok());
    r.refuse();
    CHECK(r.snap().open_turn == 0 && !r.snap().sign_in_held && !r.snap().last_turn_errored);
    CHECK(!r.eng->drivers().account_signed_out("work"));
    CHECK(r.look() == 1);
    CHECK(r.grant() == 2);
    CHECK(r.look(6000) == 0);
    CHECK(r.host.tokens.size() == 2 && r.host.tokens.back() == access_of(2));
    CHECK(r.host.sent("The session was interrupted. Please continue") == 1);
    // Refused twice more on tokens just renewed: the login itself is refused.
    r.refuse();
    CHECK(r.look() == 1);
    CHECK(r.look(6000) == 0);
    CHECK(r.host.tokens.size() == 3 && !r.snap().sign_in_held);
    r.refuse();
    CHECK(r.snap().sign_in_held && r.eng->drivers().account_signed_out("work"));
    CHECK(r.jobs() == 0);
}

// The provider ended the login: the sessions wait for the person, and a stored sign-in lets them go on.
void a_revoked_login_asks_and_a_sign_in_releases() {
    Rig r(true, record_of(1, kStart));
    r.clock.now += 9 * kHour;
    r.wire->provider.live.clear();
    CHECK(r.person("first").is_ok());
    CHECK(r.look() == 1);
    CHECK(r.snap().sign_in_held && r.snap().queue.size() == 1 && r.host.tokens.empty());
    CHECK(r.person("again").is_ok());  // queued behind the first: no driver can start on a lost login
    CHECK(r.host.tokens.empty() && r.snap().queue.size() == 2 && r.snap().sign_in_held);
    CHECK(r.wire->provider.requests == 1);

    r.wire->provider.live = {5};
    r.wire->provider.minted = 5;
    std::string why;
    CHECK_MSG(engine::store_claude_sign_in(
                  {(r.base / "vault").string(), nullptr, {}, "work", engine::claude_sign_in_seats({"emma"})},
                  vault::SecretBytes(std::string_view(record_of(5, static_cast<double>(r.clock.now)))), {}, why), why);
    r.eng->claude_sign_in_stored("work");
    CHECK((r.host.tokens == std::vector<std::string>{access_of(5)}));
    CHECK(!r.snap().sign_in_held && r.host.sent("first") == 1 && r.host.sent("again") == 0);
    r.answer();
    CHECK(r.host.sent("again") == 1);
}

// The login is lost, the server restarts, the person signs in: what waited goes, prompted again or not.
void a_lost_login_outlives_a_restart() {
    for (const int how : {0, 1, 2, 3}) {
        const bool prompt_between = how % 2 == 1;
        Rig r(true, record_of(1, kStart));
        if (how >= 2) CHECK(r.person("prompt-zero").is_ok());  // a driver has run, and its turn is open
        r.clock.now += 9 * kHour;
        r.wire->provider.live.clear();
        CHECK(r.person("first").is_ok());
        CHECK(r.look() == 1);
        if (how >= 2) r.refuse();
        CHECK(r.snap().sign_in_held);
        r.eng->close();
        r.host.tokens.clear();
        r.open();
        if (prompt_between) (void)r.person("again");
        CHECK(r.host.tokens.empty());
        std::string why;
        CHECK(engine::store_claude_sign_in(
            {(r.base / "vault").string(), nullptr, {}, "work", engine::claude_sign_in_seats({"emma"})},
            vault::SecretBytes(std::string_view(record_of(5, static_cast<double>(r.clock.now)))), {}, why));
        r.eng->claude_sign_in_stored("work");
        // A server that starts again leaves a session whose driver had run down until the person's next prompt, whatever its
        // login (how 2).
        if (how == 2) CHECK(r.person("again").is_ok());
        CHECK((r.host.tokens == std::vector<std::string>{access_of(5)}));
        CHECK(r.host.sent("first") == 1);
    }
}

// The renewal cannot be made (a Claude CLI that does not say how): the refused session's own go-on waits, and the person's
// prompt goes, on the stored token.
void no_settings_never_shuts_the_person_out() {
    Rig r(true, record_of(1, kStart));
    r.put("bin/claude", "#!/bin/sh\nexit 0\n");
    CHECK(r.person("prompt-one").is_ok());
    r.refuse();
    CHECK(r.look() == 1);
    CHECK(r.look(6000) == 0);
    CHECK(r.host.tokens.size() == 1);
    // Another AI's message waits for the answer; the person's prompt goes ahead of it.
    CHECK(r.eng->drivers().submit_prompt("7", "peer-mail", nullptr, true, r.clock.now).is_ok());
    CHECK(r.snap().queue.size() == 1);
    CHECK(r.person("prompt-two").is_ok());
    CHECK(r.host.tokens.size() == 2 && r.host.sent("prompt-two") == 1 && r.host.sent("peer-mail") == 0);
    CHECK(!r.snap().sign_in_held);
    r.answer();
    CHECK(r.host.sent("peer-mail") == 1);

    // Refused again, and the person restarts the AI: a driver starts now, for other AIs' messages to find.
    r.refuse();
    (void)r.look();
    std::string answer;
    CHECK(r.eng->drivers().restart_driver("7", r.clock.now, &answer).is_ok());
    CHECK(r.host.tokens.size() == 3 && r.snap().driver_alive);
}

// The hidden tokens do not pile up: the last three sign-ins' are kept.
void old_tokens_leave_the_redactor() {
    Rig r(true, record_of(1, kStart));
    CHECK(r.person("prompt-one").is_ok());
    r.answer();
    for (int i = 0; i < 4; ++i) CHECK(r.look(5 * kHour) == 1);
    CHECK(r.grant() == 5);
    const auto shown = [&](const std::string& t) { return r.eng->shared_redactor()->scrub("said " + t).find(t) != std::string::npos; };
    CHECK(shown(refresh_of(1)) && shown(access_of(2)));
    for (int g : {3, 4, 5}) CHECK(!shown(refresh_of(g)) && !shown(access_of(g)));
}

// The server ends between the provider's answer and the store; the next server sends once more, and says so.
void a_server_that_ended_mid_renewal() {
    Rig r(true, record_of(1, kStart));
    CHECK(r.person("prompt-one").is_ok());
    r.answer();
    r.wire->provider.mood = Mood::lost;
    CHECK(r.look(5 * kHour) == 1);
    CHECK(r.grant() == 1);
    r.eng->close();
    r.host.tokens.clear();
    r.wire->provider.mood = Mood::grant;
    r.open();
    CHECK(r.person("prompt-two").is_ok());  // the stored token has life left
    r.answer();
    CHECK(r.look(60000) == 1);
    CHECK(r.wire->provider.requests == 2);
    CHECK(r.snap().sign_in_held);
    for (int i = 0; i < 3; ++i) (void)r.look(60000);
    CHECK(r.wire->provider.requests == 2);
}

const std::string kCard = "**Usage**\nWeekly 38% used\nFable 5% used";

// Nobody has used the account for a day, so its access token has ended. /usage in an idle session renews it once, by the
// one renewer, with no driver started, and shows the number the provider gives to the new token.
void usage_of_an_idle_account_is_renewed_and_shown() {
    Rig r(true, record_of(1, kStart));
    CHECK(r.look(24 * kHour) == 0);  // nobody asks: nothing is renewed or looked up
    r.ask_usage();
    CHECK(r.look() >= 1);
    (void)r.jobs();
    CHECK(r.wire->provider.requests == 1 && r.grant() == 2);
    CHECK(r.looked.size() == 1);
    CHECK(r.looked[0].find("GET /api/oauth/usage ") == 0);
    CHECK(r.looked[0].find("Bearer " + access_of(2)) != std::string::npos);
    CHECK(r.looked[0].find("refresh-token") == std::string::npos);
    CHECK((r.shown() == std::vector<std::string>{kCard}));
    CHECK(r.host.tokens.empty() && !r.snap().driver_alive && !r.snap().sign_in_held);

    // Asked again: the number at once, and nobody is asked for it within five minutes.
    r.clock.now += 60000;
    r.ask_usage();
    CHECK(r.look() == 0);
    CHECK((r.shown() == std::vector<std::string>{kCard, kCard}));
    // After five, a new number, on the token there is, nothing renewed: the one card (the next test).
    r.usage_says(R"({"seven_day":{"utilization":40}})");
    r.clock.now += 5 * 60000;
    r.ask_usage();
    CHECK(r.look() == 1);
    CHECK((r.shown() == std::vector<std::string>{kCard, kCard, "**Usage**\nWeekly 40% used"}));
    CHECK(r.looked.size() == 2 && r.wire->provider.requests == 1);
    // And the login still works for a start.
    CHECK(r.person("hello").is_ok());
    CHECK((r.host.tokens == std::vector<std::string>{access_of(2)}));
}

// The card comes at once with the figures there are, and the same card says the new ones when the lookup has read them
// (Glenn, 2026-12-28), in each conversation that asked. An earlier card, and one whose lookup fails, stay as they are.
void a_card_shows_at_once_and_is_written_again() {
    const std::string old = "**Usage**\nWeekly 0% used\nFable 0% used";
    const std::string fresh = "**Usage**\nWeekly 19% used\nFable 14% used";
    using Shown = std::vector<std::string>;
    const auto with_old = [&](Rig& r) {
        r.usage_says(R"({"seven_day":{"utilization":0},"seven_day_fable":{"utilization":0}})");
        r.ask_usage();
        CHECK(r.look() == 1 && (r.shown() == Shown{old}));
        r.clock.now += 3 * 60 * 60000;
        r.usage_says(R"({"seven_day":{"utilization":19},"seven_day_fable":{"utilization":14}})");
    };
    {   // Two conversations on the account ask; the lookup is one. What is said meanwhile stands after the card.
        Rig r(true, record_of(1, kStart));
        with_old(r);
        r.second_session();
        r.ask_usage();
        r.ask_usage("8");
        (void)r.eng->tick_bus();
        CHECK((r.shown() == Shown{old, old}) && (r.shown("8") == Shown{old}));
        CHECK(r.eng->drivers().append_answer("7", "said after it").is_ok());
        (void)r.jobs();
        CHECK((r.shown() == Shown{old, fresh, "said after it"}) && (r.shown("8") == Shown{fresh}));
        CHECK(r.looked.size() == 2);
        // Kept with its last figures.
        r.eng->close();
        r.open();
        CHECK((r.shown() == Shown{old, fresh, "said after it"}));
    }
    {   // Asked twice while it is out: each its card, both written.
        Rig r(true, record_of(1, kStart));
        with_old(r);
        r.ask_usage();
        r.ask_usage();
        CHECK(r.look() == 1 && (r.shown() == Shown{old, fresh, fresh}) && r.looked.size() == 2);
    }
    {   // Refused.
        Rig r(true, record_of(1, kStart));
        with_old(r);
        r.usage.script.response = fake::ok_response("{}", "500 Internal Server Error");
        r.ask_usage();
        CHECK(r.look() == 1 && (r.shown() == Shown{old, old}));
        r.clock.now += 5 * 60000;
        r.usage_says(R"({"seven_day":{"utilization":20}})");
        r.ask_usage();
        CHECK(r.look() == 1 && r.shown().size() == 3 && r.shown()[1] == old);     // not by a later one either
    }
    {   // Refused, with figures a turn brought meanwhile: known before, or not.
        for (const bool known : {true, false}) {
            Rig r(true, record_of(1, kStart));
            if (known) with_old(r);
            r.usage.script.response = fake::ok_response("{}", "500 Internal Server Error");
            r.ask_usage();
            (void)r.eng->tick_bus();
            CHECK(r.eng->drivers().usage_looked_up("work", 55, -1, -1, r.clock.now).is_ok());
            CHECK(r.jobs() == 1);
            const std::string turns = "**Usage**\nWeekly 55% used";
            CHECK((r.shown() == (known ? Shown{old, turns} : Shown{turns})));
        }
    }
    {   // However late it comes.
        Rig r(true, record_of(1, kStart));
        with_old(r);
        r.ask_usage();
        (void)r.eng->tick_bus();
        for (int i = 0; i < 4; ++i) {
            r.clock.now += 20000;
            (void)r.eng->tick_bus();
            CHECK((r.shown() == Shown{old, old}));
        }
        CHECK(r.jobs() == 1 && (r.shown() == Shown{old, fresh}));
    }
    {   // The conversation is cleared meanwhile: the card is gone, and none comes.
        Rig r(true, record_of(1, kStart));
        with_old(r);
        r.ask_usage();
        (void)r.eng->tick_bus();
        CHECK(r.eng->drivers().clear_session_context("7").is_ok());
        const auto before = r.shown();
        CHECK(r.jobs() == 1 && r.shown() == before);
    }
}

// The person's switch to such an account asks as /usage does, and shows nothing by itself.
void a_switch_to_an_idle_account_renews_it() {
    Rig r(true, record_of(1, kStart));
    r.move_to("spare");
    r.clock.now += 24 * kHour;
    r.move_to("work");
    CHECK(r.look() == 0);  // the server's own move asks nothing
    r.eng->account_chosen("7");
    CHECK(r.look() >= 1);
    (void)r.jobs();
    CHECK(r.wire->provider.requests == 1 && r.grant() == 2 && r.looked.size() == 1);
    CHECK(r.shown().empty());
    r.ask_usage();
    CHECK(r.look() == 0);
    CHECK((r.shown() == std::vector<std::string>{kCard}));
    CHECK(r.looked.size() == 1);
}

// The person chooses another account in the middle of a turn: no conversation runs on it yet, and its login is renewed
// all the same.
void an_account_chosen_during_a_turn_is_renewed() {
    std::string spare = record_of(7, kStart);
    const std::string whose = "person@example.test";
    spare.replace(spare.find(whose), whose.size(), "spare@example.test");
    Rig r(true, record_of(1, kStart + 24 * kHour), "Person@Example.test", spare);
    r.wire->provider.live = {7};
    r.eng->close();
    r.put("nexus-config/driver-launch.json",
          "{\"version\":1,\"binaries\":{\"claude\":\"" + (r.base / "bin/claude").generic_string() + "\"}}");
    r.open();
    CHECK(r.person("hello").is_ok());
    CHECK(r.snap().open_turn != 0);
    r.clock.now += 24 * kHour;
    drv::DriverSessionManager::AccountChange change;
    change.next = {"spare", drv::Harness::Claude, (r.base / "bin/claude").string(), r.snap().config.account_home, {}, {}, false, false};
    CHECK(r.eng->drivers().set_account("7", change, r.clock.now).is_ok());
    CHECK(r.snap().config.account == "work" && r.snap().shown_account() == "spare");
    r.eng->account_chosen("7");
    (void)r.look();
    CHECK(r.wire->provider.requests == 1 && r.wire->provider.last_body.find(refresh_of(7)) != std::string::npos);
    CHECK(r.stored("SPARE").refresh_token.view_utf8() == refresh_of(r.wire->provider.minted) && r.grant() == 1);
}

// Two looks and a prompt while the renewal is out: one renewal, one lookup, each /usage answered, and the prompt goes.
void looks_and_a_prompt_share_one_renewal() {
    Rig r(true, record_of(1, kStart));
    r.clock.now += 24 * kHour;
    r.ask_usage();
    r.ask_usage();
    bool during = false;
    r.wire->on_answered = [&] {
        during = true;
        CHECK(r.person("hello").is_ok());
        CHECK(r.host.tokens.empty());
    };
    CHECK(r.look() >= 1);
    (void)r.jobs();
    CHECK(during && r.wire->provider.requests == 1 && r.looked.size() == 1);
    CHECK((r.host.tokens == std::vector<std::string>{access_of(2)}));
    CHECK(r.host.sent("hello") == 1);
    int cards = 0;
    for (const auto& text : r.shown()) cards += text == kCard ? 1 : 0;
    CHECK(cards == 1);  // one conversation, one card, however often it asked meanwhile
}

// Whatever goes wrong, nothing is drawn, nobody is asked for a sign-in that is not needed, and nothing is tried again by
// itself. A request whose answer was lost is sent again once at the most, whoever asks (ClaudeRenewal.tla).
void a_look_that_fails_draws_nothing() {
    {   // The provider cannot be reached.
        Rig r(true, record_of(1, kStart));
        r.clock.now += 24 * kHour;
        r.wire->backend.script.connect_ok = false;
        r.ask_usage();
        CHECK(r.look() == 1);
        for (int i = 0; i < 5; ++i) CHECK(r.look(60000) == 0);
        CHECK(r.shown().empty() && r.looked.empty() && !r.snap().sign_in_held);
        r.wire->backend.script.connect_ok = true;
        r.ask_usage();
        CHECK(r.look() >= 1);
        (void)r.jobs();
        CHECK((r.shown() == std::vector<std::string>{kCard}));
        CHECK(r.wire->provider.requests == 1);
    }
    {   // The renewal's answer is lost: the token may be spent.
        Rig r(true, record_of(1, kStart));
        r.clock.now += 24 * kHour;
        r.wire->provider.mood = Mood::lost;
        r.ask_usage();
        CHECK(r.look() == 1);
        for (int i = 0; i < 5; ++i) CHECK(r.look(60000) == 0);
        CHECK(r.wire->provider.requests == 1 && r.shown().empty());
        for (int i = 0; i < 4; ++i) {
            r.ask_usage();
            (void)r.look(60000);
        }
        CHECK(r.wire->provider.requests == 2);  // the one resend, never a third
        // The login may be lost: the log's alone. Nobody's turn was refused, and the next start asks for the sign-in.
        CHECK(r.shown().empty() && r.looked.empty() && !r.snap().sign_in_held && !r.eng->drivers().account_signed_out("work"));
        CHECK(r.person("hello").is_ok());
        for (int i = 0; i < 3; ++i) (void)r.look(1000);
        CHECK(r.snap().sign_in_held && r.wire->provider.requests == 2 && r.host.tokens.empty());
    }
    for (const std::string& answer : {fake::ok_response("{}", "401 Unauthorized"), fake::ok_response("not json"),
                                      fake::ok_response("{}")}) {
        Rig r(true, record_of(1, kStart));
        r.usage.script.response = answer;
        r.ask_usage();
        CHECK(r.look() == 1);
        CHECK(r.looked.size() == 1 && r.shown().empty() && !r.snap().sign_in_held && r.wire->provider.requests == 0);
    }
    {   // Nothing is known, so nothing is drawn; the card comes when the lookup has read, however late.
        Rig r(true, record_of(1, kStart));
        r.ask_usage();
        (void)r.eng->tick_bus();
        r.clock.now += 60000;
        (void)r.eng->tick_bus();
        CHECK(r.shown().empty() && r.jobs() == 1);
        CHECK((r.shown() == std::vector<std::string>{kCard}) && r.looked.size() == 1);
    }
}

// /usage alone never signs an account out: a login its renewal finds ended by the provider is the log's, and the last
// reading shows. A driver's start that waits for the same renewal still asks for the sign-in.
void a_look_signs_nobody_out() {
    Rig r(true, record_of(1, kStart));
    r.ask_usage();
    CHECK(r.look() == 1 && (r.shown() == std::vector<std::string>{kCard}));
    r.clock.now += 24 * kHour;
    r.wire->provider.live.clear();
    for (std::size_t i = 0; i < 2; ++i) {
        r.ask_usage();
        (void)r.look();
        (void)r.look(1000);
        CHECK(!r.snap().sign_in_held && !r.eng->drivers().account_signed_out("work"));
        CHECK(r.shown().size() == i + 2 && r.shown().back() == kCard);
        CHECK(r.wire->provider.requests == 1);  // asked of the provider once; the journal says it after that
    }
    CHECK(r.person("hello").is_ok());
    for (int i = 0; i < 3; ++i) (void)r.look(1000);
    CHECK(r.snap().sign_in_held && r.wire->provider.requests == 1);

    Rig both(true, record_of(1, kStart));
    both.clock.now += 24 * kHour;
    both.wire->provider.live.clear();
    CHECK(both.person("hello").is_ok());
    both.ask_usage();
    (void)both.look();
    CHECK(both.snap().sign_in_held && both.wire->provider.requests == 1);
}

// A card is of the account it was asked on: it gets that account's figures wherever its conversation is by then, and never
// another's. One that was not drawn yet (nothing was known) is not drawn under another account.
void a_card_belongs_to_the_account_it_was_asked_on() {
    std::string spare = record_of(7, kStart + 24 * kHour);
    const std::string whose = "person@example.test";
    spare.replace(spare.find(whose), whose.size(), "spare@example.test");
    const auto used = [](int weekly) { return "{\"seven_day\":{\"utilization\":" + std::to_string(weekly) + "}}"; };
    const auto card = [](int weekly) { return "**Usage**\nWeekly " + std::to_string(weekly) + "% used"; };
    using Shown = std::vector<std::string>;
    for (const bool person : {true, false}) {   // whose move it is: the person's asks for the account's usage
        for (const bool known : {true, false}) {
            Rig r(true, record_of(1, kStart + 24 * kHour), "Person@Example.test", spare);
            r.clock.now += 24 * kHour;
            Shown shown;
            if (known) {
                r.usage_says(used(10));
                r.ask_usage();
                CHECK(r.look() == 1);
                shown = {card(10)};
                r.clock.now += kHour;
            }
            r.usage_says(used(19));
            r.ask_usage();
            (void)r.eng->tick_bus();
            if (known) shown.push_back(card(10));
            CHECK(r.shown() == shown);
            r.move_to("spare");
            if (person) r.eng->account_chosen("7");
            CHECK(r.eng->shared_async_jobs()->run_next_manual_work());     // work's lookup ends first
            (void)r.eng->drain_async_completions();
            if (known) shown.back() = card(19);
            CHECK(r.shown() == shown);
            r.usage_says(used(83));
            (void)r.jobs();
            CHECK(r.shown() == shown);      // spare's lookup writes no card of work's
            r.ask_usage();
            (void)r.look();
            shown.push_back(card(83));
            CHECK(r.shown() == shown);
        }
    }
}

// Asked on work, whose renewal is out; then on spare, looked up a minute ago: spare's figures at once, and no card more
// when work's lookup ends.
void asked_again_on_another_account_draws_one_card() {
    std::string spare = record_of(7, kStart + 24 * kHour);
    const std::string whose = "person@example.test";
    spare.replace(spare.find(whose), whose.size(), "spare@example.test");
    Rig r(true, record_of(1, kStart), "Person@Example.test", spare);
    r.clock.now += 24 * kHour;
    r.usage_says(R"({"seven_day":{"utilization":83}})");
    r.move_to("spare");
    r.eng->account_chosen("7");
    (void)r.jobs();
    r.move_to("work");
    r.clock.now += 60000;
    r.ask_usage();
    (void)r.eng->tick_bus();        // work's renewal is out
    r.move_to("spare");
    r.eng->account_chosen("7");
    CHECK(r.looked.size() == 1 && r.shown().empty());
    r.ask_usage();
    (void)r.eng->tick_bus();
    CHECK(r.shown().size() == 1);
    for (int i = 0; i < 3; ++i) {
        (void)r.jobs();
        (void)r.eng->tick_bus();
    }
    CHECK(r.looked.size() == 2 && r.shown().size() == 1);
}

// A token refused while a lookup is out is renewed at once, as ever; and a signed-out account is not looked up.
void a_look_never_holds_back_a_refusal() {
    Rig r(true, record_of(1, kStart));
    CHECK(r.person("prompt-one").is_ok());
    // Finish the first periodic check so only the usage lookup is outstanding when the driver refuses.
    CHECK(r.look() == 1);
    CHECK(r.wire->provider.requests == 0);
    r.ask_usage();
    (void)r.eng->tick_bus();                                // the lookup is out: its job has not run
    r.refuse();
    r.clock.now += 1000;
    (void)r.eng->tick_bus();
    CHECK(r.jobs() == 2);
    CHECK(r.looked.size() == 1);
    CHECK(r.grant() == 2 && r.wire->provider.requests == 1);

    Rig gone(true, record_of(1, kStart));
    gone.clock.now += 9 * kHour;
    gone.wire->provider.live.clear();
    CHECK(gone.person("first").is_ok());
    CHECK(gone.look() == 1);
    CHECK(gone.snap().sign_in_held);
    gone.ask_usage();
    CHECK(gone.look() == 0);
    CHECK(gone.looked.empty() && gone.wire->provider.requests == 1);
}

// When the first periodic check is still queued, it already has its instructions. A refusal caught
// by that check is answered on the next tick, without waiting for the next periodic check.
void a_refusal_during_a_queued_check_is_not_lost() {
    Rig r(true, record_of(1, kStart));
    CHECK(r.person("prompt-one").is_ok());
    r.ask_usage();
    (void)r.eng->tick_bus();
    r.refuse();
    r.clock.now += 1000;
    (void)r.eng->tick_bus();
    CHECK(r.jobs() == 2);  // usage and the ordinary check of a fresh token
    CHECK(r.looked.size() == 1 && r.grant() == 1 && r.wire->provider.requests == 0);
    CHECK(r.look() == 1);  // forced, with no further advance of the clock
    CHECK(r.grant() == 2 && r.wire->provider.requests == 1);
}

// The server's ordered stop. Nothing starts after it. A run that is still connecting sends nothing and its login is as it
// was; one whose request has left saves its answer. While one is out the server can say how long it may take.
void a_stop_starts_nothing_and_saves_what_left() {
    {   // Asked before it: no run and no lookup starts, whoever waits.
        Rig r(true, record_of(1, kStart));
        r.clock.now += 9 * kHour;
        CHECK(r.eng->claude_renewals_left_ms() == 0);
        r.eng->stop_claude_renewals();
        CHECK(r.person("first").is_ok());
        r.ask_usage();
        CHECK(r.look() == 0 && r.look(60000) == 0);
        CHECK(r.wire->provider.requests == 0 && r.looked.empty() && r.grant() == 1 && r.snap().queue.size() == 1);
    }
    {   // Told before its job ran, or as it connects: nothing is sent, and nothing in the record says that it was.
        for (const bool connecting : {false, true}) {
            Rig r(true, record_of(1, kStart));
            r.clock.now += 9 * kHour;
            CHECK(r.person("first").is_ok());
            (void)r.eng->tick_bus();
            CHECK(r.eng->claude_renewals_left_ms() == engine::kRenewalWorstMs);
            r.clock.now += kHour;  // a long wait in the queue, or the wall clock moved: it has not begun
            CHECK(r.eng->claude_renewals_left_ms() == engine::kRenewalWorstMs);
            const auto was = r.wire->backend.script.on_op;
            if (connecting) {
                r.wire->backend.script.on_op = [&](const char* op) {
                    was(op);
                    if (std::string(op) == "connect") r.eng->stop_claude_renewals();
                };
            } else {
                r.eng->stop_claude_renewals();
                CHECK(r.eng->claude_renewals_left_ms() == engine::kRenewalStopMs);
            }
            CHECK(r.jobs() == 1);
            CHECK(r.eng->claude_renewals_left_ms() == 0);
            CHECK(r.wire->provider.requests == 0 && r.grant() == 1 && r.stored_phase() == engine::RenewalPhase::rest);
            CHECK(!r.snap().sign_in_held);
        }
    }
    {   // Told while the provider has the request: the answer is saved, then the server ends, and the next one goes on.
        Rig r(true, record_of(1, kStart));
        r.clock.now += 9 * kHour;
        CHECK(r.person("first").is_ok());
        (void)r.eng->tick_bus();
        r.clock.now += kHour;
        bool during = false;
        r.wire->on_answered = [&] {
            during = true;
            r.eng->stop_claude_renewals();
            CHECK(r.stored_phase() == engine::RenewalPhase::sending);
            const auto left = r.eng->claude_renewals_left_ms();  // counted from the request, not from the queue
            CHECK(left > engine::kRenewalWorstMs / 2 && left <= engine::kRenewalWorstMs);
        };
        while (r.eng->shared_async_jobs()->run_next_manual_work()) {
        }
        CHECK(during && r.eng->claude_renewals_left_ms() == 0);
        CHECK(r.grant() == 2 && r.stored_phase() == engine::RenewalPhase::rest);
        r.eng->close();
        r.host.tokens.clear();
        r.wire->on_answered = {};
        r.open();
        CHECK(r.person("again").is_ok());
        CHECK((r.host.tokens == std::vector<std::string>{access_of(2)}));
        CHECK(r.wire->provider.requests == 1);
    }
}

// Exercise the stop itself and the time it gives the host. The manual executor runs the stop inside
// the fake provider's callback, so it cannot join this stack. Hold its coordinator until
// the callback returns and the worker has finished saving, then reopen the record in another engine.
void a_stop_tells_the_parent_only_after_commit() {
    for (const bool committed : {false, true}) {
        Rig r(true, record_of(1, kStart));
        r.clock.now += 9 * kHour;
        CHECK(r.person("first").is_ok());
        (void)r.eng->tick_bus();
        std::vector<std::uint64_t> notices;
        const auto saving = [&](std::uint64_t left) { notices.push_back(left); };
        const auto jobs = r.eng->shared_async_jobs();
        if (!committed) {
            r.eng->stop(saving);
            CHECK((notices == std::vector<std::uint64_t>{0}) && !jobs->run_next_manual_work());
            CHECK(r.wire->provider.requests == 0 && r.grant() == 1);
            r.eng->stop(saving);  // closed by now: it still says so, and nobody waits for a word that never comes
            CHECK((notices == std::vector<std::uint64_t>{0, 0}));
            continue;
        }
        bool stopped = false;
        r.wire->on_answered = [&] {
            r.eng->stop(saving);
            // Counted from the request, a moment ago.
            CHECK(notices.size() == 1 && notices.front() > engine::kRenewalWorstMs / 2 && notices.front() <= engine::kRenewalWorstMs);
            stopped = true;
        };
        while (jobs->run_next_manual_work()) {}
        CHECK(stopped && r.grant() == 2 && r.stored_phase() == engine::RenewalPhase::rest);
        r.wire->on_answered = {};
        r.open();
        CHECK(r.person("again").is_ok());
        CHECK((r.host.tokens == std::vector<std::string>{access_of(2)}));
        CHECK(r.wire->provider.requests == 1);
    }
}

// What nexus cannot get past alone is said in the account's open tabs, and in no closed one.
void a_closed_tab_is_told_nothing() {
    for (const bool open : {true, false}) {
        Rig r(true, record_of(1, kStart));
        r.put("bin/claude", "#!/bin/sh\nexit 0\n");
        CHECK(r.person("prompt-one").is_ok());
        r.refuse();
        r.eng->drivers().set_live_session([open](const std::string&) { return open; });
        (void)r.look();
        std::size_t told = 0;
        for (const auto& item : r.snap().transcript) told += item.text.find("nexus cannot renew") != std::string::npos ? 1 : 0;
        CHECK(told == (open ? 1u : 0u));
    }
}

// A start waits for a renewal the provider puts off. The pace slows after ten in a row; and once the tab that waited is
// closed, nobody waits and nothing more is sent.
void a_renewal_nobody_waits_for_is_not_tried_again() {
    Rig r(true, record_of(1, kStart));
    r.clock.now += 9 * kHour;
    r.wire->provider.mood = Mood::busy;
    CHECK(r.person("first").is_ok());
    CHECK(r.look() == 1);
    for (int i = 1; i < 10; ++i) CHECK(r.look(60000) == 1);
    CHECK(r.look(60000) == 1 && r.wire->provider.requests == 11);
    for (int i = 0; i < 4; ++i) CHECK(r.look(60000) == 0);
    CHECK(r.look(60000) == 1 && r.wire->provider.requests == 12);
    bool open = true;
    r.eng->drivers().set_live_session([&](const std::string&) { return open; });
    open = false;
    for (int i = 0; i < 20; ++i) CHECK(r.look(60000) == 0);
    CHECK(r.wire->provider.requests == 12 && r.grant() == 1);
    // Opened again and prompted, it asks again, and goes.
    open = true;
    r.wire->provider.mood = Mood::grant;
    CHECK(r.person("again").is_ok());
    for (int i = 0; i < 6 && r.grant() == 1; ++i) (void)r.look(60000);
    CHECK(r.grant() == 2 && r.host.sent("first") == 1);
}

// The answer as v1's helper read it (tests/server/test_verified_claude.py): percentages rounded up, the limits list over
// the windows, and the latest reset of the account's own windows that are used up.
void the_usage_answer_is_read_as_v1_did() {
    const auto read = [](const char* body) { return engine::read_claude_usage(body); };
    auto got = read(R"({"seven_day":{"utilization":99.1,"resets_at":"2027-01-20T00:00:00Z"},"five_hour":{"utilization":100,"resets_at":"2027-01-15T08:00:00.25+00:00"},
        "limits":[{"kind":"weekly_all","percent":41},{"kind":"weekly_scoped","percent":100,"resets_at":"2028-01-01T00:00:00Z","scope":{"model":{"display_name":"FABLE"}}},
                  {"kind":"weekly_scoped","percent":3,"scope":{"model":{"display_name":"Opus"}}},{"kind":"weekly_all","percent":"x"},7]})");
    CHECK(got && got->weekly == 41 && got->fable == 100 && got->short_window == 100 && got->reset_s == 1800000001ULL);
    got = read(R"({"seven_day":null,"five_hour":{"utilization":101},"limits":null})");
    CHECK(got && !got->any() && got->reset_s == 0);
    CHECK(!read("[]") && !read("") && !read("{"));
    CHECK(engine::claude_reset_instant("1970-01-02T01:00:00+01:00") == 86400);
    CHECK(engine::claude_reset_instant("2027-01-15T08:00:00") == 1800000000ULL);
    for (const char* bad : {"", "2027-02-30T00:00:00Z", "2027-01-15T24:00:00Z", "2027-01-15", "2027-01-15T08:00:00Zx", "1960-01-01T00:00:00Z"})
        CHECK(engine::claude_reset_instant(bad) == 0);
}

// One lookup in five minutes, and one more once the account's reset time has come.
void one_look_in_five_minutes_but_for_a_reset() {
    engine::ClaudeUsageAsks asks;
    const engine::ClaudeUsageAsks::On on = [](const std::string&) { return std::string("a"); };
    const std::uint64_t t = 1'800'000'000'000ULL;
    CHECK(asks.ask("a", t));
    asks.sent("a", t);
    CHECK(!asks.ask("a", t + 1) && asks.ask("b", t + 1));
    asks.shows("a", "7", 1);
    const auto ended = asks.over("a", (t + 60000) / 1000, on);
    CHECK(ended.size() == 1 && ended[0].session == "7" && ended[0].card == 1);
    CHECK(!asks.ask("a", t + 59999) && asks.ask("a", t + 60000));
    asks.sent("a", t + 60000);
    CHECK(asks.over("a", std::nullopt, on).empty());
    CHECK(!asks.ask("a", t + 60001) && !asks.ask("a", t + 359999) && asks.ask("a", t + 360000));
}

// A server brought over from v1, before the person's word (import_hold.h): a login past half its life, a prompt that waits
// and a /usage typed in the window. Nothing is renewed, looked up or started, for days, and over a restart: a renewal here
// would end v1's own copy of the login. With the word each is done, once.
void an_import_that_is_held_uses_no_login() {
    Rig r(true, record_of(1, kStart));
    drv::SessionSnapshot waiting = r.snap();
    waiting.queue.push_back({"first", false, false});
    CHECK(r.eng->store().transact([&](store::Transaction& tx) {
        if (auto s = tx.put(engine::kImportHoldKind, engine::kImportHoldKey, store::Bytes{'1'}); !s.is_ok()) return s;
        return tx.put(std::string(drv::DriverSessionManager::kSessionKind), "7", drv::encode_session_record(waiting),
                      store::SchemaVersion{1, 1, 1});
    }).is_ok());
    const auto restart = [&] {
        r.eng->close();
        r.eng.reset();
        r.open();
    };
    restart();
    CHECK(r.eng->import_held() && r.snap().queue.size() == 1);
    r.ask_usage();
    r.eng->account_chosen("7");
    for (int day = 0; day < 3; ++day) {
        for (int i = 0; i < 24; ++i) CHECK(r.look(kHour) == 0);
        CHECK(r.host.tokens.empty() && r.wire->provider.requests == 0 && r.looked.empty() && r.grant() == 1);
        CHECK(r.snap().queue.size() == 1 && r.shown().empty());
        restart();
    }
    r.put(engine::kImportGoFile, "");
    for (int i = 0; i < 10 && r.host.sent("first") == 0; ++i) (void)r.look(1000);
    CHECK(!r.eng->import_held());
    CHECK(r.wire->provider.requests == 1 && r.grant() == 2);
    CHECK((r.host.tokens == std::vector<std::string>{access_of(2)}));
    CHECK(r.host.sent("first") == 1);
}

// Which cards a lookup's end writes: those asked on its account, once each.
void a_lookups_end_writes_the_cards_asked_on_it() {
    engine::ClaudeUsageAsks asks;
    std::string at = "a";
    const auto ends = [&](const std::string& account, bool read = true) {
        std::string out;
        for (const auto& c : asks.over(account, read ? std::make_optional<std::uint64_t>(0) : std::nullopt,
                                       [&](const std::string&) { return at; }))
            out += c.session + ":" + std::to_string(c.card) + " ";
        return out;
    };
    asks.shows("a", "7", 1);
    asks.shows("a", "8", 2);
    asks.shows("b", "7", 3);
    at = "b";
    CHECK(ends("b") == "7:3 " && ends("a") == "7:1 8:2 " && ends("a").empty() && ends("b").empty());
    asks.shows("a", "7", 4);
    CHECK(ends("a", false) == "7:4 " && ends("a").empty());  // nothing read: with what is known, once
    at = "a";
    asks.shows("a", "7", 0);
    asks.shows("a", "7", 0);
    CHECK(asks.open("a", "7") && ends("a") == "7:0 " && !asks.open("a", "7"));     // no card yet: one is owed
    asks.shows("a", "7", 0);
    asks.shows("a", "7", 5);
    CHECK(ends("a") == "7:5 ");                              // drawn meanwhile: none is owed
    asks.shows("a", "7", 0);
    at = "b";
    CHECK(ends("a").empty());
}

// A renewal that only a look wanted, and that was put off, is not one of the five in a row that the sessions are told of.
void a_looks_renewal_put_off_is_not_counted() {
    engine::ClaudeRenewals book;
    std::uint64_t now = 1'800'000'000'000ULL;
    for (int i = 0; i < 6; ++i) {
        book.look("a");
        now += engine::ClaudeRenewals::kLookMs;
        CHECK(book.due({}, now).size() == 1);
        const auto end = book.ended("a", engine::RenewalOutcome::deferred, now);
        CHECK(end.look_alone && !end.tell);
    }
    book.ended_token("a");
    for (int i = 1; i <= engine::ClaudeRenewals::kDeferredTell; ++i) {
        now += engine::ClaudeRenewals::kLookMs;
        CHECK(book.due({}, now).size() == 1);
        const auto end = book.ended("a", engine::RenewalOutcome::deferred, now);
        CHECK(!end.look_alone && end.tell == (i == engine::ClaudeRenewals::kDeferredTell));
    }
}

}  // namespace

int main() {
    the_usage_answer_is_read_as_v1_did();
    one_look_in_five_minutes_but_for_a_reset();
    a_lookups_end_writes_the_cards_asked_on_it();
    a_looks_renewal_put_off_is_not_counted();
    usage_of_an_idle_account_is_renewed_and_shown();
    a_card_shows_at_once_and_is_written_again();
    a_switch_to_an_idle_account_renews_it();
    an_account_chosen_during_a_turn_is_renewed();
    looks_and_a_prompt_share_one_renewal();
    a_look_that_fails_draws_nothing();
    a_look_signs_nobody_out();
    a_card_belongs_to_the_account_it_was_asked_on();
    asked_again_on_another_account_draws_one_card();
    a_look_never_holds_back_a_refusal();
    a_renewal_nobody_waits_for_is_not_tried_again();
    a_closed_tab_is_told_nothing();
    a_refusal_during_a_queued_check_is_not_lost();
    a_stop_starts_nothing_and_saves_what_left();
    a_stop_tells_the_parent_only_after_commit();
    from_the_imported_record_to_a_turn();
    an_import_that_is_held_uses_no_login();
    an_account_with_an_email_never_falls_back();
    a_start_on_an_ended_token_waits_for_the_renewal();
    renewed_while_idle_and_never_under_a_turn();
    a_prompt_during_the_renewal_waits();
    a_refused_token_is_renewed_before_anyone_is_asked();
    a_revoked_login_asks_and_a_sign_in_releases();
    a_server_that_ended_mid_renewal();
    a_lost_login_outlives_a_restart();
    no_settings_never_shuts_the_person_out();
    old_tokens_leave_the_redactor();
    return check::finish("engine_claude_renewal_test");
}
