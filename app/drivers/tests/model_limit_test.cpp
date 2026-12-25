// A model's own limit (model_limit.h), as v1.0.80's (src/server/supervisor.cpp:1357): which limits are the model's and not
// the account's, what is held while the person's choice is waited for, and what ends it. No process, no real time: a mock host and an
// in-memory store.
#include "login_words.h"
#include "sessions.h"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

#define CHECK(expr)                                                                    \
    do {                                                                               \
        if (!(expr)) {                                                                 \
            std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", __LINE__, #expr);    \
            std::exit(1);                                                              \
        }                                                                              \
    } while (false)

struct Bench {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;

    Bench(Harness harness, const std::string& account) {
        CHECK(st::Store::open(mem, "limit", st::OpenOptions{}, store).is_ok());
        open();
        SessionConfig cfg;
        cfg.session_id = "7";
        cfg.ai_name = "emma";
        cfg.harness = harness;
        cfg.account = account;
        cfg.model = "fable";
        cfg.binary = "/bin/fixture";
        cfg.account_home = "/srv/fixture-account";
        cfg.include_project_tools = false;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
    }
    void open() {
        mgr.reset();
        CHECK(DriverSessionManager::open(*store, host, "guid", "/srv", mgr).is_ok());
        mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions& lo, std::vector<std::string>& argv,
                                 std::vector<int>&) {
            if (lo.harness == Harness::Claude) argv.insert(argv.begin(), {"/usr/bin/env", "--"});
            return Status::ok();
        });
        mgr->set_admin_authority([](const std::string&) { return true; });
        mgr->set_auto_moves(true);
    }
    void automatic() {
        auto cfg = snap().config;
        cfg.auto_account = true;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
    }
    // The server's move, and the poll that opens what it owes there.
    void move(const std::string& account, Harness harness) {
        auto cfg = snap().config;
        cfg.account = account;
        cfg.harness = harness;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        if (harness == Harness::Mock) (void)mgr->check_reset_auto_wakes(1000);
    }
    // Claude's account is at its limit: the event, then the result that ends the turn.
    void claude_limit(const std::string& words = "limit reached") {
        raw(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"five_hour","resetsAt":1800000000}})");
        raw(R"({"type":"result","subtype":"success","is_error":true,"result":")" + words + R"("})");
    }
    std::size_t notices(const std::string& text) const {
        std::size_t n = 0;
        for (const auto& item : snap().transcript) n += item.text == text ? 1u : 0u;
        return n;
    }
    const SessionSnapshot& snap() const { return *mgr->session("7"); }
    void raw(const std::string& line) {
        host.enqueue_stdout_all(line);
        CHECK(mgr->poll_session("7", 0, 1000).is_ok());
    }
    void say(const proto::DriverMessage& m) { raw(proto::encode_driver_message(m)); }
    std::uint64_t prompt(const std::string& text) {
        std::uint64_t turn = 0;
        CHECK(mgr->submit_prompt("7", text, &turn).is_ok() && turn != 0);
        return turn;
    }
    void limit(std::uint64_t turn, proto::ErrorCode code = proto::ErrorCode::ModelLimit) {
        proto::Error e;
        e.turn = turn;
        e.code = code;
        e.cause = "Fable's week is used up";
        say(e);
    }
};

std::string at(const Bench& b, std::size_t i) { return b.snap().queue.at(i).text; }

void test_a_choice_waits() {
    Bench b(Harness::Mock, "main");
    CHECK(!awaits_choice(b.snap()));
    // What waits behind the turn, and what comes while the choice waits, is held, whoever sent it.
    const auto one = b.prompt("one");
    CHECK(b.mgr->submit_prompt("7", "two").is_ok());
    b.limit(one);
    CHECK(awaits_choice(b.snap()) && !b.snap().credits.out());      // the model's, never the account's
    CHECK(b.mgr->submit_prompt("7", "three").is_ok() && b.mgr->submit_prompt("7", "mail", nullptr, true).is_ok());
    CHECK(!b.mgr->send_automated_wake("7", "wake", 1000).is_ok() && b.snap().wake_pending);
    proto::Wake wake;
    wake.prompt = "the harness's own";
    b.say(wake);
    (void)b.mgr->check_reset_auto_wakes(2000);
    CHECK(b.snap().open_turn == 0 && b.snap().queue.size() == 3);     // the harness's own wake is not kept behind them
    CHECK(at(b, 0) == "two" && at(b, 1) == "three" && at(b, 2) == "mail");
    CHECK(b.mgr->session_activity("7", 2000) == SessionActivity::Down);
    const auto request = b.snap().model_limit.request;
    CHECK(request != 0 && b.snap().model_limit.account == "main");

    b.open();       // a restarted server still waits, with everything it held
    CHECK(awaits_choice(b.snap()) && b.snap().model_limit.request == request && b.snap().queue.size() == 3);

    // The same model is no choice; another one is, once and for all: the cut work goes on, then the queue, in order.
    CHECK(b.mgr->set_model_or_effort("7", true, "fable").is_ok() && awaits_choice(b.snap()));
    CHECK(b.mgr->set_model_or_effort("7", false, "high").is_ok() && awaits_choice(b.snap()));
    CHECK(b.mgr->set_model_or_effort("7", true, "opus").is_ok() && !awaits_choice(b.snap()));
    CHECK(b.snap().open_turn != 0 && b.snap().open_turn_is_wake && b.snap().queue.size() == 3 && at(b, 0) == "two");
    CHECK(b.mgr->set_model_or_effort("7", true, "fable").is_ok() && !awaits_choice(b.snap()));
    CHECK(b.snap().model_limit.spent_accounts.empty());

    // At its limit again it is a new request; a typed /model ends it the same way.
    b.limit(b.snap().open_turn);
    CHECK(awaits_choice(b.snap()) && b.snap().model_limit.request != request && b.snap().open_turn == 0);
    CHECK(b.mgr->apply_model_effort_command("7", true, "opus", "").is_ok());
    CHECK(!awaits_choice(b.snap()) && b.snap().open_turn != 0);

    // An answered turn forgets the accounts that were tried.
    b.limit(b.snap().open_turn);
    CHECK(b.snap().model_limit.spent_accounts.size() == 1);
    CHECK(b.mgr->set_model_or_effort("7", true, "sonnet").is_ok() && b.snap().open_turn != 0);
    proto::Done done;
    done.turn = b.snap().open_turn;
    done.outcome = proto::Outcome::Ok;
    b.say(done);
    CHECK(b.snap().model_limit.request == 0);
}

void test_the_stop_ends_it_for_good() {
    Bench b(Harness::Mock, "main");
    b.limit(b.prompt("one"));
    CHECK(awaits_choice(b.snap()));
    CHECK(b.mgr->blank_slate("7", nullptr).is_ok() && !awaits_choice(b.snap()));
    // The person's prompt to another of the AI's sessions ends the stop, and not the end of the limit.
    CHECK(b.mgr->end_stop_by_person("7", 1000).is_ok() && !awaits_choice(b.snap()));
    CHECK(b.snap().model_limit.spent_accounts.empty());
    CHECK(b.prompt("two") != 0);
    // A turn the person stopped ends at the limit: that is the stop's end and no more.
    const auto stopped = b.snap().open_turn;
    CHECK(b.mgr->blank_slate("7", nullptr).is_ok());
    b.limit(stopped);
    CHECK(!awaits_choice(b.snap()) && b.mgr->end_stop_by_person("7", 1000).is_ok() && !awaits_choice(b.snap()));
}

// A sign-in lifts its own hold and no other; another account is the choice made.
void test_a_sign_in_and_another_account() {
    Bench b(Harness::Mock, "main");
    b.limit(b.prompt("one"));
    CHECK(b.mgr->submit_prompt("7", "two").is_ok());
    proto::Error refused;
    refused.code = proto::ErrorCode::NoCredential;
    refused.cause = "refused";
    b.say(refused);
    CHECK(b.snap().sign_in_held && b.mgr->resume_after_sign_in("7", 1000).is_ok());
    CHECK(awaits_choice(b.snap()) && b.snap().open_turn == 0 && b.snap().queue.size() == 1);
    auto other = b.snap().config;
    other.account = "spare";
    CHECK(b.mgr->create_or_update_session(other).is_ok() && !awaits_choice(b.snap()));
    other.account = "main";
    CHECK(b.mgr->create_or_update_session(other).is_ok() && !awaits_choice(b.snap()));
}

// A write that fails changes nothing: the choice still waits.
void test_a_failed_write() {
    Bench b(Harness::Mock, "main");
    b.limit(b.prompt("one"));
    b.mem.fail_next_sync(2);
    CHECK(!b.mgr->set_model_or_effort("7", true, "opus").is_ok());
    CHECK(awaits_choice(b.snap()) && b.snap().config.model == "fable" && b.snap().model_limit.spent_accounts.size() == 1);
}

void test_what_is_no_model_limit() {
    Bench none(Harness::Mock, "");
    none.limit(none.prompt("one"));
    CHECK(!awaits_choice(none.snap()));     // no account: v1 holds nothing
    Bench out(Harness::Mock, "main");
    out.limit(out.prompt("one"), proto::ErrorCode::UsageLimit);
    CHECK(!awaits_choice(out.snap()) && out.snap().credits.out());
}

void test_claude_says_it() {
    const auto rejected = [](const std::string& window) {
        return R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":")" + window +
               R"(","resetsAt":1800000000}})";
    };
    const std::string failed = R"({"type":"result","subtype":"success","is_error":true,"result":"limit reached"})";
    Bench fable(Harness::Claude, "main");
    fable.prompt("go");
    CHECK(fable.mgr->submit_prompt("7", "next").is_ok());
    fable.raw(rejected("seven_day_fable"));
    fable.raw(failed);      // the same turn's: it fails no other
    CHECK(awaits_choice(fable.snap()) && !fable.snap().credits.out() && fable.snap().queue.size() == 1);
    Bench week(Harness::Claude, "main");
    week.prompt("go");
    week.raw(rejected("seven_day"));
    week.raw(failed);
    CHECK(!awaits_choice(week.snap()) && week.snap().credits.out());
}

}  // namespace

// An account at its limit, on the automatic choice: held until the server moves it, or leaves it.
void test_the_automatic_choice() {
    for (const int how : {0, 1, 2}) {   // the same harness, another one, none found
        Bench b(Harness::Mock, "main");
        b.mgr->set_auto_moves(true);
        auto cfg = b.snap().config;
        cfg.auto_account = true;
        CHECK(b.mgr->create_or_update_session(cfg).is_ok());
        const auto one = b.prompt("one");
        CHECK(b.mgr->submit_prompt("7", "two").is_ok());
        b.limit(one, proto::ErrorCode::UsageLimit);
        CHECK(limit_holds(b.snap()) && !awaits_choice(b.snap()) && b.snap().open_turn == 0 && b.snap().queue.size() == 1);
        CHECK(b.mgr->limits_reached() == std::vector<std::string>{"7"});
        b.open();       // a server that ended meanwhile still has it to do
        b.mgr->set_auto_moves(true);
        CHECK(b.mgr->limits_reached() == std::vector<std::string>{"7"} && b.snap().config.auto_account);
        if (how == 2) {
            CHECK(b.mgr->submit_prompt("7", "three").is_ok());
            b.mem.fail_next_sync(2);
            CHECK(!b.mgr->limit_left("7", 1000).is_ok() && limit_holds(b.snap()) && !b.snap().driver_down);
            continue;
        }
        cfg.account = "spare";
        if (how == 1) cfg.harness = Harness::Codex;
        CHECK(b.mgr->create_or_update_session(cfg).is_ok() && !limit_holds(b.snap()) && !b.snap().credits.out());
        CHECK(b.snap().queue.size() == 2 && at(b, 1) == "two" && b.mgr->limits_reached().empty());
        CHECK(how == 1 ? at(b, 0) == "one" : b.snap().queue.front().is_wake);
        CHECK(b.snap().model_limit.spent_accounts == std::vector<std::string>{"main"});
    }
}

// No other account, and no reset time either: what waits is kept, and nothing of it is spent on the same refusal. The
// person's next prompt tries again, and any account may be chosen then.
void test_none_found_keeps_the_queue() {
    Bench b(Harness::Mock, "main");
    b.automatic();
    const auto one = b.prompt("one");
    CHECK(b.mgr->submit_prompt("7", "two").is_ok() && b.mgr->submit_prompt("7", "three").is_ok());
    b.limit(one, proto::ErrorCode::UsageLimit);
    CHECK(b.mgr->limit_left("7", 1000).is_ok() && b.mgr->limits_reached().empty());
    CHECK(b.snap().credits.out() && b.snap().driver_down && b.snap().model_limit.spent_accounts.empty());
    (void)b.mgr->check_reset_auto_wakes(2000);
    CHECK(b.mgr->poll_session("7", 0, 2000).is_ok());
    CHECK(b.snap().open_turn == 0 && b.snap().queue.size() == 2 && at(b, 0) == "two");
    CHECK(b.mgr->submit_prompt("7", "four").is_ok() && b.snap().open_turn != 0 && b.snap().queue.size() == 2);
    b.limit(b.snap().open_turn, proto::ErrorCode::UsageLimit);
    CHECK(b.mgr->limits_reached() == std::vector<std::string>{"7"} && b.snap().queue.size() == 2 && at(b, 0) == "three");
}

// On another harness the request itself goes, whoever's it was, however many hops and words to go on came between.
void test_the_request_goes_to_another_harness() {
    {   // Another AI's message, whose bus has counted it as given; the server ended in between.
        Bench b(Harness::Mock, "main");
        b.automatic();
        std::uint64_t turn = 0;
        CHECK(b.mgr->submit_prompt("7", "[from ada] look", &turn, true, 1000, std::vector<std::string>{"nexus/ada\nlook"}).is_ok());
        b.limit(turn, proto::ErrorCode::UsageLimit);
        b.open();
        b.move("spare", Harness::Codex);
        CHECK(b.snap().queue.size() == 1 && at(b, 0) == "[from ada] look");
        CHECK(b.snap().queue.front().is_peer && b.snap().queue.front().shown);
    }
    {   // Two hops, the first by a word to go on.
        Bench b(Harness::Mock, "main");
        b.automatic();
        b.limit(b.prompt("one"), proto::ErrorCode::UsageLimit);
        b.move("second", Harness::Mock);
        CHECK(b.snap().open_turn != 0 && b.snap().open_turn_is_wake && b.snap().request.text == "one");
        b.limit(b.snap().open_turn, proto::ErrorCode::UsageLimit);
        b.move("third", Harness::Codex);
        CHECK(b.snap().queue.size() == 1 && at(b, 0) == "one" && !b.snap().queue.front().is_wake);
    }
    {   // Two hops, each to another harness; the person's words are shown once.
        Bench b(Harness::Claude, "main");
        b.automatic();
        (void)b.prompt("one");
        b.claude_limit();
        b.move("second", Harness::Mock);
        CHECK(b.snap().open_turn != 0 && !b.snap().open_turn_is_wake && b.snap().queue.empty());
        b.limit(b.snap().open_turn, proto::ErrorCode::UsageLimit);
        b.move("third", Harness::Codex);
        CHECK(b.snap().queue.size() == 1 && at(b, 0) == "one");
        std::size_t shown = 0;
        for (const auto& item : b.snap().transcript) shown += item.text == "one" ? 1u : 0u;
        CHECK(shown == 1);
    }
    for (const bool same : {true, false}) {   // The queue was taken into the turn: its request is still the first prompt.
        Bench b(Harness::Claude, "main");
        b.automatic();
        (void)b.prompt("one");
        CHECK(b.mgr->submit_prompt("7", "two").is_ok() && b.mgr->take_queue("7", "\n\n", 1000).is_ok());
        CHECK(b.snap().queue.empty());
        b.claude_limit();
        CHECK(b.snap().queue.size() == 1 && at(b, 0) == "two");     // refused back
        auto cfg = b.snap().config;
        cfg.account = "spare";
        if (!same) cfg.harness = Harness::Codex;
        CHECK(b.mgr->create_or_update_session(cfg).is_ok());
        CHECK(b.snap().queue.size() == 2 && at(b, 1) == "two");
        CHECK(same ? b.snap().queue.front().is_wake : at(b, 0) == "one");
    }
    {   // An answered turn, and a stop, leave no request to give again.
        Bench b(Harness::Mock, "main");
        proto::Done done;
        done.turn = b.prompt("one");
        done.outcome = proto::Outcome::Ok;
        b.say(done);
        CHECK(b.snap().request.text.empty() && b.prompt("two") != 0 && b.snap().request.text == "two");
        CHECK(b.mgr->blank_slate("7", nullptr).is_ok() && b.snap().request.text.empty());
    }
}

// The server's own switch of model: once until a turn is answered, its line with it; then the person's, said once.
void test_the_server_switches_once() {
    Bench b(Harness::Mock, "main");
    b.limit(b.prompt("one"));
    b.mem.fail_next_sync(2);
    CHECK(!b.mgr->switch_model_after_limit("7", "opus", "Switched to Opus", 12, 1000).is_ok());
    CHECK(awaits_choice(b.snap()) && b.notices("Switched to Opus") == 0);
}

void test_left_to_the_person() {
    Bench b(Harness::Mock, "main");
    b.limit(b.prompt("one"));
    CHECK(b.mgr->switch_model_after_limit("7", "opus", "Switched to Opus", 12, 1000).is_ok() && b.snap().open_turn != 0);
    CHECK(b.notices("Switched to Opus") == 1);
    b.limit(b.snap().open_turn);
    CHECK(b.mgr->limits_reached() == std::vector<std::string>{"7"});
    CHECK(!b.mgr->switch_model_after_limit("7", "other", "Switched to Other", 12, 1000).is_ok() && awaits_choice(b.snap()));
    CHECK(b.mgr->limit_left("7", 1000, "yours to choose").is_ok() && b.mgr->limits_reached().empty());
    CHECK(b.notices("yours to choose") == 1 && b.notices("Switched to Other") == 0);
    // Its account signs in: the server is asked again, and the session says nothing a second time.
    (void)b.mgr->clear_account_sign_in_hold("main", 1000);
    CHECK(b.mgr->limits_reached() == std::vector<std::string>{"7"});
    CHECK(b.mgr->limit_left("7", 1000, "yours to choose").is_ok() && b.notices("yours to choose") == 1);
    // An answered turn, and the server may switch again.
    CHECK(b.mgr->set_model_or_effort("7", true, "sonnet").is_ok());
    proto::Done done;
    done.turn = b.snap().open_turn;
    done.outcome = proto::Outcome::Ok;
    b.say(done);
    b.limit(b.prompt("two"));
    CHECK(b.mgr->switch_model_after_limit("7", "opus", "Switched to Opus", 12, 1000).is_ok() && b.notices("Switched to Opus") == 2);
}

// A closed tab's limit is asked about once, not at every pass of the loop.
void test_a_closed_tab() {
    Bench b(Harness::Mock, "main");
    b.automatic();
    b.limit(b.prompt("one"), proto::ErrorCode::UsageLimit);
    int asked = 0;
    b.mgr->set_live_session([&](const std::string&) { ++asked; return false; });
    for (int i = 0; i < 5; ++i) CHECK(b.mgr->limits_reached().empty());
    CHECK(asked == 1);
}

void test_whose_limit_the_words_name() {
    CHECK(names_a_models_limit("You're out of usage credits. Switch to another model to continue."));
    CHECK(names_a_models_limit("You've reached your Fable limit") && names_a_models_limit("Fable\xe2\x80\x99s weekly limit reached"));
    CHECK(!names_a_models_limit("You've reached your weekly limit") && !names_a_models_limit("5h usage limit reached") && !names_a_models_limit(""));
    Bench b(Harness::Claude, "main");
    (void)b.prompt("go");
    b.claude_limit("You're out of usage credits. Switch to another model to continue.");
    CHECK(awaits_choice(b.snap()) && !b.snap().credits.out());
}

int main() {
    test_a_choice_waits();
    test_the_stop_ends_it_for_good();
    test_a_sign_in_and_another_account();
    test_a_failed_write();
    test_what_is_no_model_limit();
    test_claude_says_it();
    test_the_automatic_choice();
    test_none_found_keeps_the_queue();
    test_the_request_goes_to_another_harness();
    test_the_server_switches_once();
    test_left_to_the_person();
    test_a_closed_tab();
    test_whose_limit_the_words_name();
    std::puts("model limit: ok");
    return 0;
}
