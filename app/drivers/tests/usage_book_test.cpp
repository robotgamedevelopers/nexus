// Usage per account, kept in the store (app/drivers/usage_book.h; swap row 2.11). The cases are v1.0.80's:
// tests/store/durable_test.cpp:1197-1213 (credits left and the spent window, per account), tests/sync/sync_test.cpp:
// 1108-1139 (windows by model, the limit mark, a lookup's reading), and src/server/supervisor.cpp:1306-1317 and
// 1544-1553 (a session's own usage). Each is run across a restart of the store, which v1 never survived.
// Unit test: an in-memory file system, no real time, no sockets, no processes but the mock host's.
#include "sessions.h"
#include "usage_book.h"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

int g_checks = 0;

[[noreturn]] void fail_at(const char* expr, int line) {
    std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
    std::abort();
}

#define CHECK(x)                          \
    do {                                  \
        ++g_checks;                       \
        if (!(x)) fail_at(#x, __LINE__);  \
    } while (0)

std::unique_ptr<st::Store> open_store(st::MemFs& fs, const char* dir) {
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(fs, dir, st::OpenOptions{}, store).is_ok());
    return store;
}

AccountUsage got(const st::Store& s, const char* account) {
    auto u = UsageBook::account(s, account);
    CHECK(u.has_value());
    return *u;
}

bool has_window(const AccountUsage& u, unsigned minutes, const char* model, unsigned used) {
    for (const auto& w : u.windows) {
        if (w.minutes == minutes && w.model == model && w.used_percent == used) return true;
    }
    return false;
}

// tests/store/durable_test.cpp:1197-1213: what `who` reads of each account's credits.
void credits_left_per_account_across_a_restart() {
    st::MemFs fs;
    {
        auto s = open_store(fs, "usage");
        // A Grok account's weekly window spent: 0% left, and that window is the spent one.
        CHECK(UsageBook::report_quota(*s, "g1", 10080, 100, "", 1000).is_ok());
        // Antigravity at its usage-limit mark: it always has fallback credits, so nothing is spent.
        CHECK(UsageBook::limit_reached(*s, "a1", 1000).is_ok());
        // A Codex lookup: weekly 100%, short 50%, with credits on.
        CHECK(UsageBook::set_verified(*s, "c1", 100, -1, 50, true, 1000).is_ok());
    }
    auto s = open_store(fs, "usage");
    const AccountUsage g1 = got(*s, "g1");
    CHECK(usage_least_left(g1, "grok-5", Harness::Grok) == std::optional<unsigned>(0));
    auto spent = usage_zero_window(g1, "grok-5", Harness::Grok);
    CHECK(spent.has_value() && spent->minutes == 10080 && spent->used_percent == 100 && spent->observed_ms == 1000);

    const AccountUsage a1 = got(*s, "a1");
    CHECK(has_window(a1, UsageBook::kLimitMinutes, "", 100));
    CHECK(!usage_least_left(a1, "gemini", Harness::Antigravity).has_value());
    CHECK(!usage_zero_window(a1, "gemini", Harness::Antigravity).has_value());
    // The same mark on an account with no fallback is 0% left.
    CHECK(usage_least_left(a1, "gemini", Harness::Grok) == std::optional<unsigned>(0));

    AccountUsage c1 = got(*s, "c1");
    CHECK(c1.fallback_credits);
    CHECK(!usage_least_left(c1, "gpt-6", Harness::Codex).has_value());
    CHECK(!usage_zero_window(c1, "gpt-6", Harness::Codex).has_value());
    // Credits off: the weekly window is spent.
    CHECK(UsageBook::set_verified(*s, "c1", 100, -1, 50, false, 2000).is_ok());
    c1 = got(*s, "c1");
    CHECK(usage_least_left(c1, "gpt-6", Harness::Codex) == std::optional<unsigned>(0));
    // Weekly 40%: the least left is the short window's 50%.
    CHECK(UsageBook::set_verified(*s, "c1", 40, -1, 50, false, 3000).is_ok());
    c1 = got(*s, "c1");
    CHECK(usage_least_left(c1, "gpt-6", Harness::Codex) == std::optional<unsigned>(50));
    CHECK(!usage_zero_window(c1, "gpt-6", Harness::Codex).has_value());
    CHECK(UsageBook::accounts(*s).size() == 3);
}

// tests/sync/sync_test.cpp:1108-1139: windows by model, the limit mark, and a lookup's reading.
void windows_by_model_and_the_limit_mark() {
    st::MemFs fs;
    auto s = open_store(fs, "usage");
    CHECK(UsageBook::report_quota(*s, "three", 10080, 37, "", 10).is_ok());
    CHECK(UsageBook::report_quota(*s, "three", 10080, 82, "Fable", 11).is_ok());
    AccountUsage three = got(*s, "three");
    CHECK(three.windows.size() == 2);
    // A Fable window applies to a Fable model (any case), not to another model; with no model named, only the
    // windows for every model apply.
    CHECK(usage_least_left(three, "claude-fable-5", Harness::Claude) == std::optional<unsigned>(18));
    CHECK(usage_least_left(three, "claude-opus-5-5", Harness::Claude) == std::optional<unsigned>(63));
    CHECK(usage_least_left(three, "", Harness::Claude) == std::optional<unsigned>(63));

    // A lookup reads weekly 10% and nothing of Fable or the short window: the Fable window goes.
    CHECK(UsageBook::set_verified(*s, "three", 10, -1, -1, true, 20).is_ok());
    three = got(*s, "three");
    CHECK(three.windows.size() == 1 && has_window(three, 10080, "", 10));
    // A usage-limit stop leaves the mark beside it.
    CHECK(UsageBook::limit_reached(*s, "three", 21).is_ok());
    CHECK(has_window(got(*s, "three"), UsageBook::kLimitMinutes, "", 100));
    // A reading at 100% is no reset: the mark stays.
    CHECK(UsageBook::report_quota(*s, "three", 10080, 100, "", 22).is_ok());
    CHECK(has_window(got(*s, "three"), UsageBook::kLimitMinutes, "", 100));
    // A reading under 100% of a real window is: the mark goes (it "showed 0% left forever" otherwise).
    CHECK(UsageBook::report_quota(*s, "three", 10080, 30, "Nimbus", 23).is_ok());
    three = got(*s, "three");
    CHECK(!has_window(three, UsageBook::kLimitMinutes, "", 100));
    CHECK(has_window(three, 10080, "", 100) && has_window(three, 10080, "Nimbus", 30));
    // The mark again, then a turn answered with no error takes it away.
    CHECK(UsageBook::limit_reached(*s, "three", 24).is_ok());
    CHECK(UsageBook::answered(*s, "three").is_ok());
    CHECK(!has_window(got(*s, "three"), UsageBook::kLimitMinutes, "", 100));
    // Windows are kept in v1's map order: by minutes, then model.
    CHECK(UsageBook::report_quota(*s, "three", 300, 5, "", 25).is_ok());
    three = got(*s, "three");
    CHECK(three.windows.front().minutes == 300);
    // The login went: nothing is known of the account.
    CHECK(UsageBook::forget(*s, "three").is_ok());
    CHECK(!UsageBook::account(*s, "three").has_value());
}

// v1's bound: 16 windows an account (src/sync/hub.cpp:3859); a kept window is always updated.
void sixteen_windows_an_account() {
    st::MemFs fs;
    auto s = open_store(fs, "usage");
    for (unsigned m = 1; m <= 17; ++m) CHECK(UsageBook::report_quota(*s, "busy", m, m, "", m).is_ok());
    AccountUsage busy = got(*s, "busy");
    CHECK(busy.windows.size() == UsageBook::kMaxWindows);
    CHECK(!has_window(busy, 17, "", 17));
    CHECK(UsageBook::report_quota(*s, "busy", 16, 99, "", 99).is_ok());
    CHECK(has_window(got(*s, "busy"), 16, "", 99));
    // A harness's percentage over 100 is kept as said and read as nothing left, as v1 does.
    CHECK(UsageBook::report_quota(*s, "busy", 1, 140, "", 100).is_ok());
    CHECK(usage_least_left(got(*s, "busy"), "", Harness::Claude) == std::optional<unsigned>(0));
}

void refuses_what_is_not_usage() {
    st::MemFs fs;
    auto s = open_store(fs, "usage");
    CHECK(!UsageBook::report_quota(*s, "", 300, 1, "", 1).is_ok());
    CHECK(!UsageBook::report_quota(*s, "bad name", 300, 1, "", 1).is_ok());
    CHECK(!UsageBook::report_quota(*s, "ok", 525601, 1, "", 1).is_ok());
    CHECK(!UsageBook::report_quota(*s, "ok", 300, 1, "two\nlines", 1).is_ok());
    CHECK(!UsageBook::session_usage(*s, "", "ok", proto::Usage{}, std::nullopt).is_ok());
    CHECK(UsageBook::accounts(*s).empty());
}

// src/server/supervisor.cpp:1306-1317 and 1544-1553: a session's own usage, summed per account.
void session_usage_with_a_restart_in_the_middle() {
    st::MemFs fs;
    proto::Usage turn;
    turn.input = 100;
    turn.output = 20;
    turn.cache_read = 5;
    {
        auto s = open_store(fs, "usage");
        // A harness that gives only each turn's usage: each done adds.
        CHECK(UsageBook::turn_done(*s, "g.1", "acct", turn, 0.5).is_ok());
        CHECK(UsageBook::turn_done(*s, "g.1", "acct", turn, 0.75).is_ok());
        // A second session on the same account, and one on another.
        CHECK(UsageBook::turn_done(*s, "g.2", "acct", turn, std::nullopt).is_ok());
        CHECK(UsageBook::turn_done(*s, "g.3", "other", turn, 9.0).is_ok());
    }
    {
        auto s = open_store(fs, "usage");
        auto one = UsageBook::session(*s, "g.1");
        CHECK(one.has_value() && one->input_tokens == 200 && one->output_tokens == 40 && one->cache_read_tokens == 10);
        CHECK(one->has_tokens && !one->saw_session_tokens && one->cost_usd == std::optional<double>(0.75));
        AccountTokens acct = UsageBook::account_tokens(*s, "acct");
        CHECK(acct.sessions == 2 && acct.input_tokens == 300 && acct.output_tokens == 60);
        CHECK(acct.cost_usd == std::optional<double>(0.75));
        // After the restart the harness reports the session's own totals: they replace the sum, and a done adds
        // nothing more (it would count the same tokens twice).
        proto::Usage totals;
        totals.input = 1000;
        totals.context_used = 42000;
        totals.context_window = 1000000;
        CHECK(UsageBook::session_usage(*s, "g.1", "acct", totals, 1.25).is_ok());
        CHECK(UsageBook::turn_done(*s, "g.1", "acct", turn, std::nullopt).is_ok());
    }
    auto s = open_store(fs, "usage");
    auto one = UsageBook::session(*s, "g.1");
    CHECK(one.has_value() && one->input_tokens == 1000 && one->output_tokens == 40 && one->saw_session_tokens);
    CHECK(one->context_used == std::optional<std::uint64_t>(42000));
    CHECK(one->context_window == std::optional<std::uint64_t>(1000000));
    CHECK(one->cost_usd == std::optional<double>(1.25));
    // A done with neither usage nor cost writes nothing.
    CHECK(UsageBook::turn_done(*s, "g.9", "acct", std::nullopt, std::nullopt).is_ok());
    CHECK(!UsageBook::session(*s, "g.9").has_value());
    // /clear: the session starts again; the account's sum loses it.
    CHECK(UsageBook::session_cleared(*s, "g.1").is_ok());
    CHECK(!UsageBook::session(*s, "g.1").has_value());
    AccountTokens acct = UsageBook::account_tokens(*s, "acct");
    CHECK(acct.sessions == 1 && acct.input_tokens == 100 && !acct.cost_usd.has_value());
    CHECK(UsageBook::account_tokens(*s, "other").cost_usd == std::optional<double>(9.0));
}

Status pass_through_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>&,
                         std::vector<int>&) {
    return Status::ok();
}

// The session manager feeds the book: a harness's quota, a usage-limit stop, a done's usage, an answered turn; and
// what it kept is there when the server opens again.
void the_session_manager_keeps_the_book() {
    st::MemFs fs;
    {
        auto s = open_store(fs, "srv");
        MockProcessHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(DriverSessionManager::open(*s, host, "guid", "/srv", mgr).is_ok());
        mgr->set_wall_wrapper(pass_through_wall);
        // Linked against the library as shipped: a Mock driver starts only for the admin seat.
        mgr->set_admin_authority([](const std::string&) { return true; });
        SessionConfig cfg;
        cfg.session_id = "7";
        cfg.ai_name = "ada";
        cfg.harness = Harness::Mock;
        cfg.account = "acct";
        cfg.binary = "/bin/mock";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        std::uint64_t t1 = 0;
        CHECK(mgr->submit_prompt("7", "work", &t1, false).is_ok());
        proto::Quota q;
        q.minutes = 10080;
        q.used_percent = 61;
        host.enqueue_stdout_all(proto::encode_driver_message(q));
        proto::Error lim;
        lim.turn = t1;
        lim.code = proto::ErrorCode::UsageLimit;
        lim.resets_at = 9000;
        host.enqueue_stdout_all(proto::encode_driver_message(lim));
        CHECK(mgr->poll_session("7", 0, 5000).is_ok());
        AccountUsage acct = got(*s, "acct");
        CHECK(has_window(acct, 10080, "", 61) && has_window(acct, UsageBook::kLimitMinutes, "", 100));
    }
    {
        auto s = open_store(fs, "srv");
        CHECK(has_window(got(*s, "acct"), UsageBook::kLimitMinutes, "", 100));
        MockProcessHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(DriverSessionManager::open(*s, host, "guid", "/srv", mgr, DriverFaultToggles{}, 10000000).is_ok());
        mgr->set_wall_wrapper(pass_through_wall);
        // Linked against the library as shipped: a Mock driver starts only for the admin seat.
        mgr->set_admin_authority([](const std::string&) { return true; });
        // Another session on the same account answers a turn.
        SessionConfig cfg;
        cfg.session_id = "8";
        cfg.ai_name = "bea";
        cfg.harness = Harness::Mock;
        cfg.account = "acct";
        cfg.binary = "/bin/mock";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        std::uint64_t t2 = 0;
        CHECK(mgr->submit_prompt("8", "work", &t2, false, 10000000).is_ok());
        proto::Text text;
        text.turn = t2;
        text.delta = "done";
        host.enqueue_stdout_all(proto::encode_driver_message(text));
        proto::Done dn;
        dn.turn = t2;
        dn.usage = proto::Usage{};
        dn.usage->input = 12;
        dn.usage->output = 3;
        dn.session_cost_usd = 0.25;
        host.enqueue_stdout_all(proto::encode_driver_message(dn));
        CHECK(mgr->poll_session("8", 0, 10000000).is_ok());
    }
    auto s = open_store(fs, "srv");
    const AccountUsage acct = got(*s, "acct");
    CHECK(!has_window(acct, UsageBook::kLimitMinutes, "", 100)); // the answered turn took the mark away
    CHECK(has_window(acct, 10080, "", 61));
    auto one = UsageBook::session(*s, "guid.8");
    CHECK(one.has_value() && one->input_tokens == 12 && one->output_tokens == 3);
    CHECK(one->account == "acct" && one->cost_usd == std::optional<double>(0.25));
}

} // namespace

int main() {
    credits_left_per_account_across_a_restart();
    windows_by_model_and_the_limit_mark();
    sixteen_windows_an_account();
    refuses_what_is_not_usage();
    session_usage_with_a_restart_in_the_middle();
    the_session_manager_keeps_the_book();
    std::printf("usage_book_test: %d checks passed\n", g_checks);
    return 0;
}
