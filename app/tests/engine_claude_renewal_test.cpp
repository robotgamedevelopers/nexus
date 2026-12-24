// A Claude account with an email, from the record the importer leaves in the vault to a started turn, through the real
// engine: which login a start is handed, its renewal on the job coordinator, what waits for it, and who is asked to
// sign in. Made-up tokens, a stand-in process host, a fake provider, the coordinator's manual executor: no socket, no
// thread, no real time. POSIX only (the token's descriptor).
#include "app/engine/async_jobs.h"
#include "app/engine/claude_token.h"
#include "app/engine/engine.h"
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
    std::unique_ptr<engine::UnifiedServerEngine> eng;
    std::string home;

    // `with_email`: the account's accounts.json entry has one. `record`: verified-claude.json as the importer brings it.
    Rig(bool with_email, const std::string& record, const std::string& email = "Person@Example.test") {
        base = fs::temp_directory_path() / ("nexus-claude-renewal-" + std::to_string(std::random_device{}()));
        fs::create_directories(base / "nexus-config");
        put("nexus-config/accounts.json", "{\"version\":3,\"owner\":\"pat\",\"accounts\":[{\"name\":\"work\",\"provider\":"
            "\"claude\",\"billing\":\"subscription\"" + (with_email ? ",\"email\":\"" + email + "\"" : std::string()) + "}]}");
        put("nexus-config/ais.json", "{\"version\":2,\"ais\":[{\"name\":\"emma\",\"accounts\":[\"work\"],\"admin\":true}]}");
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
        open();
    }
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
    const drv::SessionSnapshot& snap() { return *eng->drivers().session("7"); }
    drv::Status person(const std::string& words) { return eng->drivers().submit_prompt("7", words, nullptr, false, clock.now); }
    // One look of the loop, and any run it started, to its end.
    int look(std::uint64_t later = 0) {
        clock.now += later;
        (void)eng->tick_bus();
        return jobs();
    }
    int jobs() {
        int ran = 0;
        while (eng->shared_async_jobs()->run_next_manual_work()) ++ran;
        (void)eng->drain_async_completions();
        return ran;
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
        vault::VaultStore store((base / "vault").string());
        vault::PqIdentity id;
        vault::SecretBytes rec;
        engine::ClaudeSignIn got;
        std::string why;
        CHECK(store.load(false).ok() && store.load_local_identity("server", id).ok());
        CHECK(store.unwrap_secret({}, "server", "ACCT_WORK_VERIFIED_CLAUDE_JSON", id, rec).ok());
        CHECK_MSG(engine::read_claude_sign_in(rec, got, why), why);
        const std::string t(got.refresh_token.view_utf8());
        return std::atoi(t.c_str() + std::string("made-up-refresh-token-number-").size());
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

}  // namespace

int main() {
    from_the_imported_record_to_a_turn();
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
