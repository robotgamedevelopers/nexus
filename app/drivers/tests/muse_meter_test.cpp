// Muse's token reports reach the session's meter, one model call at a time.
// v1 backends.py:2812-2836 (muse_usage, taken here from rowan/drivers-gaps
// 4033fc632): each report adds one call's counts to the tally and sets the
// context and cost; it never sums input/output itself. So each report is
// exactly one Usage (the counts, added once by the book: session_add) and at
// most one MeterUpdate (the context and cost, set: session_context) — never
// both the MeterUpdate and a cost-only one per report (the double-send the
// refusals branch is removing). The running sums travel only on the
// MeterUpdate for what the session meter shows, which v1's add_tokens
// accumulates the same way; the book never adds them, so the session's total
// counts each token once.
// Adapter level plus the usage book on an in-memory store: no real time,
// sockets or network.
#include "adapters.h"
#include "muse_meter.h"
#include "usage_book.h"

#include "store/fs.h"
#include "store/store.h"

#include <cstdio>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

#define CHECK(x)                                                               \
    do {                                                                       \
        if (!(x)) {                                                            \
            std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", __LINE__);     \
            std::exit(1);                                                      \
        }                                                                      \
    } while (0)

struct Feed {
    HarnessAdapter adapter;
    std::vector<proto::DriverMessage> events;
    explicit Feed(Harness h) : adapter(h) {}
    void line(std::string_view text, std::uint64_t turn) {
        CHECK(adapter.feed_vendor_line(text, turn, events, 1000).is_ok());
    }
    template <class T> std::vector<T> all() const {
        std::vector<T> out;
        for (const auto& e : events) {
            if (const auto* t = std::get_if<T>(&e)) out.push_back(*t);
        }
        return out;
    }
};

const char* const kHead = R"({"method":"session/tokenUsage","params":{"sessionId":"s","turnId":"t",)";

// One Usage and one MeterUpdate per report, the sums growing across calls,
// the context and cost set the way v1 sets them.
void muse_token_reports_reach_the_meter_once() {
    Feed f(Harness::Muse);
    f.line(R"({"jsonrpc":"2.0","id":1,"result":{"session":{"id":"s"}}})", 0);
    f.adapter.begin_turn_context(2, "fixture", false, false, 1000);
    f.line(R"({"jsonrpc":"2.0","id":2,"result":{"turnId":"t"}})", 42);
    f.events.clear();
    f.line(std::string(kHead) +
               R"("promptTokens":100,"usage":{"cacheReadTokens":20,"cacheWriteTokens":10,"outputTokens":5},)"
               R"("cumulative":{"cost":{"partial":false,"usd":0.02}}}})",
           42);
    CHECK(f.all<proto::Usage>().size() == 1 && f.all<proto::MeterUpdate>().size() == 1);
    const auto u = f.all<proto::Usage>().front();
    CHECK(u.input == 70 && u.cache_read == 20 && u.cache_write == 10 && u.output == 5 && u.context_used == 105);
    auto m = f.all<proto::MeterUpdate>();
    CHECK(m.size() == 1 && m[0].usage);
    CHECK(m[0].usage->input == 70 && m[0].usage->cache_read == 20 && m[0].usage->cache_write == 10 &&
          m[0].usage->output == 5);
    CHECK(m[0].context_used == 105 && m[0].cost_usd == std::optional<double>(0.02));
    // The next call adds to the counts; its own total is the context; a partial cost is not said.
    f.events.clear();
    f.line(std::string(kHead) +
               R"("promptTokens":50,"totalTokens":61,"usage":{"cacheReadTokens":60,"outputTokens":1},)"
               R"("cumulative":{"cost":{"partial":true,"usd":9}}}})",
           42);
    CHECK(f.all<proto::Usage>().size() == 1 && f.all<proto::MeterUpdate>().size() == 1);
    m = f.all<proto::MeterUpdate>();
    CHECK(m.size() == 1);
    CHECK(m[1].usage->input == 70 && m[1].usage->cache_read == 80 && m[1].usage->cache_write == 10 &&
          m[1].usage->output == 6);
    CHECK(m[1].context_used == 61 && !m[1].cost_usd);
    CHECK(f.all<proto::Usage>()[1].output == 1 && f.all<proto::Usage>()[1].cache_read == 60);
    // Another turn's report, another session's, and one with no counts at all: none is the turn's.
    f.events.clear();
    f.line(R"({"method":"session/tokenUsage","params":{"sessionId":"s","turnId":"other","promptTokens":9}})", 42);
    f.line(R"({"method":"session/tokenUsage","params":{"sessionId":"x","turnId":"t","promptTokens":9}})", 42);
    f.line(std::string(kHead) + R"("usage":7}})", 42);
    CHECK(f.events.empty());
}

// The session's total counts each token once: the Usage reports add, the
// MeterUpdate sums never do (session_context sets only context and cost).
void muse_session_total_counts_each_token_once() {
    Feed f(Harness::Muse);
    f.line(R"({"jsonrpc":"2.0","id":1,"result":{"session":{"id":"s"}}})", 0);
    f.adapter.begin_turn_context(2, "fixture", false, false, 1000);
    f.line(R"({"jsonrpc":"2.0","id":2,"result":{"turnId":"t"}})", 42);
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "muse-meter", st::OpenOptions{}, store).is_ok());
    UsageBook book(*store);
    CHECK(book.load().is_ok());
    const auto feed_book = [&](std::string_view text) {
        f.events.clear();
        f.line(text, 42);
        for (const auto& e : f.events) CHECK(feed_usage(book, Harness::Muse, "s", "muse-acct", true, e, 1000).is_ok());
    };
    feed_book(std::string(kHead) +
              R"("promptTokens":100,"usage":{"cacheReadTokens":20,"cacheWriteTokens":10,"outputTokens":5},)"
              R"("cumulative":{"cost":{"partial":false,"usd":0.02}}}})");
    feed_book(std::string(kHead) +
              R"("promptTokens":50,"totalTokens":61,"usage":{"cacheReadTokens":60,"outputTokens":1},)"
              R"("cumulative":{"cost":{"partial":true,"usd":9}}}})");
    const auto got = book.session("s");
    CHECK(got.has_value());
    CHECK(got->input_tokens == 70 && got->output_tokens == 6);
    CHECK(got->cache_read_tokens == 80 && got->cache_write_tokens == 10);
    CHECK(got->context_used == std::optional<std::uint64_t>(61));
    CHECK(got->cost_usd == std::optional<double>(0.02));
    CHECK(got->has_tokens);
}

// The sums and the cost rule, pure: capped at 2**53 - 1 like v1's turn,
// no price without a full one, nothing said of nothing.
void muse_meter_sums_and_cost_rule() {
    MuseMeter m;
    JsonValue v;
    CHECK(parse_json("{}", v).is_ok());
    CHECK(!m.report(v).has_value());
    CHECK(parse_json(R"({"usage":7})", v).is_ok());
    CHECK(!m.report(v).has_value());
    CHECK(parse_json(R"({"promptTokens":100,"usage":{"outputTokens":5}})", v).is_ok());
    const auto first = m.report(v);
    CHECK(first.has_value() && first->usage && first->usage->input == 100 && first->usage->output == 5);
    CHECK(first->context_used == std::optional<std::uint64_t>(105) && !first->cost_usd);
    // A second call adds; saturation holds at 2**53 - 1.
    CHECK(parse_json(R"({"promptTokens":9007199254740991,"usage":{"outputTokens":1}})", v).is_ok());
    const auto capped = m.report(v);
    CHECK(capped.has_value() && capped->usage && capped->usage->input == 9007199254740991ULL &&
          capped->usage->output == 6);
    // Over the cap counts nothing new; a negative or missing price says none.
    CHECK(parse_json(R"({"promptTokens":9007199254740992,"cumulative":{"cost":{"partial":false,"usd":-1}}})", v).is_ok());
    const auto over = m.report(v);
    CHECK(!over.has_value());
    CHECK(parse_json(R"({"cumulative":{"cost":{"partial":false,"usd":0.5}}})", v).is_ok());
    const auto cost_only = m.report(v);
    CHECK(cost_only.has_value() && cost_only->cost_usd == std::optional<double>(0.5));
    CHECK(cost_only->usage && cost_only->usage->input == 9007199254740991ULL && cost_only->usage->output == 6);
}

}  // namespace

int main() {
#define RUN(call)                       \
    do {                                \
        std::printf("RUN %s\n", #call); \
        std::fflush(stdout);            \
        call;                           \
    } while (0)
    RUN(muse_token_reports_reach_the_meter_once());
    RUN(muse_session_total_counts_each_token_once());
    RUN(muse_meter_sums_and_cost_rule());
    std::printf("PASS muse_meter_test\n");
    return 0;
}
