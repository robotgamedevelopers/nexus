// A model's own limit (model_limit.h), as v1.0.80's (src/server/supervisor.cpp:147, :1357): which limits are the model's
// and not the account's, and when the person's choice is waited for. No process, no real time: a mock host and an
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

void test_fable_only() {
    using Q = std::vector<MeterQuota>;
    const Q spent{{10080, 100, "Fable"}, {10080, 40, ""}, {300, 99, ""}};
    CHECK(fable_only_limit(spent, "") && fable_only_limit(spent, "claude-Fable-5"));
    CHECK(!fable_only_limit(spent, "opus"));                                              // told another model by name
    CHECK(!fable_only_limit({{10080, 99, "Fable"}, {10080, 40, ""}}, ""));                // not used up
    CHECK(!fable_only_limit({{10080, 100, "Fable"}, {10080, 100, ""}}, ""));              // the account's week is too
    CHECK(!fable_only_limit({{10080, 100, "Fable"}}, ""));                                // the account's was not read
    CHECK(!fable_only_limit({{10080, 100, "Fable"}, {10080, 40, ""}, {300, 100, ""}}, ""));  // its five hours are out
    CHECK(fable_only_limit({{10080, 100, "Fable"}, {10080, 40, ""}}, "fable"));           // unread hours count as not
}

void test_a_choice_waits_until_something_else_happens() {
    Bench b(Harness::Mock, "main");
    CHECK(!awaits_choice(b.snap()));
    b.limit(b.prompt("one"));
    CHECK(awaits_choice(b.snap()) && !b.snap().credits.out());      // the model's, never the account's
    const auto request = b.snap().model_limit.request;
    CHECK(request != 0 && b.snap().model_limit.account == "main" && b.snap().model_limit.model == "fable");

    b.open();       // a restarted server still waits
    CHECK(awaits_choice(b.snap()) && b.snap().model_limit.request == request);

    // Another model is the choice made; the limited one again is not.
    CHECK(b.mgr->set_model_or_effort("7", true, "opus").is_ok() && !awaits_choice(b.snap()));
    CHECK(b.mgr->set_model_or_effort("7", true, "fable").is_ok() && awaits_choice(b.snap()));

    // Another turn: nothing waits while it runs. At its limit again it is a new request.
    const auto two = b.prompt("two");
    CHECK(!awaits_choice(b.snap()));
    b.limit(two);
    CHECK(awaits_choice(b.snap()) && b.snap().model_limit.request != request);
    CHECK(b.snap().model_limit.spent_accounts == std::vector<std::string>{"main"});

    // An answered turn ends it whole, the accounts it had tried too.
    proto::Done done;
    done.turn = b.prompt("three");
    done.outcome = proto::Outcome::Ok;
    b.say(done);
    CHECK(!awaits_choice(b.snap()) && b.snap().model_limit.request == 0 && b.snap().model_limit.spent_accounts.empty());

    // The person's stop ends it.
    b.limit(b.prompt("four"));
    CHECK(awaits_choice(b.snap()));
    CHECK(b.mgr->blank_slate("7", nullptr).is_ok() && !awaits_choice(b.snap()));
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
    fable.raw(rejected("seven_day_fable"));
    fable.raw(failed);
    CHECK(awaits_choice(fable.snap()) && !fable.snap().credits.out());
    Bench week(Harness::Claude, "main");
    week.prompt("go");
    week.raw(rejected("seven_day"));
    week.raw(failed);
    CHECK(!awaits_choice(week.snap()) && week.snap().credits.out());
}

}  // namespace

int main() {
    test_fable_only();
    test_a_choice_waits_until_something_else_happens();
    test_what_is_no_model_limit();
    test_claude_says_it();
    std::puts("model limit: ok");
    return 0;
}
