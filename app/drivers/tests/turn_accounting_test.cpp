// What a harness says of a turn's end, as v1.0.80's drivers took it: an ACP prompt (Grok, Antigravity) that
// ended for any reason but end_turn was cut: the turn failed, what was said stands
// (drivers/rpc/nexus_rpc/backends.py:2738-2739). (Muse's session/tokenUsage meter lives on the muse-slots branch.)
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
    std::vector<proto::DriverMessage> events;  // every line's events: feed_vendor_line clears what it is given
    explicit Feed(Harness h) : adapter(h) {}
    void line(std::string_view text, std::uint64_t turn) {
        std::vector<proto::DriverMessage> one;
        const Status fs = adapter.feed_vendor_line(text, turn, one, 1000);
        if (!fs.is_ok()) std::fprintf(stderr, "feed failed: %s for %.*s\n", fs.message().c_str(), (int)text.size(), text.data());
        CHECK(fs.is_ok());
        events.insert(events.end(), one.begin(), one.end());
    }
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
    // Grok's result.usage is deliberately unread (adapters.cpp: Grok with no _meta keeps its live counts, v1
    // finalize_live_tokens, 21701d9f1): its turn summary is _meta.usage, so the meter path is exercised that way.
    const std::string usage = (h == Harness::Grok)
        ? R"(","_meta":{"usage":{"inputTokens":10,"outputTokens":3}}})"
        : R"(","usage":{"inputTokens":10,"outputTokens":3}})";
    f.line(R"({"jsonrpc":"2.0","id":2,"result":{"stopReason":")" + reason + usage + "})", 7);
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

} // namespace

int main() {
    try {
        for (const Harness h : {Harness::Antigravity, Harness::Grok}) {
            for (const char* reason : {"end_turn", "cancelled", "max_tokens", "max_turn_requests", "refusal"}) acp_ends(h, reason);
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "turn_accounting: %s\n", e.what());
        return 1;
    }
    std::puts("turn_accounting: ok");
    return 0;
}
