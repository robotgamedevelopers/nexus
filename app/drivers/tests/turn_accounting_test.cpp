// What a harness says of a turn's end and of its tokens, as v1.0.80's drivers took it:
//   - an ACP prompt (Grok, Antigravity) that ended for any reason but end_turn was cut: the turn failed, what was said
//     stands (drivers/rpc/nexus_rpc/backends.py:2738-2739);
//   - Muse's session/tokenUsage, one a model call (backends.py:2816-2836).
#include "adapters.h"

#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

using namespace nexus::app::drivers;

#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(#expr " at line " + std::to_string(__LINE__)); } while (false)

namespace {

struct Feed {
    HarnessAdapter adapter;
    std::vector<proto::DriverMessage> events;
    explicit Feed(Harness h) : adapter(h) {}
    void line(std::string_view text, std::uint64_t turn) { CHECK(adapter.feed_vendor_line(text, turn, events, 1000).is_ok()); }
    template <class T> std::vector<T> all() const {
        std::vector<T> out;
        for (const auto& e : events) if (const auto* t = std::get_if<T>(&e)) out.push_back(*t);
        return out;
    }
};

void acp_ends(Harness h, const std::string& reason) {
    Feed f(h);
    f.line(R"({"jsonrpc":"2.0","id":1,"result":{"sessionId":"s"}})", 0);
    f.adapter.begin_turn_context(2, "a story", false, false, 1000);
    f.line(R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Once upon"}}}})", 7);
    f.line(R"({"jsonrpc":"2.0","id":2,"result":{"stopReason":")" + reason + R"(","usage":{"inputTokens":10,"outputTokens":3}}})", 7);
    std::string said;
    for (const auto& t : f.all<proto::Text>()) said += t.delta;
    CHECK(said == "Once upon");
    const auto done = f.all<proto::Done>();
    const auto errors = f.all<proto::Error>();
    if (reason == "end_turn" || reason == "cancelled") {
        CHECK(done.size() == 1 && errors.empty());
        CHECK(done[0].turn == 7);
        CHECK(done[0].outcome == (reason == "end_turn" ? proto::Outcome::Ok : proto::Outcome::Stopped));
        return;
    }
    CHECK(done.empty() && errors.size() == 1);
    CHECK(errors[0].turn == 7 && errors[0].code == proto::ErrorCode::Harness);
    CHECK(errors[0].cause.find(reason) != std::string::npos);
    const auto meter = f.all<proto::MeterUpdate>();
    CHECK(meter.size() == 1 && meter[0].usage && meter[0].usage->output == 3);
}

void muse_tokens() {
    Feed f(Harness::Muse);
    f.line(R"({"jsonrpc":"2.0","id":1,"result":{"session":{"id":"s"}}})", 0);
    f.adapter.begin_turn_context(2, "fixture", false, false, 1000);
    f.line(R"({"jsonrpc":"2.0","id":2,"result":{"turnId":"t"}})", 42);
    const std::string head = R"({"method":"session/tokenUsage","params":{"sessionId":"s","turnId":"t",)";
    f.events.clear();
    f.line(head + R"("promptTokens":100,"usage":{"cacheReadTokens":20,"cacheWriteTokens":10,"outputTokens":5},"cumulative":{"cost":{"partial":false,"usd":0.02}}}})", 42);
    auto m = f.all<proto::MeterUpdate>();
    CHECK(m.size() == 1 && m[0].usage);
    CHECK(m[0].usage->input == 70 && m[0].usage->cache_read == 20 && m[0].usage->cache_write == 10 && m[0].usage->output == 5);
    CHECK(m[0].context_used == 105 && m[0].cost_usd == 0.02);
    // The next call adds to the counts; its own total is the context; a partial cost is not said.
    f.line(head + R"("promptTokens":50,"totalTokens":61,"usage":{"cacheReadTokens":60,"outputTokens":1},"cumulative":{"cost":{"partial":true,"usd":9}}}})", 42);
    m = f.all<proto::MeterUpdate>();
    CHECK(m.size() == 2);
    CHECK(m[1].usage->input == 70 && m[1].usage->cache_read == 80 && m[1].usage->cache_write == 10 && m[1].usage->output == 6);
    CHECK(m[1].context_used == 61 && !m[1].cost_usd);
    // Another turn's report, another session's, and one with no counts at all.
    f.line(R"({"method":"session/tokenUsage","params":{"sessionId":"s","turnId":"other","promptTokens":9}})", 42);
    f.line(R"({"method":"session/tokenUsage","params":{"sessionId":"x","turnId":"t","promptTokens":9}})", 42);
    CHECK(f.all<proto::MeterUpdate>().size() == 2);
    f.line(head + R"("usage":7}})", 42);
    m = f.all<proto::MeterUpdate>();
    CHECK(m.size() == 3 && m[2].usage->input == 70 && !m[2].context_used && !m[2].cost_usd);
}

} // namespace

int main() {
    try {
        for (const Harness h : {Harness::Antigravity, Harness::Grok}) {
            for (const char* reason : {"end_turn", "cancelled", "max_tokens", "max_turn_requests", "refusal"}) acp_ends(h, reason);
        }
        muse_tokens();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "turn_accounting: %s\n", e.what());
        return 1;
    }
    std::puts("turn_accounting: ok");
    return 0;
}
