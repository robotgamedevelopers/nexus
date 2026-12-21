#include "adapters.h"

#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

using namespace nexus::app::drivers;

#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(#expr); } while (false)

static void test_muse_admission_backoff() {
    HarnessAdapter a(Harness::Muse);
    std::vector<proto::DriverMessage> events;
    a.begin_turn_context(1, "x", false, false, 0);
    a.muse_written(HarnessAdapter::MuseCall::Start, 1, a.encode_turn_start(1, 1, "s", "x"));
    std::uint64_t next = 2, now = 100;
    std::string line;
    for (const unsigned delay : {250u, 500u, 1000u, 2000u, 5000u, 5000u}) {
        const auto response = "{\"id\":" + std::to_string(next - 1) +
                              R"(,"error":{"code":-32031,"data":{"kind":"overloaded"}}})";
        CHECK(a.feed_vendor_line(response, 1, events, now).is_ok() && events.empty());
        now += delay;
        CHECK(a.muse_retry(now - 1, next, line).is_ok() && line.empty());
        CHECK(a.muse_retry(now, next, line).is_ok() && !line.empty());
        CHECK(a.feed_vendor_line(response, 1, events, now).is_ok() && events.empty());
        CHECK(a.muse_retry(now + 60000, next, line).is_ok() && line.empty());
    }
    const auto permanent = "{\"id\":" + std::to_string(next - 1) +
                           R"(,"error":{"code":-32031,"data":{"retryable":false}}})";
    CHECK(a.feed_vendor_line(permanent, 1, events, now).is_ok());
    CHECK(a.muse_retry(now + 60000, next, line).is_ok() && line.empty());
}

int main() {
    try {
        test_muse_admission_backoff();
        for (const auto status : {0, 429, 503, 529, 500}) {
            for (const std::string mode : {"failed", "quota", "progress", "unrelated",
                                           "replacement", "completed", "cancelled"}) {
                HarnessAdapter adapter(Harness::Muse);
                std::vector<proto::DriverMessage> events;
                auto feed = [&](std::string_view line, std::uint64_t turn = 42) {
                    CHECK(adapter.feed_vendor_line(line, turn, events, 1000).is_ok());
                };
                feed(R"({"jsonrpc":"2.0","id":1,"result":{"session":{"id":"s"}}})", 0);
                adapter.begin_turn_context(2, "fixture", false, false, 1000);
                feed(R"({"jsonrpc":"2.0","id":2,"result":{"turnId":"t"}})");
                feed(R"({"method":"item/started","params":{"sessionId":"s","item":{"itemId":"i","turnId":"t"}}})");
                if (status) {
                    feed(R"({"method":"turn/retryScheduled","params":{"sessionId":"s","turnId":"t","httpStatus":)"
                         + std::to_string(status) + "}}");
                    CHECK(events.empty());
                }
                if (mode == "progress")
                    feed(R"({"method":"item/delta","params":{"sessionId":"s","itemId":"i","delta":"partial"}})");
                if (mode == "replacement")
                    feed(R"({"method":"turn/retryScheduled","params":{"sessionId":"s","turnId":"t"}})");
                if (mode == "unrelated") {
                    feed(R"({"method":"turn/retryScheduled","params":{"sessionId":"other","turnId":"t","httpStatus":500}})");
                    feed(R"({"method":"session/tokenUsage","params":{"sessionId":"s","turnId":"other"}})");
                }
                if (mode == "unrelated") {
                    feed(R"({"method":"turn/completed","params":{"sessionId":"s","turnId":"foreign","terminal":"completed"}})");
                    CHECK(events.empty());
                }
                const std::string terminal = mode == "completed" || mode == "cancelled" ? mode : "failed";
                const std::string quota = mode == "quota" ?
                    R"({"limitKind":"tierLimit","resetsAtMs":9000123})" : "null";
                const std::string completion = R"({"method":"turn/completed","params":{"sessionId":"s","turnId":"t","terminal":")"
                    + terminal + R"(","error":{"kind":"modelError","quota":)" + quota + "}}}";
                feed(completion);
                CHECK(events.size() == 1);
                const bool throttle = (status == 429 || status == 503 || status == 529) &&
                                      (mode == "failed" || mode == "unrelated");
                if (mode == "quota" || throttle) {
                    const auto* error = std::get_if<proto::Error>(&events.front());
                    CHECK(error && error->turn == 42);
                    CHECK(error->code == (throttle ? proto::ErrorCode::RateLimit : proto::ErrorCode::UsageLimit));
                    CHECK(error->resets_at == (mode == "quota" ? std::optional<std::uint64_t>{9000} : std::nullopt));
                } else {
                    const auto* done = std::get_if<proto::Done>(&events.front());
                    CHECK(done && done->turn == 42);
                    CHECK(done->outcome == (terminal == "completed" ? proto::Outcome::Ok :
                          terminal == "cancelled" ? proto::Outcome::Stopped : proto::Outcome::Error));
                }
                adapter.begin_turn_context(3, "next fixture", false, false, 1001);
                feed(completion, 43);
                CHECK(events.empty());
                feed(R"({"method":"turn/completed","params":{"sessionId":"s","turnId":"next","terminal":"failed","error":{"kind":"modelError"}}})", 43);
                CHECK(events.size() == 1);
                const auto* next = std::get_if<proto::Done>(&events.front());
                CHECK(next && next->turn == 43 && next->outcome == proto::Outcome::Error);
            }
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
    std::puts("35 Muse terminal streams passed");
}
