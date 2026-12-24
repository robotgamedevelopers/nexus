#include "adapters.h"

#include <cstdio>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

using namespace nexus::app::drivers;

#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(#expr); } while (false)

namespace {
struct Turn {
    HarnessAdapter adapter;
    std::vector<proto::DriverMessage> events;

    explicit Turn(Harness harness) : adapter(harness) {
        feed(harness == Harness::Muse
            ? R"({"jsonrpc":"2.0","id":1,"result":{"session":{"id":"s"}}})"
            : R"({"jsonrpc":"2.0","id":1,"result":{"sessionId":"s"}}})", 0);
        adapter.begin_turn_context(2, "fixture", false, false, 1000);
    }

    void feed(std::string_view line, unsigned turn = 42) {
        std::vector<proto::DriverMessage> batch;
        CHECK(adapter.feed_vendor_line(line, turn, batch, 1000).is_ok());
        events.insert(events.end(), batch.begin(), batch.end());
    }
};

// v1.0.80 backends.py:2738 rejects a truncated ACP turn even after text arrived.
void truncation() {
    Turn t(Harness::Antigravity);
    t.feed(R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Once upon"}}}})");
    t.feed(R"({"jsonrpc":"2.0","id":2,"result":{"stopReason":"max_tokens"}})");
    std::string text;
    bool failed = false;
    for (const auto& event : t.events) {
        if (auto* chunk = std::get_if<proto::Text>(&event)) text += chunk->delta;
        if (auto* error = std::get_if<proto::Error>(&event)) failed = error->turn == 42;
        if (auto* done = std::get_if<proto::Done>(&event)) {
            CHECK(done->turn == 42);
            CHECK(done->outcome == proto::Outcome::Error);
            failed = true;
        }
    }
    CHECK(text == "Once upon");
    CHECK(failed);
}

// v1.0.80 backends.py:muse_usage counts cached tokens inside promptTokens.
void usage() {
    Turn t(Harness::Muse);
    t.feed(R"({"jsonrpc":"2.0","id":2,"result":{"turnId":"t"}})");
    t.feed(R"({"jsonrpc":"2.0","method":"session/tokenUsage","params":{"sessionId":"s","turnId":"t","promptTokens":100,"usage":{"cacheReadTokens":20,"cacheWriteTokens":10,"outputTokens":5},"cumulative":{"cost":{"partial":false,"usd":0.02}}}})");
    t.feed(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"s","turnId":"t","terminal":"completed"}})");
    bool completed = false;
    proto::Usage counts;
    std::optional<double> cost;
    for (const auto& event : t.events) {
        if (auto* u = std::get_if<proto::Usage>(&event)) counts = *u;
        if (auto* meter = std::get_if<proto::MeterUpdate>(&event)) {
            if (meter->usage) counts = *meter->usage;
            if (meter->context_used) counts.context_used = meter->context_used;
            if (meter->cost_usd) cost = meter->cost_usd;
        }
        if (auto* done = std::get_if<proto::Done>(&event)) {
            CHECK(done->turn == 42 && done->outcome == proto::Outcome::Ok);
            completed = true;
            if (done->usage) counts = *done->usage;
            if (done->session_cost_usd) cost = done->session_cost_usd;
        }
    }
    CHECK(completed);
    CHECK(counts.input == 70);
    CHECK(counts.cache_read == 20);
    CHECK(counts.cache_write == 10);
    CHECK(counts.output == 5);
    CHECK(counts.context_used == 105);
    CHECK(cost == 0.02);
}
} // namespace

int main(int argc, char** argv) {
    try {
        CHECK(argc == 2);
        const std::string_view name(argv[1]);
        if (name == "truncation") truncation();
        else if (name == "usage") usage();
        else return 2;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
