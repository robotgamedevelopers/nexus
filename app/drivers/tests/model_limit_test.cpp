// A model's own limit (model_limit.h), as v1.0.80's (src/server/supervisor.cpp:1357): which limits are the model's and not
// the account's, what is held while the person's choice is waited for, and what ends it. No process, no real time: a mock host and an
// in-memory store.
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
            CHECK(b.mgr->limit_left("7", 1000).is_ok() && b.mgr->limits_reached().empty());
            CHECK(b.snap().credits.out());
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

int main() {
    test_a_choice_waits();
    test_the_stop_ends_it_for_good();
    test_a_sign_in_and_another_account();
    test_a_failed_write();
    test_what_is_no_model_limit();
    test_claude_says_it();
    test_the_automatic_choice();
    std::puts("model limit: ok");
    return 0;
}
