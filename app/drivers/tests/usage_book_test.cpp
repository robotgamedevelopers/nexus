// Usage per account, kept in the store (app/drivers/usage_book.h; swap row 2.11). The cases are v1.0.80's:
// tests/store/durable_test.cpp:1197-1213 (credits left and the spent window, per account), tests/sync/sync_test.cpp:
// 1108-1139 (windows by model, the limit mark, a lookup's reading), src/sync/hub.cpp:3853 (subscriptions only),
// src/server/supervisor.cpp:1306-1317 and 1544-1553 (a session's own usage), and drivers/rpc/nexus_rpc/health.py and
// backends.py (how each harness's counts make the totals). Each is run across a restart of the store, which v1 never
// survived, and the book writes only when a number changes, in one commit per flush.
// Unit test: an in-memory file system, no real time, no sockets, no processes but the mock host's.
#include "adapters.h"
#include "sessions.h"
#include "usage_book.h"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <variant>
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

constexpr bool kSub = true;  // billed by subscription
constexpr bool kApi = false; // billed by API key

std::unique_ptr<st::Store> open_store(st::MemFs& fs, const char* dir) {
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(fs, dir, st::OpenOptions{}, store).is_ok());
    return store;
}

std::unique_ptr<UsageBook> open_book(st::Store& s) {
    auto b = std::make_unique<UsageBook>(s);
    CHECK(b->load().is_ok());
    return b;
}

AccountUsage got(const UsageBook& b, const char* account) {
    auto u = b.account(account);
    CHECK(u.has_value());
    return *u;
}

bool has_window(const AccountUsage& u, unsigned minutes, const char* model, unsigned used) {
    for (const auto& w : u.windows) {
        if (w.minutes == minutes && w.model == model && w.used_percent == used) return true;
    }
    return false;
}

proto::Usage counts(std::uint64_t in, std::uint64_t out) {
    proto::Usage u;
    u.input = in;
    u.output = out;
    return u;
}

// tests/store/durable_test.cpp:1197-1213: what `who` reads of each account's credits.
void credits_left_per_account_across_a_restart() {
    st::MemFs fs;
    {
        auto s = open_store(fs, "usage");
        auto b = open_book(*s);
        // A Grok account's weekly window spent: 0% left, and that window is the spent one.
        CHECK(b->report_quota("g1", kSub, 10080, 100, "", 1000).is_ok());
        // Antigravity at its usage-limit mark: it always has fallback credits, so nothing is spent.
        CHECK(b->limit_reached("a1", kSub, 1000).is_ok());
        // A Codex lookup: weekly 100%, short 50%, with credits on.
        CHECK(b->set_verified("c1", kSub, 100, -1, 50, true, 1000).is_ok());
        CHECK(b->flush().is_ok() && b->commits() == 1); // three accounts, one commit
    }
    auto s = open_store(fs, "usage");
    auto b = open_book(*s);
    const AccountUsage g1 = got(*b, "g1");
    CHECK(usage_least_left(g1, "grok-5", Harness::Grok) == std::optional<unsigned>(0));
    auto spent = usage_zero_window(g1, "grok-5", Harness::Grok);
    CHECK(spent.has_value() && spent->minutes == 10080 && spent->used_percent == 100 && spent->observed_ms == 1000);

    const AccountUsage a1 = got(*b, "a1");
    CHECK(has_window(a1, UsageBook::kLimitMinutes, "", 100));
    CHECK(!usage_least_left(a1, "gemini", Harness::Antigravity).has_value());
    CHECK(!usage_zero_window(a1, "gemini", Harness::Antigravity).has_value());
    CHECK(usage_least_left(a1, "gemini", Harness::Grok) == std::optional<unsigned>(0));

    CHECK(got(*b, "c1").fallback_credits);
    CHECK(!usage_least_left(got(*b, "c1"), "gpt-6", Harness::Codex).has_value());
    CHECK(b->set_verified("c1", kSub, 100, -1, 50, false, 2000).is_ok());
    CHECK(usage_least_left(got(*b, "c1"), "gpt-6", Harness::Codex) == std::optional<unsigned>(0));
    CHECK(b->set_verified("c1", kSub, 40, -1, 50, false, 3000).is_ok());
    CHECK(usage_least_left(got(*b, "c1"), "gpt-6", Harness::Codex) == std::optional<unsigned>(50));
    CHECK(!usage_zero_window(got(*b, "c1"), "gpt-6", Harness::Codex).has_value());
    CHECK(b->accounts().size() == 3);
}

// tests/sync/sync_test.cpp:1108-1139: windows by model, the limit mark, and a lookup's reading.
void windows_by_model_and_the_limit_mark() {
    st::MemFs fs;
    auto s = open_store(fs, "usage");
    auto b = open_book(*s);
    CHECK(b->report_quota("three", kSub, 10080, 37, "", 10).is_ok());
    CHECK(b->report_quota("three", kSub, 10080, 82, "Fable", 11).is_ok());
    AccountUsage three = got(*b, "three");
    CHECK(three.windows.size() == 2);
    CHECK(usage_least_left(three, "claude-fable-5", Harness::Claude) == std::optional<unsigned>(18));
    CHECK(usage_least_left(three, "claude-opus-5-5", Harness::Claude) == std::optional<unsigned>(63));
    CHECK(usage_least_left(three, "", Harness::Claude) == std::optional<unsigned>(63));
    CHECK(b->set_verified("three", kSub, 10, -1, -1, true, 20).is_ok());
    three = got(*b, "three");
    CHECK(three.windows.size() == 1 && has_window(three, 10080, "", 10));
    CHECK(b->limit_reached("three", kSub, 21).is_ok());
    CHECK(has_window(got(*b, "three"), UsageBook::kLimitMinutes, "", 100));
    CHECK(b->report_quota("three", kSub, 10080, 100, "", 22).is_ok());
    CHECK(has_window(got(*b, "three"), UsageBook::kLimitMinutes, "", 100));
    CHECK(b->report_quota("three", kSub, 10080, 30, "Nimbus", 23).is_ok());
    three = got(*b, "three");
    CHECK(!has_window(three, UsageBook::kLimitMinutes, "", 100));
    CHECK(has_window(three, 10080, "", 100) && has_window(three, 10080, "Nimbus", 30));
    CHECK(b->limit_reached("three", kSub, 24).is_ok());
    CHECK(b->answered("three").is_ok());
    CHECK(!has_window(got(*b, "three"), UsageBook::kLimitMinutes, "", 100));
    CHECK(b->report_quota("three", kSub, 300, 5, "", 25).is_ok());
    CHECK(got(*b, "three").windows.front().minutes == 300);
    CHECK(b->flush().is_ok());
    CHECK(b->forget("three").is_ok() && b->flush().is_ok());
    CHECK(!b->account("three").has_value());
    CHECK(!open_book(*s)->account("three").has_value()); // its record is gone from the store
}

void sixteen_windows_an_account() {
    st::MemFs fs;
    auto s = open_store(fs, "usage");
    auto b = open_book(*s);
    for (unsigned m = 1; m <= 17; ++m) CHECK(b->report_quota("busy", kSub, m, m, "", m).is_ok());
    CHECK(got(*b, "busy").windows.size() == UsageBook::kMaxWindows);
    CHECK(!has_window(got(*b, "busy"), 17, "", 17));
    CHECK(b->report_quota("busy", kSub, 16, 99, "", 99).is_ok());
    CHECK(has_window(got(*b, "busy"), 16, "", 99));
    CHECK(b->report_quota("busy", kSub, 1, 140, "", 100).is_ok());
    CHECK(usage_least_left(got(*b, "busy"), "", Harness::Claude) == std::optional<unsigned>(0));
}

void refuses_what_is_not_usage() {
    st::MemFs fs;
    auto s = open_store(fs, "usage");
    auto b = open_book(*s);
    CHECK(!b->report_quota("", kSub, 300, 1, "", 1).is_ok());
    CHECK(!b->report_quota("bad name", kSub, 300, 1, "", 1).is_ok());
    CHECK(!b->report_quota("ok", kSub, 525601, 1, "", 1).is_ok());
    CHECK(!b->report_quota("ok", kSub, 300, 1, "two\nlines", 1).is_ok());
    CHECK(!b->session_totals("", "ok", proto::Usage{}, std::nullopt).is_ok());
    CHECK(b->accounts().empty());
}

// A reading's time alone never writes; a number changing does, with the newest time; N rows are one commit.
void writes_only_when_a_number_changes() {
    st::MemFs fs;
    auto s = open_store(fs, "usage");
    auto b = open_book(*s);
    CHECK(b->report_quota("acct", kSub, 10080, 42, "", 1).is_ok());
    CHECK(b->flush().is_ok() && b->commits() == 1);
    const std::uint64_t seq_before = s->list("usage_account").front().version;
    for (std::uint64_t t = 2; t <= 1001; ++t) {
        CHECK(b->report_quota("acct", kSub, 10080, 42, "", t).is_ok());
        CHECK(b->flush().is_ok());
    }
    CHECK(b->commits() == 1); // 1,000 identical readings: zero commits
    CHECK(s->list("usage_account").front().version == seq_before);
    CHECK(got(*b, "acct").windows.front().observed_ms == 1001); // kept in memory
    CHECK(open_book(*s)->account("acct")->windows.front().observed_ms == 1);
    // The same through the session manager's path: a harness repeating the same quota line.
    for (int i = 0; i < 10; ++i) {
        proto::Quota q;
        q.minutes = 10080;
        q.used_percent = 42;
        feed_usage(*b, Harness::Codex, "g.1", "acct", kSub, q, 2000 + static_cast<std::uint64_t>(i));
        CHECK(b->flush().is_ok());
    }
    CHECK(b->commits() == 1);
    // A changed number writes, and the time written is the newest.
    CHECK(b->report_quota("acct", kSub, 10080, 43, "", 3000).is_ok());
    CHECK(b->flush().is_ok() && b->commits() == 2);
    CHECK(open_book(*s)->account("acct")->windows.front().observed_ms == 3000);
    // A meter update with three rows and totals: one commit.
    proto::MeterUpdate mu;
    mu.usage = counts(10, 2);
    for (unsigned m : {60u, 300u, 1440u}) {
        proto::Quota q;
        q.minutes = m;
        q.used_percent = 7;
        mu.quota.push_back(q);
    }
    feed_usage(*b, Harness::Codex, "g.1", "acct", kSub, mu, 4000);
    CHECK(b->flush().is_ok() && b->commits() == 3);
    // Nothing changed: no commit.
    CHECK(b->flush().is_ok() && b->commits() == 3);
}

// v1 hub.cpp:3853: an account billed by API key has no included usage, so no window and no limit mark is kept.
void api_billed_accounts_keep_no_windows() {
    st::MemFs fs;
    auto s = open_store(fs, "usage");
    auto b = open_book(*s);
    CHECK(b->report_quota("api", kApi, 10080, 50, "", 1).is_ok());
    CHECK(b->limit_reached("api", kApi, 2).is_ok());
    CHECK(b->set_verified("api", kApi, 100, -1, -1, true, 3).is_ok());
    CHECK(b->set_fallback("api", kApi, true).is_ok());
    proto::Quota q;
    q.minutes = 300;
    q.used_percent = 100;
    q.has_fallback_credits = true;
    feed_usage(*b, Harness::Claude, "g.1", "api", kApi, q, 4);
    CHECK(!b->account("api").has_value());
    CHECK(b->flush().is_ok() && b->commits() == 0);
    // Its sessions' tokens are kept all the same.
    feed_usage(*b, Harness::Mock, "g.1", "api", kApi, proto::DriverMessage{counts(5, 1)}, 5);
    CHECK(b->account_tokens("api").input_tokens == 5);
    // The same calls on a subscription keep them.
    CHECK(b->report_quota("sub", kSub, 10080, 50, "", 1).is_ok());
    CHECK(b->limit_reached("sub", kSub, 2).is_ok());
    CHECK(got(*b, "sub").windows.size() == 2);
}

// src/server/supervisor.cpp:1306-1317, 1544-1553: a session's own usage, summed per account, across restarts.
void session_usage_with_a_restart_in_the_middle() {
    st::MemFs fs;
    proto::Usage turn = counts(100, 20);
    turn.cache_read = 5;
    {
        auto s = open_store(fs, "usage");
        auto b = open_book(*s);
        CHECK(b->turn_done("g.1", "acct", turn, 0.5).is_ok());
        CHECK(b->turn_done("g.1", "acct", turn, 0.75).is_ok());
        CHECK(b->turn_done("g.2", "acct", turn, std::nullopt).is_ok());
        CHECK(b->turn_done("g.3", "other", turn, 9.0).is_ok());
        CHECK(b->flush().is_ok());
    }
    {
        auto s = open_store(fs, "usage");
        auto b = open_book(*s);
        auto one = b->session("g.1");
        CHECK(one.has_value() && one->input_tokens == 200 && one->output_tokens == 40 && one->cache_read_tokens == 10);
        CHECK(one->has_tokens && !one->saw_session_tokens && one->cost_usd == std::optional<double>(0.75));
        AccountTokens acct = b->account_tokens("acct");
        CHECK(acct.sessions == 2 && acct.input_tokens == 300 && acct.output_tokens == 60);
        proto::Usage totals = counts(1000, 0);
        totals.output.reset();
        totals.context_used = 42000;
        totals.context_window = 1000000;
        CHECK(b->session_totals("g.1", "acct", totals, 1.25).is_ok());
        CHECK(b->turn_done("g.1", "acct", turn, std::nullopt).is_ok());
        CHECK(b->flush().is_ok());
    }
    auto s = open_store(fs, "usage");
    auto b = open_book(*s);
    auto one = b->session("g.1");
    CHECK(one.has_value() && one->input_tokens == 1000 && one->output_tokens == 40 && one->saw_session_tokens);
    CHECK(one->context_used == std::optional<std::uint64_t>(42000));
    CHECK(one->context_window == std::optional<std::uint64_t>(1000000));
    CHECK(one->cost_usd == std::optional<double>(1.25));
    CHECK(b->turn_done("g.9", "acct", std::nullopt, std::nullopt).is_ok());
    CHECK(!b->session("g.9").has_value());
    // /clear: the session starts again; the account's sum loses it.
    CHECK(b->session_cleared("g.1").is_ok() && b->flush().is_ok());
    CHECK(!open_book(*s)->session("g.1").has_value());
    AccountTokens acct = b->account_tokens("acct");
    CHECK(acct.sessions == 1 && acct.input_tokens == 100 && !acct.cost_usd.has_value());
    CHECK(b->account_tokens("other").cost_usd == std::optional<double>(9.0));
    // A session the manager no longer has: its record goes.
    CHECK(b->keep_sessions({"g.3"}).is_ok() && b->flush().is_ok());
    CHECK(!open_book(*s)->session("g.2").has_value() && open_book(*s)->session("g.3").has_value());
    CHECK(b->account_tokens("acct").sessions == 0);
}

std::uint64_t input_of(const UsageBook& b, const char* session) {
    auto r = b.session(session);
    return r ? r->input_tokens : 0;
}

void feed_lines(HarnessAdapter& a, const std::vector<std::string>& lines, UsageBook& b, Harness h,
                std::uint64_t turn = 1) {
    for (const auto& line : lines) {
        std::vector<proto::DriverMessage> evs;
        CHECK(a.feed_vendor_line(line, turn, evs).is_ok());
        for (const auto& ev : evs) feed_usage(b, h, "s", "acct", kSub, ev, 1);
    }
}

// Each harness's counts as v1 made the session's totals (drivers/rpc/nexus_rpc/health.py, backends.py; the Claude
// driver's done).
void tokens_harness_by_harness() {
    st::MemFs fs;
    auto s = open_store(fs, "usage");
    {
        // Claude reports no session totals: each turn's done adds (Supervisor's done).
        auto b = open_book(*s);
        proto::Done d1;
        d1.usage = counts(10, 1);
        d1.session_cost_usd = 0.1;
        feed_usage(*b, Harness::Claude, "s", "acct", kSub, d1, 1);
        feed_usage(*b, Harness::Claude, "s", "acct", kSub, d1, 2);
        CHECK(input_of(*b, "s") == 20 && b->session("s")->cost_usd == std::optional<double>(0.1));
    }
    {
        // Codex: thread/tokenUsage's total is the thread's sum (set_total_tokens), so a done adds nothing more.
        UsageBook b(*s);
        proto::MeterUpdate mu;
        mu.usage = counts(500, 50);
        mu.context_window = 272000;
        feed_usage(b, Harness::Codex, "s", "acct", kSub, mu, 1);
        mu.usage = counts(800, 60);
        feed_usage(b, Harness::Codex, "s", "acct", kSub, mu, 2);
        proto::Done d;
        d.usage = counts(300, 10);
        feed_usage(b, Harness::Codex, "s", "acct", kSub, d, 3);
        CHECK(input_of(b, "s") == 800 && b.session("s")->output_tokens == 60);
        CHECK(b.session("s")->context_window == std::optional<std::uint64_t>(272000));
    }
    {
        // Grok: response_completed counts are live until the turn's summary replaces them (commit_live_tokens);
        // usage_update gives the context and the cost, never tokens.
        UsageBook b(*s);
        HarnessAdapter grok(Harness::Grok);
        feed_lines(grok,
                   {R"({"method":"_x.ai/session_notification","params":{"sessionId":"root","update":{"sessionUpdate":"response_completed","usage":{"input_tokens":40,"output_tokens":4}}}})",
                    R"({"method":"_x.ai/session_notification","params":{"sessionId":"root","update":{"sessionUpdate":"response_completed","usage":{"input_tokens":60,"output_tokens":6}}}})",
                    R"({"method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"usage_update","used":5000,"size":200000,"cost":{"amount":0.5,"currency":"USD"},"usage":{"inputTokens":999}}}})"},
                   b, Harness::Grok);
        CHECK(input_of(b, "s") == 0); // live only, and no tokens from usage_update
        CHECK(b.session("s")->context_used == std::optional<std::uint64_t>(5000));
        CHECK(b.session("s")->cost_usd == std::optional<double>(0.5));
        proto::Done d;
        d.usage = counts(120, 11);
        feed_usage(b, Harness::Grok, "s", "acct", kSub, d, 2);
        CHECK(input_of(b, "s") == 120 && b.session("s")->output_tokens == 11); // the summary, not 100 + 120
        // A turn with no summary: its live counts stand (finalize_live_tokens).
        feed_lines(grok,
                   {R"({"method":"_x.ai/session_notification","params":{"sessionId":"root","update":{"sessionUpdate":"response_completed","usage":{"input_tokens":7,"output_tokens":1}}}})"},
                   b, Harness::Grok);
        feed_usage(b, Harness::Grok, "s", "acct", kSub, proto::Done{}, 3);
        CHECK(input_of(b, "s") == 127);
    }
    {
        // Antigravity: each prompt's own count is added (acp_usage), a silent steer's as much as a turn's; its
        // usage_update gives no tokens.
        UsageBook b(*s);
        feed_usage(b, Harness::Antigravity, "s", "acct", kSub, proto::DriverMessage{counts(30, 3)}, 1);
        proto::Done d;
        d.usage = counts(70, 7);
        feed_usage(b, Harness::Antigravity, "s", "acct", kSub, d, 2);
        HarnessAdapter agy(Harness::Antigravity);
        feed_lines(agy,
                   {R"({"method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"usage_update","used":9000,"size":1000000,"usage":{"inputTokens":5000}}}})"},
                   b, Harness::Antigravity);
        CHECK(input_of(b, "s") == 100 && b.session("s")->output_tokens == 10);
        CHECK(b.session("s")->context_used == std::optional<std::uint64_t>(9000));
    }
    {
        // Muse: each session/tokenUsage is one model call, added (muse_usage): promptTokens less its cache reads
        // and writes; the context is totalTokens; the cost only when no leg lacked a price.
        UsageBook b(*s);
        HarnessAdapter muse(Harness::Muse);
        feed_lines(muse,
                   {R"({"jsonrpc":"2.0","method":"turn/started","params":{"turnId":"t1"}})",
                    R"({"jsonrpc":"2.0","method":"session/tokenUsage","params":{"turnId":"t1","promptTokens":100,"totalTokens":130,"usage":{"cacheReadTokens":20,"cacheWriteTokens":5,"outputTokens":30},"cumulative":{"cost":{"usd":0.02,"partial":false}}}})",
                    R"({"jsonrpc":"2.0","method":"session/tokenUsage","params":{"turnId":"t1","promptTokens":50,"usage":{"outputTokens":10},"cumulative":{"cost":{"usd":0.09,"partial":true}}}})"},
                   b, Harness::Muse);
        auto r = b.session("s");
        CHECK(r.has_value() && r->input_tokens == 75 + 50 && r->output_tokens == 40);
        CHECK(r->cache_read_tokens == 20 && r->cache_write_tokens == 5);
        CHECK(r->context_used == std::optional<std::uint64_t>(60)); // the second call: 50 + 10
        CHECK(r->cost_usd == std::optional<double>(0.02));          // the partial cost is not said
    }
    {
        // The nexus protocol's own usage line (Mock) is the session's totals (v1 session-usage).
        UsageBook b(*s);
        feed_usage(b, Harness::Mock, "s", "acct", kSub, proto::DriverMessage{counts(9, 1)}, 1);
        feed_usage(b, Harness::Mock, "s", "acct", kSub, proto::DriverMessage{counts(12, 2)}, 2);
        CHECK(input_of(b, "s") == 12 && b.session("s")->saw_session_tokens);
    }
}

template <class T>
std::vector<T> events_of(HarnessAdapter& a, const std::string& line, std::uint64_t turn) {
    std::vector<proto::DriverMessage> evs;
    CHECK(a.feed_vendor_line(line, turn, evs).is_ok());
    std::vector<T> out;
    for (const auto& e : evs) {
        if (const auto* t = std::get_if<T>(&e)) out.push_back(*t);
    }
    return out;
}

// The adapters' own counts from real vendor lines, before the book: cached input is counted once.
void adapters_count_cached_input_once() {
    {
        // Grok's prompt result: the turn's summary is _meta.usage, its inputTokens holding the cache reads and writes
        // (v1 acp_usage, replace_live); the context is _meta.totalTokens.
        HarnessAdapter grok(Harness::Grok);
        (void)events_of<proto::Done>(grok, R"({"id":1,"result":{"sessionId":"root"}})", 0);
        // response_completed's input_tokens is already the uncached input (v1 backends.py, grok-1.0.92): kept.
        const auto live = events_of<proto::Usage>(
            grok,
            R"({"method":"_x.ai/session_notification","params":{"sessionId":"root","update":{"sessionUpdate":"response_completed","usage":{"input_tokens":40,"cache_read_input_tokens":10,"output_tokens":4}}}})",
            1);
        CHECK(live.size() == 1 && live[0].input == std::optional<std::uint64_t>(40));
        const auto done = events_of<proto::Done>(
            grok,
            R"({"id":2,"result":{"stopReason":"end_turn","_meta":{"totalTokens":5300,"usage":{"inputTokens":1000,"cachedReadTokens":600,"cacheCreationTokens":100,"outputTokens":50}}}})",
            1);
        CHECK(done.size() == 1 && done[0].usage.has_value());
        CHECK(done[0].usage->input == std::optional<std::uint64_t>(300));
        CHECK(done[0].usage->cache_read == std::optional<std::uint64_t>(600));
        CHECK(done[0].usage->cache_write == std::optional<std::uint64_t>(100));
        CHECK(done[0].usage->output == std::optional<std::uint64_t>(50));
        CHECK(done[0].usage->context_used == std::optional<std::uint64_t>(5300));
        // Into the book: the summary replaces the live 40.
        st::MemFs fs;
        auto s = open_store(fs, "usage");
        UsageBook b(*s);
        feed_usage(b, Harness::Grok, "s", "acct", kSub, live[0], 1);
        feed_usage(b, Harness::Grok, "s", "acct", kSub, done[0], 2);
        CHECK(b.session("s")->input_tokens == 300 && b.session("s")->context_used == std::optional<std::uint64_t>(5300));
    }
    {
        // Codex: an update with no total adds its call's own counts, less the cached input (v1 codex_usage).
        HarnessAdapter codex(Harness::Codex);
        (void)events_of<proto::Usage>(codex, R"({"method":"turn/started","params":{"threadId":"root","turn":{"id":"t"}}})",
                                      7);
        const std::string line =
            R"({"method":"thread/tokenUsage/updated","params":{"threadId":"root","turnId":"t","tokenUsage":{"last":{"inputTokens":20,"cachedInputTokens":4,"outputTokens":7,"totalTokens":27},"modelContextWindow":200000}}})";
        st::MemFs fs;
        auto s = open_store(fs, "usage");
        UsageBook b(*s);
        for (int i = 0; i < 2; ++i) {
            std::vector<proto::DriverMessage> evs;
            CHECK(codex.feed_vendor_line(line, 7, evs).is_ok());
            bool saw_usage = false;
            for (const auto& e : evs) {
                if (const auto* u = std::get_if<proto::Usage>(&e)) {
                    saw_usage = true;
                    CHECK(u->input == std::optional<std::uint64_t>(16) && u->cache_read == std::optional<std::uint64_t>(4));
                }
                feed_usage(b, Harness::Codex, "s", "acct", kSub, e, 1);
            }
            CHECK(saw_usage);
        }
        CHECK(b.session("s")->input_tokens == 32 && b.session("s")->output_tokens == 14);
        CHECK(b.session("s")->context_window == std::optional<std::uint64_t>(200000));
    }
}

// Grok's turn end as v1 reads it (backends.py:2718-2726): _meta.usage replaces the live counts; _meta with only
// totalTokens, or no _meta at all, leaves them standing (acp_usage(None, replace_live=True), finalize_live_tokens),
// and a result's own usage is never read for Grok. An ACP usage's cache writes are cachedWriteTokens first.
void grok_turn_ends_keep_live_counts_without_a_summary() {
    const std::string live_line =
        R"({"method":"_x.ai/session_notification","params":{"sessionId":"root","update":{"sessionUpdate":"response_completed","usage":{"input_tokens":40,"output_tokens":4}}}})";
    {
        // _meta with totalTokens and no usage: the context, and the live 40/4.
        HarnessAdapter grok(Harness::Grok);
        (void)events_of<proto::Done>(grok, R"({"id":1,"result":{"sessionId":"root"}})", 0);
        st::MemFs fs;
        auto s = open_store(fs, "usage");
        UsageBook b(*s);
        feed_lines(grok, {live_line, R"({"id":2,"result":{"stopReason":"end_turn","_meta":{"totalTokens":5300}}})"}, b,
                   Harness::Grok);
        auto r = b.session("s");
        CHECK(r.has_value() && r->input_tokens == 40 && r->output_tokens == 4);
        CHECK(r->context_used == std::optional<std::uint64_t>(5300));
    }
    {
        // No _meta: the result's usage is not Grok's summary; the live counts stand.
        HarnessAdapter grok(Harness::Grok);
        (void)events_of<proto::Done>(grok, R"({"id":1,"result":{"sessionId":"root"}})", 0);
        const auto done = events_of<proto::Done>(
            grok, R"({"id":2,"result":{"stopReason":"end_turn","usage":{"inputTokens":900,"outputTokens":90}}})", 1);
        CHECK(done.size() == 1 && !done[0].usage.has_value());
        st::MemFs fs;
        auto s = open_store(fs, "usage");
        UsageBook b(*s);
        feed_lines(grok, {live_line}, b, Harness::Grok);
        feed_usage(b, Harness::Grok, "s", "acct", kSub, done[0], 2);
        CHECK(b.session("s")->input_tokens == 40 && b.session("s")->output_tokens == 4);
    }
    {
        // Both cache-write keys: cachedWriteTokens is the one taken, as v1's acp_usage.
        HarnessAdapter agy(Harness::Antigravity);
        const auto done = events_of<proto::Done>(
            agy,
            R"({"id":3,"result":{"stopReason":"end_turn","usage":{"inputTokens":100,"cachedReadTokens":10,"cachedWriteTokens":20,"cacheCreationTokens":70,"outputTokens":5}}})",
            1);
        CHECK(done.size() == 1 && done[0].usage.has_value());
        CHECK(done[0].usage->cache_write == std::optional<std::uint64_t>(20) &&
              done[0].usage->input == std::optional<std::uint64_t>(70));
    }
}

// Antigravity's answers to steers are never counted (v1 driver.py:472-493 marks a steer answered or refused; only
// the prompt's own result counts, backends.py:2730). Real lines of drivers/rpc/fixtures/
// antigravity-1.5.16-subagent-prompt-during.json: prompt 3, a prompt sent during it (v2 sends it as a steer, so its
// answer carries v2's steer id in place of the fixture's 4), then prompt 5. v1 counts 20 + 10 input, 10 + 5 output.
void antigravity_steer_answers_are_not_counted() {
    st::MemFs fs;
    auto s = open_store(fs, "usage");
    UsageBook b(*s);
    HarnessAdapter agy(Harness::Antigravity);
    agy.begin_turn_context(3, "PARENT-TASK: Start a sub-agent to run hostname, then end your turn.", false, false, 141);
    feed_lines(agy,
               {R"({"jsonrpc": "2.0", "method": "session/update", "params": {"sessionId": "009f27b6-0949-45b8-9952-03ff90da0165", "update": {"sessionUpdate": "usage_update", "size": 1000000, "used": 15}}})",
                R"({"jsonrpc": "2.0", "method": "session/update", "params": {"sessionId": "009f27b6-0949-45b8-9952-03ff90da0165", "update": {"content": {"text": "parent-reply-4", "type": "text"}, "sessionUpdate": "agent_message_chunk"}}})"},
               b, Harness::Antigravity);
    // "act-in-turn1 prompt": the person's prompt during the turn, sent as steer 1.
    agy.on_steer_dispatched(1, true);
    feed_lines(agy,
               {R"({"id": 3, "jsonrpc": "2.0", "result": {"stopReason": "end_turn", "usage": {"cachedReadTokens": 0, "cachedWriteTokens": 0, "inputTokens": 20, "outputTokens": 10, "thoughtTokens": 0, "totalTokens": 30}}})",
                R"({"jsonrpc": "2.0", "method": "session/update", "params": {"sessionId": "009f27b6-0949-45b8-9952-03ff90da0165", "update": {"content": {"text": "parent-reply-6", "type": "text"}, "sessionUpdate": "agent_message_chunk"}}})"},
               b, Harness::Antigravity);
    CHECK(b.session("s").has_value() && b.session("s")->input_tokens == 20); // prompt 3's own count, added
    std::vector<proto::DriverMessage> evs;
    CHECK(agy.feed_vendor_line(
                 R"({"id": "nexus-steer-1", "jsonrpc": "2.0", "result": {"stopReason": "end_turn", "usage": {"cachedReadTokens": 0, "cachedWriteTokens": 0, "inputTokens": 20, "outputTokens": 10, "thoughtTokens": 0, "totalTokens": 30}}})",
                 1, evs)
              .is_ok());
    bool closed = false;
    for (const auto& e : evs) {
        CHECK(std::get_if<proto::Usage>(&e) == nullptr);
        if (const auto* d = std::get_if<proto::Done>(&e)) {
            closed = true;
            CHECK(!d->usage.has_value() && !d->session_cost_usd.has_value());
        }
        feed_usage(b, Harness::Antigravity, "s", "acct", kSub, e, 2);
    }
    CHECK(closed); // the steer's answer ended the turn (the guard that the injected answer was taken as a steer's)
    CHECK(agy.delivered_steers() == std::vector<std::uint64_t>{1});
    CHECK(b.session("s")->input_tokens == 20 && b.session("s")->output_tokens == 10);
    // A silent answer to a steer (the model said nothing) is not counted either.
    agy.begin_turn_context(4, "Next turn", true, false, 9200);
    agy.on_steer_dispatched(2, false);
    feed_lines(agy, {R"({"id": 4, "jsonrpc": "2.0", "result": {"stopReason": "end_turn"}})"}, b, Harness::Antigravity, 2);
    evs.clear();
    CHECK(agy.feed_vendor_line(
                 R"({"jsonrpc":"2.0","id":"nexus-steer-2","error":{"code":-32603,"message":"model output must contain either output text or tool calls","data":{"usage":{"inputTokens":700,"outputTokens":0,"cachedReadTokens":100}}}})",
                 2, evs)
              .is_ok());
    bool silent_closed = false;
    for (const auto& e : evs) {
        CHECK(std::get_if<proto::Usage>(&e) == nullptr);
        if (const auto* d = std::get_if<proto::Done>(&e)) {
            silent_closed = true;
            CHECK(!d->usage.has_value());
        }
        feed_usage(b, Harness::Antigravity, "s", "acct", kSub, e, 3);
    }
    CHECK(silent_closed);
    CHECK(b.session("s")->input_tokens == 20);
    // Turn 2, prompt 5: its own count is added.
    agy.begin_turn_context(5, "Next turn: what did the sub-agent report?", false, false, 18145);
    feed_lines(agy,
               {R"({"jsonrpc": "2.0", "method": "session/update", "params": {"sessionId": "009f27b6-0949-45b8-9952-03ff90da0165", "update": {"content": {"text": "parent-reply-9", "type": "text"}, "sessionUpdate": "agent_message_chunk"}}})",
                R"({"id": 5, "jsonrpc": "2.0", "result": {"stopReason": "end_turn", "usage": {"cachedReadTokens": 0, "cachedWriteTokens": 0, "inputTokens": 10, "outputTokens": 5, "thoughtTokens": 0, "totalTokens": 15}}})"},
               b, Harness::Antigravity, 3);
    CHECK(b.session("s")->input_tokens == 30 && b.session("s")->output_tokens == 15);
}

// accounts.json names the accounts: any other's readings go and none is kept (v1 hub.cpp:3775-3778, 3852-3853); a
// call with nothing in it keeps no record.
void only_named_accounts_and_nothing_from_nothing() {
    st::MemFs fs;
    auto s = open_store(fs, "usage");
    auto b = open_book(*s);
    CHECK(b->report_quota("kept", kSub, 10080, 10, "", 1).is_ok());
    CHECK(b->report_quota("gone", kSub, 10080, 20, "", 1).is_ok());
    CHECK(b->flush().is_ok());
    CHECK(b->set_known_accounts({{"kept", "codex"}}).is_ok() && b->flush().is_ok());
    CHECK(!b->account("gone").has_value() && !open_book(*s)->account("gone").has_value());
    CHECK(b->report_quota("gone", kSub, 10080, 30, "", 2).is_ok());
    CHECK(b->limit_reached("stranger", kSub, 2).is_ok());
    CHECK(!b->account("gone").has_value() && !b->account("stranger").has_value());
    CHECK(b->account("kept").has_value());
    const auto commits = b->commits();
    CHECK(b->session_context("g.1", "kept", proto::Usage{}, std::nullopt).is_ok());
    CHECK(b->session_totals("g.1", "kept", proto::Usage{}, std::nullopt).is_ok());
    CHECK(b->turn_done("g.1", "kept", proto::Usage{}, std::nullopt).is_ok());
    CHECK(b->flush().is_ok() && b->commits() == commits);
    CHECK(!b->session("g.1").has_value() && b->account_tokens("kept").sessions == 0);
}

// v1 Hub::take (hub.cpp:3757-3760 sameLogin, 3771-3778): an account whose login changed (another provider, or for
// Claude another email) loses its readings and credits; the same login keeps them, across a restart too.
void a_changed_login_forgets_the_account() {
    st::MemFs fs;
    auto s = open_store(fs, "usage");
    const std::string first = UsageBook::login_key("claude", "one@example.test");
    const std::string second = UsageBook::login_key("claude", "two@example.test");
    CHECK(first != second && UsageBook::login_key("codex", "a@example.test") == UsageBook::login_key("codex", ""));
    auto b = open_book(*s);
    CHECK(b->set_known_accounts({{"main", first}, {"other", "codex"}}).is_ok());
    CHECK(b->report_quota("main", kSub, 10080, 40, "", 1).is_ok());
    CHECK(b->set_fallback("main", kSub, true).is_ok());
    CHECK(b->report_quota("other", kSub, 300, 5, "", 1).is_ok());
    CHECK(b->flush().is_ok());
    // The same logins again: nothing goes and nothing is written.
    const auto commits = b->commits();
    CHECK(b->set_known_accounts({{"main", first}, {"other", "codex"}}).is_ok() && b->flush().is_ok());
    CHECK(b->commits() == commits && b->account("main").has_value());
    // After a restart the kept login is read back: still the same login.
    auto r = open_book(*s);
    CHECK(r->account("main").has_value() && r->account("main")->login == first);
    CHECK(r->set_known_accounts({{"main", first}, {"other", "codex"}}).is_ok() && r->flush().is_ok());
    CHECK(r->commits() == 0 && r->account("main")->fallback_credits);
    // Claude signed in as another email: main's windows and credits go, in the store too; other keeps its own.
    CHECK(r->set_known_accounts({{"main", second}, {"other", "codex"}}).is_ok() && r->flush().is_ok());
    CHECK(!r->account("main").has_value() && !open_book(*s)->account("main").has_value());
    CHECK(r->account("other").has_value());
    // Another provider under the same name is another login too.
    CHECK(r->set_known_accounts({{"main", second}, {"other", "grok"}}).is_ok() && r->flush().is_ok());
    CHECK(!r->account("other").has_value() && !open_book(*s)->account("other").has_value());
    // A reading under the new login is kept, under it.
    CHECK(r->report_quota("main", kSub, 10080, 7, "", 3).is_ok() && r->flush().is_ok());
    const auto reopened = open_book(*s)->account("main");
    CHECK(reopened.has_value() && reopened->login == second && reopened->windows.size() == 1);
}

Status pass_through_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>&,
                         std::vector<int>&) {
    return Status::ok();
}

std::unique_ptr<DriverSessionManager> open_mgr(st::Store& s, MockProcessHost& host, std::uint64_t now_ms) {
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(DriverSessionManager::open(s, host, "guid", "/srv", mgr, DriverFaultToggles{}, now_ms).is_ok());
    mgr->set_wall_wrapper(pass_through_wall);
    // Linked against the library as shipped: a Mock driver starts only for the admin seat.
    mgr->set_admin_authority([](const std::string&) { return true; });
    return mgr;
}

SessionConfig mock_cfg(const char* id, const char* ai, const char* account, bool api_billed = false) {
    SessionConfig cfg;
    cfg.session_id = id;
    cfg.ai_name = ai;
    cfg.harness = Harness::Mock;
    cfg.account = account;
    cfg.api_billed = api_billed;
    cfg.binary = "/bin/mock";
    return cfg;
}

// The session manager feeds the book: a harness's quota, a usage-limit stop, a done's usage, an answered turn, an
// API-billed account, a refused login; and what it kept is there when the server opens again.
void the_session_manager_keeps_the_book() {
    st::MemFs fs;
    {
        auto s = open_store(fs, "srv");
        MockProcessHost host;
        auto mgr = open_mgr(*s, host, 0);
        CHECK(mgr->create_or_update_session(mock_cfg("7", "ada", "acct")).is_ok());
        CHECK(mgr->create_or_update_session(mock_cfg("9", "cy", "api", true)).is_ok());
        std::uint64_t t1 = 0, t9 = 0;
        CHECK(mgr->submit_prompt("7", "work", &t1, false).is_ok());
        CHECK(mgr->submit_prompt("9", "work", &t9, false).is_ok());
        proto::Quota q;
        q.minutes = 10080;
        q.used_percent = 61;
        host.enqueue_stdout_all(proto::encode_driver_message(q));
        proto::Error lim;
        lim.code = proto::ErrorCode::UsageLimit;
        lim.resets_at = 9000;
        lim.turn = t1;
        host.enqueue_stdout_all(proto::encode_driver_message(lim));
        CHECK(mgr->poll_session("7", 0, 5000).is_ok());
        CHECK(mgr->poll_session("9", 0, 5000).is_ok());
        const AccountUsage acct = got(mgr->usage_book(), "acct");
        CHECK(has_window(acct, 10080, "", 61) && has_window(acct, UsageBook::kLimitMinutes, "", 100));
        CHECK(!mgr->usage_book().account("api").has_value()); // API-billed: no windows
    }
    {
        auto s = open_store(fs, "srv");
        CHECK(has_window(got(*open_book(*s), "acct"), UsageBook::kLimitMinutes, "", 100));
        MockProcessHost host;
        auto mgr = open_mgr(*s, host, 10000000);
        CHECK(mgr->session("9")->config.api_billed); // the billing is kept with the session
        CHECK(mgr->create_or_update_session(mock_cfg("8", "bea", "acct")).is_ok());
        std::uint64_t t2 = 0;
        CHECK(mgr->submit_prompt("8", "work", &t2, false, 10000000).is_ok());
        proto::Text text;
        text.turn = t2;
        text.delta = "done";
        host.enqueue_stdout_all(proto::encode_driver_message(text));
        proto::Done dn;
        dn.turn = t2;
        dn.usage = counts(12, 3);
        dn.session_cost_usd = 0.25;
        host.enqueue_stdout_all(proto::encode_driver_message(dn));
        CHECK(mgr->poll_session("8", 0, 10000000).is_ok());
    }
    {
        auto s = open_store(fs, "srv");
        auto b = open_book(*s);
        const AccountUsage acct = got(*b, "acct");
        CHECK(!has_window(acct, UsageBook::kLimitMinutes, "", 100)); // the answered turn took the mark away
        CHECK(has_window(acct, 10080, "", 61));
        auto one = b->session("guid.8");
        CHECK(one.has_value() && one->input_tokens == 12 && one->output_tokens == 3);
        CHECK(one->account == "acct" && one->cost_usd == std::optional<double>(0.25));
        // A refused login (v1 Hub::needsSignIn) forgets the account's usage.
        MockProcessHost host;
        auto mgr = open_mgr(*s, host, 20000000);
        std::uint64_t t3 = 0;
        CHECK(mgr->submit_prompt("8", "again", &t3, false, 20000000).is_ok());
        proto::Error refused;
        refused.code = proto::ErrorCode::NoCredential;
        refused.turn = t3;
        host.enqueue_stdout_all(proto::encode_driver_message(refused));
        CHECK(mgr->poll_session("8", 0, 20000000).is_ok());
        CHECK(!mgr->usage_book().account("acct").has_value());
    }
    auto s = open_store(fs, "srv");
    CHECK(!open_book(*s)->account("acct").has_value());
}

} // namespace

int main() {
    credits_left_per_account_across_a_restart();
    windows_by_model_and_the_limit_mark();
    sixteen_windows_an_account();
    refuses_what_is_not_usage();
    writes_only_when_a_number_changes();
    api_billed_accounts_keep_no_windows();
    session_usage_with_a_restart_in_the_middle();
    tokens_harness_by_harness();
    adapters_count_cached_input_once();
    grok_turn_ends_keep_live_counts_without_a_summary();
    antigravity_steer_answers_are_not_counted();
    only_named_accounts_and_nothing_from_nothing();
    a_changed_login_forgets_the_account();
    the_session_manager_keeps_the_book();
    std::printf("usage_book_test: %d checks passed\n", g_checks);
    return 0;
}
