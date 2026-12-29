// A session at a usage limit or a model's limit (app/drivers/limit_moves.cpp): its request goes on once, wherever the
// server sends it, and waits first when there is nowhere. The server's choice is made here by hand. Mock processes and a
// store in memory only: no real time, sockets or network.
#include "sessions.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;
using Kind = SessionSnapshot::TranscriptItem::Kind;
using Waits = SessionSnapshot::Limit::Waits;

int g_checks = 0;

#define CHECK(x)                                                                    \
    do {                                                                            \
        ++g_checks;                                                                 \
        if (!(x)) {                                                                 \
            std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", __LINE__, #x);    \
            std::abort();                                                           \
        }                                                                           \
    } while (0)

const char* const kResult = R"({"type":"result","subtype":"success","is_error":false,"result":"r"})";
const char* const kFailed = R"({"type":"result","subtype":"error_during_execution","is_error":true})";
const char* const kHalf = R"({"type":"assistant","message":{"id":"m","content":[{"type":"text","text":"half done"}]}})";
constexpr std::uint64_t kResetS = 1900000000;
std::string out(const std::string& window, std::uint64_t reset_s) {
    return R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":")" + window + "\"" +
           (reset_s ? ",\"resetsAt\":" + std::to_string(reset_s) : std::string()) + "}}";
}
constexpr std::string_view kUnfinished = "Continue the unfinished request below";
constexpr std::string_view kGoOn = "The session was interrupted. Please continue";

struct Rig {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    std::vector<std::string> lines;     // every line any driver was written
    std::unique_ptr<MockProcessHost> host;
    std::unique_ptr<DriverSessionManager> mgr;
    std::uint64_t now = 1000;
    bool chooser = true;

    explicit Rig(bool choose = true) : chooser(choose) {
        open();
        SessionConfig cfg;
        cfg.session_id = "1";
        cfg.ai_name = "ada";
        cfg.harness = Harness::Claude;
        cfg.account = "work";
        cfg.binary = "/bin/claude";
        cfg.account_home = "/srv/harness/claude/ada";
        cfg.model = "fable";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
    }
    void open() {
        mgr.reset();
        store.reset();
        CHECK(st::Store::open(mem, "limits", st::OpenOptions{}, store).is_ok());
        host = std::make_unique<MockProcessHost>();
        host->set_reply_handler([this](std::string_view line) {
            lines.emplace_back(line);
            return std::vector<std::string>{};
        });
        CHECK(DriverSessionManager::open(*store, *host, "srv1", "/srv", mgr).is_ok());
        mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                                 std::vector<int>&) {
            argv.insert(argv.begin(), {"/test/wall-exec", "--"});
            return Status::ok();
        });
        mgr->set_admin_authority([](const std::string&) { return true; });
        mgr->set_limit_chooser(chooser);
    }
    const SessionSnapshot& snap() const { return *mgr->session("1"); }
    void send(const std::string& text) { CHECK(mgr->submit_prompt("1", text, nullptr, false, ++now).is_ok()); }
    Status mail(const std::string& text) { return mgr->submit_prompt("1", text, nullptr, true, ++now); }
    void say(const std::string& line) {
        host->enqueue_stdout_all(line);
        poll();
    }
    void poll(int times = 1) {
        while (times-- > 0) CHECK(mgr->poll_session("1", 0, ++now).is_ok());
    }
    void limit(std::uint64_t reset_s = 0, const std::string& window = "five_hour") {
        say(out(window, reset_s));
        say(kFailed);
    }
    Status move(const std::string& account, Harness harness = Harness::Claude) {
        DriverSessionManager::AccountChange change;
        const std::string name(harness_name(harness));
        change.next = {account, harness, "/bin/" + name, "/srv/harness/" + name + "/ada", {}, {}};
        change.notice = "Switched to " + account;
        change.after_limit = true;
        return mgr->set_account("1", change, ++now);
    }
    std::size_t sent(std::string_view words, std::string_view also = {}) const {
        return static_cast<std::size_t>(std::count_if(lines.begin(), lines.end(), [&](const std::string& l) {
            return l.find(words) != std::string::npos && l.find(also) != std::string::npos;
        }));
    }
    std::string shown() const {
        std::string all;
        for (const auto& t : snap().transcript) {
            all += t.kind == Kind::UserPrompt ? "P:" : t.kind == Kind::AiText ? "A:" : t.kind == Kind::Bus ? "B:" : "N:";
            all += t.text + "|";
        }
        return all;
    }
};

// The refused request goes on on another account, once and first, with what was said, v1's words before it, and one line.
void test_goes_on_on_another_account() {
    Rig r;
    r.send("one");
    r.say(kHalf);
    r.send("two");
    r.limit(kResetS);
    CHECK(r.snap().open_turn == 0 && r.snap().limit.waits == Waits::Account);
    CHECK(r.snap().limit.tried == std::vector<std::string>{"work"});
    CHECK(r.snap().queue.size() == 2 && r.snap().queue[0].text == "one" && r.snap().queue[0].unfinished && r.snap().queue[1].text == "two");
    CHECK(r.mgr->limits_to_choose() == std::vector<std::string>{"1"});
    // Nothing opens a turn until the server has chosen.
    const auto before = r.lines.size();
    r.send("three");
    (void)r.mail("mail");
    r.poll(5);
    CHECK(r.lines.size() == before && r.snap().open_turn == 0 && r.snap().queue.front().text == "one");
    CHECK(r.move("home").is_ok());
    CHECK(r.snap().config.account == "home" && r.snap().open_turn != 0 && r.snap().limit.waits == Waits::No);
    CHECK(r.snap().limit.tried == std::vector<std::string>{"work"});        // until a turn ends
    const std::string& line = r.lines.back();
    CHECK(line.find(kUnfinished) != std::string::npos && line.find("half done") != std::string::npos);
    CHECK(line.find("fresh harness session") < line.find(kUnfinished) && line.rfind("one") > line.find(kUnfinished));
    CHECK(r.shown() == "P:one|A:half done|N:Switched to home|");
    r.say(kResult);
    CHECK(r.snap().limit.idle() && r.lines.back().find("two") != std::string::npos);
    CHECK(r.sent(kUnfinished) == 1);
}

// Another harness's account: its own model and effort, and the same request.
void test_another_provider() {
    Rig r;
    r.send("one");
    r.limit(kResetS);
    CHECK(r.move("codex-1", Harness::Codex).is_ok());
    CHECK(r.snap().config.harness == Harness::Codex && r.snap().config.model.empty() && r.snap().config.effort.empty());
    CHECK(r.snap().limit.waits == Waits::No);
    CHECK(r.snap().open_turn != 0 || (r.snap().queue.size() == 1 && r.snap().queue[0].text == "one"));  // or its thread opens first
}

// None left: the request waits first, and each thing that may have changed sends it once.
void test_left() {
    for (const std::string by : {"person", "account", "reset", "mail"}) {
        const std::uint64_t reset = by == "mail" ? 0 : kResetS;
        Rig r;
        r.send("one");
        r.limit(reset);
        CHECK(r.mgr->leave_at_limit("1").is_ok());
        CHECK(r.snap().limit.waits == Waits::Left && r.snap().limit.tried.empty() && r.mgr->limits_to_choose().empty());
        const auto before = r.lines.size();
        r.poll(20);
        r.open();       // a restart changes nothing
        r.poll(20);
        CHECK(r.lines.size() == before && r.snap().open_turn == 0 && r.snap().queue.size() == 1);
        CHECK(r.mgr->session_activity("1", r.now) == SessionActivity::Down);
        if (by == "person") {
            r.send("two");
            CHECK(r.snap().queue.size() == 1 && r.snap().queue[0].text == "two");
        } else if (by == "account") {
            CHECK(r.move("home").is_ok());
        } else if (by == "reset") {
            bool woke = false;
            r.now = kResetS * 1000 + 1;
            CHECK(r.mgr->check_session_credit_reset("1", r.now, woke).is_ok() && woke);
            r.poll(3);
        } else {
            CHECK(r.mail("mail").is_ok());
            CHECK(r.snap().queue.size() == 1 && r.snap().queue[0].text == "mail");
        }
        CHECK(r.snap().open_turn != 0 && r.sent(kUnfinished) == 1 && r.lines.back().find("one") != std::string::npos);
        // Refused again it waits again: what is behind it sends nothing by itself.
        r.limit(reset != 0 ? reset + 1000 : 0);
        CHECK(r.mgr->leave_at_limit("1").is_ok());
        const auto after = r.lines.size();
        r.poll(20);
        CHECK(r.lines.size() == after && r.snap().queue.front().text == "one" && r.snap().queue.front().unfinished);
        CHECK(r.shown().find("P:one") == r.shown().rfind("P:one"));
    }
}

// While the account's reset is known to be ahead, another AI's message waits with its sender and sends nothing.
void test_mail_before_the_reset() {
    Rig r;
    r.send("one");
    r.limit(kResetS);
    CHECK(r.mgr->leave_at_limit("1").is_ok());
    const auto before = r.lines.size();
    for (int i = 0; i < 5; ++i) (void)r.mail("mail");
    r.poll(5);
    CHECK(r.lines.size() == before && r.snap().open_turn == 0 && r.snap().limit.waits == Waits::Left);
}

// A stop lets the request go, and other AIs' mail starts nothing: only the person's next prompt does, and alone.
void test_stopped() {
    for (const bool left : {false, true}) {
        Rig r;
        r.send("one");
        r.limit();
        if (left) CHECK(r.mgr->leave_at_limit("1").is_ok());
        CHECK(r.mgr->blank_slate("1").is_ok());
        CHECK(r.snap().limit.idle() && r.snap().queue.empty() && r.mgr->limits_to_choose().empty());
        const auto before = r.lines.size();
        (void)r.mail("mail");
        r.poll(5);
        r.open();
        r.poll(5);
        CHECK(r.lines.size() == before && r.snap().open_turn == 0);
        r.send("two");
        if (r.sent("two") != 1 || r.sent(kUnfinished) != 0) {
            for (const auto& l : r.lines) std::fprintf(stderr, "  line: %s\n", l.substr(0, 400).c_str());
            std::fprintf(stderr, "  open %llu, queued %zu, shown %s\n", static_cast<unsigned long long>(r.snap().open_turn), r.snap().queue.size(), r.shown().c_str());
        }
        CHECK(r.sent("two") == 1 && r.sent(kUnfinished) == 0);
    }
}

// A model's limit: another model on the same account and in the same conversation, once for a request.
void test_model() {
    Rig r;
    r.send("one");
    r.limit(kResetS, "seven_day_fable");
    CHECK(r.snap().limit.waits == Waits::Model && !r.snap().credits.out() && r.snap().config.account == "work");
    CHECK(r.mgr->switch_model_after_limit("1", "opus", "Switched to Opus. Out of Fable credits", ++r.now).is_ok());
    r.poll(2);
    CHECK(r.snap().config.model == "opus" && r.snap().open_turn != 0 && !r.snap().last_turn_errored);
    CHECK(r.sent(kUnfinished) == 1 && r.lines.back().find("fresh harness session") == std::string::npos);
    CHECK(r.shown() == "P:one|N:Switched to Opus. Out of Fable credits|");
    r.limit(kResetS, "seven_day_fable");
    CHECK(!r.mgr->switch_model_after_limit("1", "sonnet", "again", ++r.now).is_ok());
    CHECK(r.mgr->leave_at_limit("1").is_ok() && r.mgr->session_activity("1", r.now) == SessionActivity::Down);
    r.send("two");
    CHECK(r.snap().open_turn != 0 && r.sent(kUnfinished) == 2);
}

// An account the person named is not left, and with no chooser there is none to ask.
void test_pinned() {
    for (const bool chooser : {true, false}) {
        Rig r(chooser);
        if (chooser) CHECK(r.mgr->pin_account("1", true).is_ok());
        r.send("one");
        r.limit(kResetS);
        CHECK(r.snap().limit.waits == Waits::Left && r.mgr->limits_to_choose().empty());
        r.open();
        CHECK(r.snap().account_pinned == chooser && r.snap().limit.waits == Waits::Left && r.snap().queue.size() == 1);
    }
}

// The server dies at every step of the store's in turn, from the limit to the answer on the other account. The next one
// goes on: the request is given to the other account once, or its AI is told to go on with it, never twice and never not.
void test_dies_at_every_step() {
    int steps = 0;
    for (int at = 1;; ++at) {
        Rig r;
        r.send("one");
        r.say(kHalf);
        steps = 0;
        r.mem.set_step_observer([&](const char*, const std::string&) {
            if (++steps == at) r.mem.kill();
        });
        r.host->enqueue_stdout_all(out("five_hour", kResetS));
        (void)r.mgr->poll_session("1", 0, ++r.now);
        r.host->enqueue_stdout_all(kFailed);
        (void)r.mgr->poll_session("1", 0, ++r.now);
        if (!r.mgr->limits_to_choose().empty()) (void)r.move("home");
        const bool died = steps >= at;
        r.mem.set_step_observer({});
        if (!died) break;
        r.mem.clean_reboot();
        r.open();
        for (int i = 0; i < 6; ++i) {
            r.poll();
            if (!r.mgr->limits_to_choose().empty()) CHECK(r.move("home").is_ok());
        }
        const auto given = r.sent(kUnfinished);
        const auto told = r.sent(kGoOn);
        if (given > 1 || given + told == 0) std::fprintf(stderr, "died at step %d: given %zu, told %zu\n", at, given, told);
        CHECK(given <= 1 && given + told >= 1);
        CHECK(r.snap().open_turn != 0 && r.snap().queue.empty());
        CHECK(r.shown().find("P:one") == r.shown().rfind("P:one"));
    }
    CHECK(steps > 3);
    std::printf("died at each of %d steps\n", steps);
}

}  // namespace

int main() {
    test_goes_on_on_another_account();
    test_another_provider();
    test_left();
    test_mail_before_the_reset();
    test_stopped();
    test_model();
    test_pinned();
    test_dies_at_every_step();
    std::printf("limit_moves_test: %d checks passed\n", g_checks);
    return 0;
}
