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
    r.send("words-one");
    r.say(kHalf);
    r.send("words-two");
    r.limit(kResetS);
    CHECK(r.snap().open_turn == 0 && r.snap().limit.waits == Waits::Account);
    CHECK(r.snap().limit.tried == std::vector<std::string>{"work"});
    CHECK(r.snap().queue.size() == 2 && r.snap().queue[0].text == "words-one" && r.snap().queue[0].unfinished && r.snap().queue[1].text == "words-two");
    CHECK(r.mgr->limits_to_choose() == std::vector<std::string>{"1"});
    // Nothing opens a turn until the server has chosen.
    const auto before = r.lines.size();
    r.send("words-three");
    (void)r.mail("words-mail");
    r.poll(5);
    CHECK(r.lines.size() == before && r.snap().open_turn == 0 && r.snap().queue.front().text == "words-one");
    CHECK(r.move("home").is_ok());
    CHECK(r.snap().config.account == "home" && r.snap().open_turn != 0 && r.snap().limit.waits == Waits::No);
    CHECK(r.snap().limit.tried == std::vector<std::string>{"work"});        // until a turn ends
    const std::string& line = r.lines.back();
    CHECK(line.find(kUnfinished) != std::string::npos && line.find("half done") != std::string::npos);
    CHECK(line.find("fresh harness session") < line.find(kUnfinished) && line.rfind("words-one") > line.find(kUnfinished));
    CHECK(r.shown() == "P:words-one|A:half done|N:Switched to home|");
    r.say(kResult);
    CHECK(r.snap().limit.idle() && r.lines.back().find("words-two") != std::string::npos);
    CHECK(r.sent(kUnfinished) == 1);
}

// Another harness's account: its own model and effort, and the same request.
void test_another_provider() {
    Rig r;
    r.send("words-one");
    r.limit(kResetS);
    CHECK(r.move("codex-1", Harness::Codex).is_ok());
    CHECK(r.snap().config.harness == Harness::Codex && r.snap().config.model.empty() && r.snap().config.effort.empty());
    CHECK(r.snap().limit.waits == Waits::No);
    CHECK(r.snap().open_turn != 0 || (r.snap().queue.size() == 1 && r.snap().queue[0].text == "words-one"));  // or its thread opens first
}

// None left: the request waits first, and each thing that may have changed sends it once.
void test_left() {
    for (const std::string by : {"person", "account", "reset", "mail"}) {
        const std::uint64_t reset = by == "mail" ? 0 : kResetS;
        Rig r;
        r.send("words-one");
        r.limit(reset);
        CHECK(r.mgr->leave_at_limit("1").is_ok());
        CHECK(r.snap().limit.waits == Waits::Left && r.snap().limit.tried.empty() && r.mgr->limits_to_choose().empty());
        const auto before = r.lines.size();
        r.poll(20);
        r.open();       // a restart changes nothing
        r.poll(20);
        CHECK(r.lines.size() == before && r.snap().open_turn == 0 && r.snap().queue.size() == 1);
        CHECK(r.mgr->session_activity("1", r.now) == SessionActivity::Down);
        // nexus's own word of its friends is no reason to try the account again.
        CHECK(!r.mgr->submit_bus_prompt("1", "New AI joined", BusGive{1, 0, true}).is_ok());
        CHECK(r.lines.size() == before && r.snap().limit.waits == Waits::Left && r.snap().queue.size() == 1);
        if (by == "person") {
            r.send("words-two");
            CHECK(r.snap().queue.size() == 1 && r.snap().queue[0].text == "words-two");
        } else if (by == "account") {
            CHECK(r.move("home").is_ok());
        } else if (by == "reset") {
            bool woke = false;
            r.now = kResetS * 1000 + 1;
            CHECK(r.mgr->check_session_credit_reset("1", r.now, woke).is_ok() && woke);
            r.poll(3);
        } else {
            CHECK(r.mail("words-mail").is_ok());
            CHECK(r.snap().queue.size() == 1 && r.snap().queue[0].text == "words-mail");
        }
        CHECK(r.snap().open_turn != 0 && r.sent(kUnfinished) == 1 && r.lines.back().find("words-one") != std::string::npos);
        // Refused again it waits again: what is behind it sends nothing by itself.
        r.limit(reset != 0 ? reset + 1000 : 0);
        CHECK(r.mgr->leave_at_limit("1").is_ok());
        const auto after = r.lines.size();
        r.poll(20);
        CHECK(r.lines.size() == after && r.snap().queue.front().text == "words-one" && r.snap().queue.front().unfinished);
        CHECK(r.shown().find("P:words-one") == r.shown().rfind("P:words-one"));
    }
}

// While the account's reset is known to be ahead, another AI's message waits with its sender and sends nothing.
void test_mail_before_the_reset() {
    Rig r;
    r.send("words-one");
    r.limit(kResetS);
    CHECK(r.mgr->leave_at_limit("1").is_ok());
    const auto before = r.lines.size();
    for (int i = 0; i < 5; ++i) (void)r.mail("words-mail");
    r.poll(5);
    CHECK(r.lines.size() == before && r.snap().open_turn == 0 && r.snap().limit.waits == Waits::Left);
}

// Mail that opened the refused turn keeps its attempt on the next one, so a server's end there has the bus give it again;
// a timer's note stays one.
void test_mail_keeps_its_attempt() {
    for (const bool model : {false, true}) {
        Rig r;
        CHECK(r.mgr->submit_bus_prompt("1", "words-mail", BusGive{1, 42}, nullptr, true,
                                       std::vector<std::string>{"nexus/bo\nhi\n\nwords-mail"}).is_ok());
        const auto rows = [&] {
            const std::vector<SessionSnapshot::TranscriptItem>& all = r.snap().transcript;
            return std::count_if(all.begin(), all.end(), [](const auto& t) { return t.text.find("words-mail") != std::string::npos; });
        };
        CHECK(r.snap().opening_give == 42 && rows() == 1);
        r.limit(kResetS, model ? "seven_day_fable" : "five_hour");
        CHECK(r.snap().queue.size() == 1 && r.snap().queue.front().give == 42 && r.snap().queue.front().shown);
        CHECK(r.mgr->has_queued_bus_attempt(42));
        CHECK((model ? r.mgr->switch_model_after_limit("1", "opus", "", ++r.now) : r.move("home")).is_ok());
        r.poll(2);
        CHECK(r.snap().open_turn != 0 && r.snap().open_turn_is_peer && r.snap().opening_give == 42 && rows() == 1);
        CHECK(r.snap().turn_gives == std::vector<std::uint64_t>{42} && !r.mgr->has_queued_bus_attempt(42));
        r.open();
        CHECK(r.mgr->cut_gives("1") == std::vector<std::uint64_t>{42} && rows() == 1);
    }
    Rig r;
    BusGive timer{1, 43};
    timer.contains_mail = false;
    CHECK(r.mgr->submit_bus_prompt("1", "words-timer", timer).is_ok());
    r.limit(kResetS);
    CHECK(r.snap().queue.size() == 1 && r.snap().queue.front().timer_only && r.snap().queue.front().give == 0);
}

// A stop lets the request go, and other AIs' mail starts nothing: only the person's next prompt does, and alone.
void test_stopped() {
    for (const bool left : {false, true}) {
        Rig r;
        r.send("words-one");
        r.limit();
        if (left) CHECK(r.mgr->leave_at_limit("1").is_ok());
        CHECK(r.mgr->blank_slate("1").is_ok());
        CHECK(r.snap().limit.idle() && r.snap().queue.empty() && r.mgr->limits_to_choose().empty());
        const auto before = r.lines.size();
        (void)r.mail("words-mail");
        r.poll(5);
        r.open();
        r.poll(5);
        CHECK(r.lines.size() == before && r.snap().open_turn == 0);
        r.send("words-two");
        CHECK(r.sent("words-two") == 1 && r.sent(kUnfinished) == 0);
    }
}

// A model's limit: another model on the same account and in the same conversation, once for a request.
void test_model() {
    Rig r;
    r.send("words-one");
    r.limit(kResetS, "seven_day_fable");
    CHECK(r.snap().limit.waits == Waits::Model && !r.snap().credits.out() && r.snap().config.account == "work");
    CHECK(r.mgr->switch_model_after_limit("1", "opus", "Switched to Opus. Out of Fable credits", ++r.now).is_ok());
    r.poll(2);
    CHECK(r.snap().config.model == "opus" && r.snap().open_turn != 0 && !r.snap().last_turn_errored);
    CHECK(r.sent(kUnfinished) == 1 && r.lines.back().find("fresh harness session") == std::string::npos);
    CHECK(r.shown() == "P:words-one|N:Switched to Opus. Out of Fable credits|");
    // The mark the window draws v1's switch bubble by (entry_lines.cpp switch_line): after "Switched to ", with no email.
    CHECK(r.snap().transcript.back().account_email_end == 12);
    r.limit(kResetS, "seven_day_fable");
    CHECK(!r.mgr->switch_model_after_limit("1", "sonnet", "again", ++r.now).is_ok());
    CHECK(r.mgr->leave_at_limit("1").is_ok() && r.mgr->session_activity("1", r.now) == SessionActivity::Down);
    r.send("words-two");
    CHECK(r.snap().open_turn != 0 && r.sent(kUnfinished) == 2);
}

// Fable alone is out also when only what is read of the account says so, or Claude's words do; the account is not left.
void test_fable_by_readings_and_words() {
    const auto said = [](const std::string& words) {
        return R"({"type":"assistant","error":"rate_limit","message":{"id":"m","content":[{"type":"text","text":")" + words + "\"}]}}";
    };
    struct Case { int week, fable, hours; const char* model; std::uint64_t age_ms; bool of_model; };
    for (const Case& c : {Case{40, 100, 10, "fable", 0, true}, Case{40, 100, -1, "", 0, true}, Case{100, 100, 10, "fable", 0, false},
                          Case{40, 99, 10, "fable", 0, false}, Case{40, 100, 100, "fable", 0, false}, Case{40, 100, 10, "opus", 0, false},
                          Case{40, 100, 10, "fable", 5ULL * 3600 * 1000, false}}) {
        for (const char* window : {"", "five_hour", "seven_day"}) {
            Rig r;
            CHECK(r.mgr->set_model_or_effort("1", true, c.model).is_ok());
            CHECK(r.mgr->usage_looked_up("work", c.week, c.fable, c.hours, r.now).is_ok());
            r.now += c.age_ms;
            r.send("words-one");
            if (*window) r.say(out(window, kResetS));
            else r.say(said("You've hit your usage limit"));
            r.say(kFailed);
            // A window that Claude itself rejected is what is out, whatever was read before.
            const bool of_model = c.of_model && !*window;
            CHECK((r.snap().limit.waits == Waits::Model) == of_model && r.snap().credits.out() != of_model);
        }
    }
    for (const bool rejected : {false, true}) {
        Rig r;
        r.send("words-one");
        if (rejected) r.say(out("five_hour", kResetS));
        r.say(said("You're out of usage credits. Switch to another model to continue."));
        r.say(kFailed);
        CHECK(r.snap().limit.waits == Waits::Model && !r.snap().credits.out());
    }
    Rig r;
    r.send("words-one");
    r.say(said("You've hit your weekly limit"));
    r.say(kFailed);
    CHECK(r.snap().limit.waits == Waits::Account && r.snap().credits.out());
}

// The time a limit resets given in Claude's words alone: with no account left the request goes by itself then, once.
void test_reset_in_words() {
    for (const bool window : {false, true}) {
        Rig r;
        r.now = 1'800'000'000'000ULL;       // 15 January 2027, 08:00 UTC
        r.send("words-one");
        if (window) r.say(out("five_hour", 0));
        r.say(R"j({"type":"assistant","error":"rate_limit","message":{"id":"m","content":[{"type":"text","text":"You've hit your session limit · resets 11am (UTC)"}]}})j");
        r.say(kFailed);
        const std::uint64_t at = 1'800'000'000ULL + 3 * 3600;
        CHECK(r.snap().credits.reset_at() == at && r.mgr->leave_at_limit("1").is_ok());
        r.now = (at - 1) * 1000;
        (void)r.mgr->check_reset_auto_wakes(r.now);
        CHECK(r.snap().open_turn == 0 && r.sent(kUnfinished) == 0);
        r.now = at * 1000 + 1;
        (void)r.mgr->check_reset_auto_wakes(r.now);
        r.poll(3);
        CHECK(r.snap().open_turn != 0 && r.sent(kUnfinished) == 1 && r.snap().queue.empty());
        // Claude is behind and says the same again: once more in a minute, and not at once.
        r.say(R"j({"type":"assistant","error":"rate_limit","message":{"id":"n","content":[{"type":"text","text":"You've hit your session limit · resets 11am (UTC)"}]}})j");
        r.say(kFailed);
        CHECK(r.snap().credits.reset_at() == at + 60 && r.mgr->leave_at_limit("1").is_ok());
        (void)r.mgr->check_reset_auto_wakes(r.now += 1000);
        CHECK(r.snap().open_turn == 0 && r.sent(kUnfinished) == 1);
        r.now = (at + 60) * 1000 + 1;
        (void)r.mgr->check_reset_auto_wakes(r.now);
        CHECK(r.snap().open_turn != 0 && r.sent(kUnfinished) == 2);
    }
}

// With no model to go to, the person's own choice of one lets the request go on; an effort does not.
void test_the_persons_model(bool typed) {
    Rig r;
    r.send("words-one");
    r.limit(kResetS, "seven_day_fable");
    CHECK(r.mgr->leave_at_limit("1").is_ok());
    CHECK(r.mgr->set_model_or_effort("1", false, "high").is_ok());
    CHECK(r.mgr->set_model_or_effort("1", true, "fable").is_ok());
    r.now += 10;
    (void)r.mgr->check_reset_auto_wakes(r.now);
    CHECK(r.snap().open_turn == 0 && r.snap().limit.waits == Waits::Left);
    CHECK((typed ? r.mgr->apply_model_effort_command("1", true, "sonnet", "") : r.mgr->set_model_or_effort("1", true, "sonnet")).is_ok());
    (void)r.mgr->check_reset_auto_wakes(++r.now);
    r.poll(3);
    CHECK(r.snap().open_turn != 0 && r.sent(kUnfinished) == 1 && r.snap().queue.empty());
}

// Let loose from the account the person named, what waits there may go on on another; a background agent that ended
// meanwhile is told of in the new conversation, behind the request.
void test_let_loose_with_a_kept_wake() {
    Rig r;
    CHECK(r.mgr->pin_account("1", true).is_ok());
    r.send("words-one");
    r.say(R"({"type":"system","subtype":"task_started","task_id":"bg1","run_id":"r1","task_type":"local_agent","is_backgrounded":true,"description":"audit"})");
    r.limit();
    CHECK(r.snap().limit.waits == Waits::Left);
    r.say(R"({"type":"system","subtype":"task_notification","task_id":"bg1","run_id":"r1","status":"completed","summary":"found two"})");
    r.say(R"({"type":"assistant","message":{"id":"own","content":[{"type":"text","text":"OWN"}]}})");
    r.say(kResult);
    CHECK(!r.snap().held_wake.empty());
    CHECK(r.mgr->pin_account("1", false).is_ok() && r.mgr->limits_to_choose().size() == 1);
    CHECK(r.move("home").is_ok());
    r.poll(3);
    CHECK(r.snap().open_turn != 0 && r.sent(kUnfinished) == 1 && r.snap().held_wake.empty());
    CHECK(r.snap().queue.size() == 1 && r.snap().queue.front().is_wake && !r.snap().queue.front().unfinished);
}

// Let loose and named again before the server has chosen: the session stays, and its request waits.
void test_named_again() {
    Rig r;
    CHECK(r.mgr->pin_account("1", true).is_ok());
    r.send("words-one");
    r.limit(kResetS);
    CHECK(r.mgr->pin_account("1", false).is_ok() && r.mgr->limits_to_choose().size() == 1);
    CHECK(r.mgr->pin_account("1", true).is_ok());
    r.open();
    CHECK(r.mgr->limits_to_choose().empty() && r.snap().limit.waits == Waits::Left && r.snap().account_pinned);
    r.poll(3);
    CHECK(r.snap().config.account == "work" && r.snap().open_turn == 0 && r.snap().queue.size() == 1);
}

// A model the person chose stands, whether they chose it before the refusal, before the server had chosen, or by typing it:
// the request goes once on it, and nothing is said of a switch. Out of that one too, the usual rule holds.
void test_a_model_chosen_meanwhile() {
    for (const char* model : {"opus", "sonnet"}) {
        for (const bool before : {true, false}) {
            Rig r;
            r.send("words-one");
            if (before) CHECK(r.mgr->apply_model_effort_command("1", true, model, "high").is_ok());
            r.limit(kResetS, "seven_day_fable");
            if (!before) {
                CHECK(r.snap().limit.waits == Waits::Model);
                CHECK(r.mgr->set_model_or_effort("1", true, model).is_ok());
            }
            CHECK(r.snap().limit.idle() && r.mgr->limits_to_choose().empty() && !r.snap().credits.out());
            (void)r.mgr->check_reset_auto_wakes(++r.now);
            r.poll(3);
            CHECK(r.snap().open_turn != 0 && r.sent(kUnfinished) == 1 && r.snap().queue.empty());
            CHECK(r.snap().config.model == model && r.shown().find("Switched") == std::string::npos);
            r.limit(kResetS, "seven_day_fable");
            CHECK(r.snap().limit.waits == Waits::Model && r.mgr->limits_to_choose().size() == 1);
        }
    }
}

// A cleared conversation is on the account the person named still; a closed one waits for nothing.
void test_cleared_and_closed() {
    Rig r;
    DriverSessionManager::AccountChange change;
    change.next = {"home", Harness::Claude, "/bin/claude", "/srv/harness/claude/ada", {}, {}};
    change.pinned = true;
    CHECK(r.mgr->set_account("1", change, ++r.now).is_ok());
    r.open();
    CHECK(r.snap().account_pinned && r.snap().config.account == "home");
    CHECK(r.mgr->clear_session_context("1").is_ok() && r.snap().account_pinned);
    r.send("words-one");
    r.limit();
    CHECK(r.snap().limit.waits == Waits::Left);
    CHECK(r.mgr->set_aside_session("1", "Not sent:").is_ok());
    CHECK(r.snap().limit.idle() && r.snap().queue.empty());
}

// An account the person named is not left, and with no chooser there is none to ask.
void test_pinned() {
    for (const bool chooser : {true, false}) {
        Rig r(chooser);
        if (chooser) CHECK(r.mgr->pin_account("1", true).is_ok());
        r.send("words-one");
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
        r.send("words-one");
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
        CHECK(r.shown().find("P:words-one") == r.shown().rfind("P:words-one"));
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
    test_mail_keeps_its_attempt();
    test_stopped();
    test_model();
    test_fable_by_readings_and_words();
    test_reset_in_words();
    test_the_persons_model(false);
    test_the_persons_model(true);
    test_let_loose_with_a_kept_wake();
    test_named_again();
    test_a_model_chosen_meanwhile();
    test_cleared_and_closed();
    test_pinned();
    test_dies_at_every_step();
    std::printf("limit_moves_test: %d checks passed\n", g_checks);
    return 0;
}
