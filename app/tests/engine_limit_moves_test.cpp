// A session at a limit, through the whole engine (app/engine/limit_moves.cpp over app/drivers/limit_moves.cpp): which
// account or model the server takes, by ais.json, accounts.json, the logins that are here and what is known to be out,
// and what the conversation says of it. Made-up names and tokens, a stand-in process host, everything under the test's
// own directory.
#include "app/engine/bus_wake_sink.h"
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
using Waits = drv::SessionSnapshot::Limit::Waits;

constexpr std::uint64_t kStartMs = 1'800'000'000'000ULL;
std::string g_repo;     // for scripts/
constexpr std::string_view kUnfinished = "Continue the unfinished request below";

class Host final : public drv::MockProcessHost {
public:
    std::vector<std::string> lines;
    Host() {
        set_reply_handler([this](std::string_view line) {
            lines.emplace_back(line);
            return std::vector<std::string>{};
        });
    }
    std::size_t sent(std::string_view words) const {
        std::size_t n = 0;
        for (const auto& l : lines) n += l.find(words) != std::string::npos ? 1u : 0u;
        return n;
    }
};

struct Server {
    fs::path base;
    std::unique_ptr<Host> host;
    bus::ManualClock clock{kStartMs};
    std::unique_ptr<engine::UnifiedServerEngine> eng;
    std::string tab;

    // bo's accounts, in ais.json's order: a and b are Claude's, c is Codex's, paid is Claude's and billed by use.
    explicit Server(const std::string& name, const std::string& bo = R"(["a","b"])", bool codex_login = false)
        : base(fs::absolute("limit-" + name)) {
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
        const auto account = [](const std::string& n, const std::string& provider, const std::string& billing, const std::string& more) {
            return "{\"name\":\"" + n + "\",\"provider\":\"" + provider + "\",\"billing\":\"" + billing + "\"" + more + "}";
        };
        put("nexus-config/accounts.json",
            "{\"version\":3,\"owner\":\"pat\",\"accounts\":[" + account("a", "claude", "subscription", "") + "," +
                account("b", "claude", "subscription", ",\"label\":\"Second\"") + "," + account("c", "codex", "subscription", "") + "," +
                account("paid", "claude", "api", "") + "]}");
        put("nexus-config/ais.json", "{\"version\":2,\"ais\":[{\"name\":\"bo\",\"accounts\":" + bo + ",\"admin\":true}]}");
        if (codex_login) {
            fs::create_directories(base / "harness-accounts/codex/bo/c/.codex");
            put("harness-accounts/codex/bo/c/.codex/auth.json", "{\"made\":\"up\"}");
        }
        test::store_claude_fixture_tokens(base / "nexus-config");
        open();
        tab = eng->drivers().session_ids().front();
        auto cfg = snap().config;
        cfg.model = "fable";
        CHECK(eng->drivers().create_or_update_session(cfg).is_ok());
    }
    ~Server() {
        if (eng) eng->close();
        std::error_code ec;
        fs::remove_all(base, ec);
    }
    void put(const std::string& rel, const std::string& text) { std::ofstream(base / rel) << text; }
    void open() {
        if (eng) eng->close();
        eng.reset();
        host = std::make_unique<Host>();
        engine::EngineConfig cfg;
        cfg.state_dir = base.string();
        cfg.game_dir = g_repo;
        cfg.driver_process_host_override = host.get();
        cfg.clock_override = &clock;
        cfg.wall_exec_bin = (base / "bin/nexus-wall-exec").string();
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        const auto st = eng->open();
        CHECK_MSG(st.ok(), st.what);
    }
    const drv::SessionSnapshot& snap() { return *eng->drivers().session(tab); }
    void tick(int times = 4) {
        while (times-- > 0) {
            clock.advance(10);
            (void)eng->tick_bus();
        }
    }
    void send(const std::string& words) {
        CHECK(eng->drivers().submit_prompt(tab, words, nullptr, false, clock.now_ms()).is_ok());
    }
    // The open turn is refused: the window that is out, then the result.
    void limit(const std::string& window = "five_hour", std::uint64_t reset_s = 0) {
        host->enqueue_stdout_all(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":")" + window +
                                 "\"" + (reset_s ? ",\"resetsAt\":" + std::to_string(reset_s) : std::string()) + "}}");
        host->enqueue_stdout_all(R"({"type":"result","subtype":"success","is_error":true,"result":"limit reached","session_id":"v"})");
        tick();
    }
    void answer() {
        host->enqueue_stdout_all(R"({"type":"result","subtype":"success","is_error":false,"result":"x","session_id":"v"})");
        tick();
    }
    std::string notices() {
        std::string all;
        for (const auto& t : snap().transcript) {
            if (t.kind == drv::SessionSnapshot::TranscriptItem::Kind::Notice) all += t.text + "|";
        }
        return all;
    }
};

// To the next account in ais.json's order, the request once, and v1's line; back round when that one is out in turn and
// the first has reset; and when both are out the request waits, the session red.
void moves_and_is_left() {
    Server s("moves");
    s.send("words-one");
    s.tick();
    s.limit("five_hour", kStartMs / 1000 + 3600);
    CHECK(s.snap().config.account == "b" && s.snap().open_turn != 0 && s.host->sent(kUnfinished) == 1);
    CHECK_MSG(s.notices() == "Switched to Second|", s.notices());
    s.limit("five_hour", kStartMs / 1000 + 7200);
    CHECK(s.snap().config.account == "b" && s.snap().open_turn == 0 && s.snap().limit.waits == Waits::Left);
    CHECK(s.snap().queue.size() == 1 && s.snap().queue.front().text == "words-one");
    s.tick(50);
    CHECK(s.host->sent(kUnfinished) == 1 && s.notices() == "Switched to Second|");
    s.open();           // what is out is in the book: a restart tries neither again
    s.tick(20);
    CHECK(s.host->sent(kUnfinished) == 0 && s.snap().open_turn == 0);
    // a has reset, b has not: the person's prompt is the check on b, and its refusal goes to a.
    s.clock.advance(3'700'000);
    s.tick();
    s.send("words-two");
    s.tick();
    CHECK(s.snap().open_turn != 0 && s.snap().config.account == "b" && s.host->sent(kUnfinished) == 1);
    s.limit("five_hour", kStartMs / 1000 + 7200);
    CHECK(s.snap().config.account == "a" && s.snap().open_turn != 0 && s.host->sent(kUnfinished) == 2);
    s.answer();
    CHECK(s.snap().open_turn != 0 && s.host->sent("words-two") >= 1);
    s.answer();
    CHECK(s.snap().open_turn == 0 && s.snap().queue.empty() && s.snap().limit.idle());
}

// With no reset said an account is taken for out for five minutes, so another tab does not go to it.
void known_out_without_a_reset() {
    Server s("unknown");
    std::uint64_t sid = 0;
    CHECK(s.eng->bus().open_session("bo", sid, {}, "local", true).ok);
    auto cfg = s.snap().config;
    cfg.session_id = std::to_string(sid);
    cfg.account = "b";
    CHECK(s.eng->drivers().create_or_update_session(cfg).is_ok());
    const std::string first = s.tab;
    s.tab = cfg.session_id;
    s.send("words-one");
    s.tick();
    s.limit();
    CHECK(s.snap().config.account == "a");
    s.answer();
    s.tab = first;
    s.send("words-two");
    s.tick();
    s.limit();
    CHECK(s.snap().config.account == "a" && s.snap().limit.waits == Waits::Left);
    s.clock.advance(5 * 60 * 1000);
    s.send("words-three");
    s.tick();
    s.limit();
    CHECK(s.snap().config.account == "b" && s.snap().open_turn != 0);
}

// An account billed by use is never taken, nor one with no login here; one of another provider is, on its own model.
void only_what_can_take_it() {
    {
        Server s("paid", R"(["a","paid","c"])");
        s.send("words-one");
        s.tick();
        s.limit();
        CHECK(s.snap().config.account == "a" && s.snap().limit.waits == Waits::Left && s.notices().empty());
    }
    Server s("codex", R"(["a","paid","c"])", /*codex_login=*/true);
    s.send("words-one");
    s.tick();
    s.limit();
    CHECK(s.snap().config.account == "c" && s.snap().config.harness == drv::Harness::Codex);
    CHECK(s.snap().config.model.empty() && s.snap().limit.waits == Waits::No && s.notices() == "Switched to c|");
}

// The account the person named stays, and its request waits.
void pinned() {
    Server s("pinned");
    CHECK(s.eng->drivers().pin_account(s.tab, true).is_ok());
    s.send("words-one");
    s.tick();
    s.limit();
    CHECK(s.snap().config.account == "a" && s.snap().limit.waits == Waits::Left && s.notices().empty());
}

// Named while the server had still to choose: the session stays there.
void pinned_before_the_choice() {
    Server s("pinned-late");
    s.send("words-one");
    s.tick();
    s.host->enqueue_stdout_all(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"five_hour"}})");
    s.host->enqueue_stdout_all(R"({"type":"result","subtype":"success","is_error":true,"result":"limit reached","session_id":"v"})");
    for (int i = 0; i < 3; ++i) CHECK(s.eng->drivers().poll_session(s.tab, 0, s.clock.now_ms()).is_ok());
    CHECK(s.snap().limit.waits == Waits::Account);
    CHECK(s.eng->drivers().pin_account(s.tab, true).is_ok());
    s.tick();
    CHECK(s.snap().config.account == "a" && s.snap().limit.waits == Waits::Left && s.notices().empty());
}

// Out of Fable: Opus on the same account, once, whether the account is named or not; out of that too, it waits.
void out_of_fable() {
    for (const bool named : {false, true}) {
        Server s(named ? "fable-named" : "fable");
        if (named) CHECK(s.eng->drivers().pin_account(s.tab, true).is_ok());
        s.send("words-one");
        s.tick();
        s.limit("seven_day_fable");
        CHECK(s.snap().config.account == "a" && s.snap().config.model == "opus" && s.snap().open_turn != 0);
        CHECK(s.host->sent(kUnfinished) == 1);
        CHECK_MSG(s.notices() == "Switched to Opus. Out of Fable credits|", s.notices());
        CHECK(s.eng->attention().desk().mark(std::stoull(s.tab)).text == "Bo switched to Opus. Out of Fable credits");
        s.limit("seven_day_fable");
        CHECK(s.snap().config.model == "opus" && s.snap().open_turn == 0 && s.snap().limit.waits == Waits::Left);
        CHECK(s.notices() == "Switched to Opus. Out of Fable credits|");
        CHECK(s.eng->drivers().session_activity(s.tab, s.clock.now_ms()) == drv::SessionActivity::Down);
    }
}

// Mail that a restart gave back stands behind a request that a limit, with no reset said, cut on a named account: another AI's
// new message is let in behind both, and all three go, in order.
void new_mail_behind_a_replay_goes_on() {
    Server s("replay");
    CHECK(s.eng->drivers().pin_account(s.tab, true).is_ok());
    s.send("words-one");
    s.tick();
    CHECK(s.snap().open_turn != 0);
    engine::EngineBusWakeSink sink(s.eng->drivers(), s.clock);
    bus::WakeDeliveryRequest mail;
    mail.session_id = std::stoull(s.tab);
    mail.recipient_ai = s.snap().config.ai_name;
    mail.peer_mail = mail.new_mail = true;
    mail.message_ids = {"m1"};
    mail.prompt = "cut-mail";
    mail.expected_attempt = 1;
    mail.replay_order = 1;
    using Outcome = bus::WakeDeliveryOutcome::Kind;
    CHECK(sink.deliver(mail).kind == Outcome::AcceptedInTurn && s.snap().queue.size() == 1);
    s.limit();
    CHECK(s.snap().limit.waits == Waits::Left && s.snap().queue.size() == 2 && s.snap().queue.front().unfinished);
    const auto before = s.host->sent("words-one");
    mail.message_ids = {"m2"};
    mail.prompt = "new-mail";
    mail.expected_attempt = 2;
    mail.replay_order = 0;
    const auto given = sink.deliver(mail);
    CHECK_MSG(given.kind == Outcome::AcceptedInTurn, given.detail);
    s.tick();
    CHECK(s.snap().open_turn != 0 && s.host->sent("words-one") > before && s.host->sent("cut-mail") == 0);
    s.answer();
    CHECK(s.host->sent("cut-mail") == 1 && s.host->sent("new-mail") == 0);
    s.answer();
    CHECK(s.host->sent("new-mail") == 1 && s.snap().queue.empty());
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    g_repo = argv[1];
    moves_and_is_left();
    known_out_without_a_reset();
    only_what_can_take_it();
    pinned();
    pinned_before_the_choice();
    out_of_fable();
    new_mail_behind_a_replay_goes_on();
    return check::finish("engine_limit_moves_test");
}
