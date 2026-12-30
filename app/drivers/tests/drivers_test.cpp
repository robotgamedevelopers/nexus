#include <algorithm>
#if !defined(_WIN32)
#include <signal.h>
#endif
#include "sessions.h"
#include "common/structural_scan.h"

#include <array>
#include <atomic>
#include <chrono>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#else
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define NEXUS_DRIVERS_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define NEXUS_DRIVERS_SANITIZER 1
#else
#define NEXUS_DRIVERS_SANITIZER 0
#endif
#else
#define NEXUS_DRIVERS_SANITIZER 0
#endif

namespace {

bool g_count_allocs = false;
std::uint64_t g_alloc_count = 0;

} // namespace

#if !NEXUS_DRIVERS_SANITIZER
#if defined(__GNUC__) && !defined(__clang__)
#define NEXUS_TEST_NOINLINE __attribute__((noinline))
#else
#define NEXUS_TEST_NOINLINE
#endif
NEXUS_TEST_NOINLINE void* operator new(std::size_t sz) {
    if (g_count_allocs) ++g_alloc_count;
    void* p = std::malloc(sz == 0 ? 1 : sz);
    if (!p) throw std::bad_alloc();
    return p;
}
NEXUS_TEST_NOINLINE void operator delete(void* p) noexcept { std::free(p); }
NEXUS_TEST_NOINLINE void operator delete(void* p, std::size_t) noexcept { std::free(p); }
NEXUS_TEST_NOINLINE void* operator new[](std::size_t sz) { return ::operator new(sz); }
NEXUS_TEST_NOINLINE void operator delete[](void* p) noexcept { ::operator delete(p); }
NEXUS_TEST_NOINLINE void operator delete[](void* p, std::size_t) noexcept { ::operator delete(p); }
#undef NEXUS_TEST_NOINLINE
#endif

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;
namespace fs = std::filesystem;

// start_driver fails closed: a non-admin driver with no wall wrapper is refused. Every manager these tests open gets
// the stand-in wall below; the engine sets the real one. test_fail_closed_without_a_wall opens one without it,
// through DriverSessionManager::open itself.
// The Windows fixture uses the native ACP responder as the launcher. POSIX also exercises exec of the child.
Status test_pass_through_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                              std::vector<int>&) {
#if defined(_WIN32)
    argv.insert(argv.begin(), {FAKE_VENDOR_CLI_PATH, "--"});
#else
    argv.insert(argv.begin(), {"/usr/bin/env", "--"});
#endif
    return Status::ok();
}

Status open_test_mgr(st::Store& store, ProcessHost& host, std::string guid, std::string home,
                     std::unique_ptr<DriverSessionManager>& out, DriverFaultToggles faults = {},
                     std::uint64_t now_ms = 0) {
    Status s = DriverSessionManager::open(store, host, std::move(guid), std::move(home), out, faults, now_ms);
    if (s.is_ok() && out) out->set_wall_wrapper(test_pass_through_wall);
    return s;
}

Status open_swap_test_mgr(st::Store& store, ProcessHost& host, std::string guid, std::string home,
                          const std::map<std::string, HandoverProcessState>& live,
                          std::unique_ptr<DriverSessionManager>& out, DriverFaultToggles faults = {},
                          std::uint64_t now_ms = 0, DriverSessionManager::AdminAuthority authority = {}) {
    Status s = DriverSessionManager::open_for_swap(store, host, std::move(guid), std::move(home), live, out, faults,
                                                   now_ms, std::move(authority));
    if (s.is_ok() && out) out->set_wall_wrapper(test_pass_through_wall);
    return s;
}

std::atomic<int> g_checks{0};

void fail_at(const char* expr, int line) {
    std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
    std::abort();
}

#define CHECK(expr)                                        \
    do {                                                   \
        g_checks.fetch_add(1, std::memory_order_relaxed);  \
        if (!(expr)) {                                     \
            fail_at(#expr, __LINE__);                      \
        }                                                  \
    } while (false)

std::uint32_t current_pid() {
#if defined(_WIN32)
    return static_cast<std::uint32_t>(::GetCurrentProcessId());
#else
    return static_cast<std::uint32_t>(::getpid());
#endif
}

// Row 2.3: a Grok, Antigravity or Muse driver boots as Codex does, so no turn opens until its session open answers.
// A test about turns starts the driver and answers that open (request 2, after initialize's 1) with vendor_sid, as
// the vendor would, before its first prompt. Any other harness is left as it is.
void open_vendor_session(DriverSessionManager& mgr, MockProcessHost& host, const std::string& id,
                         const std::string& vendor_sid, std::uint64_t now_ms = 1) {
    const auto h = mgr.session(id)->config.harness;
    if (h != Harness::Grok && h != Harness::Antigravity && h != Harness::Muse) return;
    CHECK(mgr.start_driver(id).is_ok());
    if (h == Harness::Muse) {
        // Its start asks one thing after another (muse_host.cpp), with the request ids 1 to 7: the second
        // is for its models, whose answer it does not wait for (model_catalog.cpp).
        int req = 0;
        for (const std::string& body : std::vector<std::string>{
                 "{}", R"({"state":"accountLogin","credentialRequired":true})", R"({"subscriptionActive":true})",
                 R"({"session":{"sessionId":")" + vendor_sid +
                     R"(","approvalMode":{"mode":"promptUnmatched"}},"viewCursor":"v:1"})",
                 "{}", R"({"subagents":[]})"}) {
            if (++req == 2) ++req;
            host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + std::to_string(req) + R"(,"result":)" + body + "}");
            CHECK(mgr.poll_session(id, 0, now_ms).is_ok());
        }
        CHECK(mgr.session(id)->vendor_session_id == vendor_sid);
        return;
    }
    host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":2,"result":{"sessionId":")" + vendor_sid + R"("}})");
    CHECK(mgr.poll_session(id, 0, now_ms).is_ok());
    CHECK(mgr.session(id)->vendor_session_id == vendor_sid);
}

// The same over a real process whose script answers the open itself: start it and read until the id has come
// (bounded: 2000 polls 1 ms apart).
void wait_posix_session_open(DriverSessionManager& mgr, const std::string& id) {
    CHECK(mgr.start_driver(id).is_ok());
    for (int i = 0; i < 2000 && mgr.session(id)->vendor_session_id.empty(); ++i) {
        CHECK(mgr.poll_session(id, 0, static_cast<std::uint64_t>(1 + i)).is_ok());
        if (mgr.session(id)->vendor_session_id.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(!mgr.session(id)->vendor_session_id.empty());
}

struct TempDir {
    fs::path path;
    explicit TempDir(const std::string& tag) {
        const fs::path base = fs::temp_directory_path();
        for (int attempt = 0; attempt < 64; ++attempt) {
            const fs::path p = base / ("nexus-a8-" + tag + "-" + std::to_string(current_pid()) + "-" +
                                       std::to_string(attempt));
            std::error_code ec;
            if (fs::create_directory(p, ec)) {
                path = p;
                return;
            }
        }
        std::abort();
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

std::string read_text_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void write_text_file(const fs::path& p, std::string_view text) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

bool claude_final_case(const char* name, bool stream, bool second_message) {
    HarnessAdapter adapter(Harness::Claude);
    std::vector<proto::DriverMessage> events;
    std::string trace;
    auto feed = [&](std::string_view line) {
        if (!adapter.feed_vendor_line(line, 42, events, 1000).is_ok()) return false;
        for (const auto& event : events) {
            if (auto* text = std::get_if<proto::Text>(&event)) {
                if (text->turn != 42) return false;
                trace += text->delta;
            } else if (auto* end = std::get_if<proto::TextEnd>(&event)) {
                if (end->turn != 42) return false;
                trace += '|';
            } else if (auto* done = std::get_if<proto::Done>(&event)) {
                if (done->turn != 42 || done->outcome != proto::Outcome::Ok) return false;
                trace += '#';
            }
        }
        return true;
    };
    if (stream) {
        if (!feed(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"m1"}}})") ||
            !feed(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"hello"}}})") ||
            !feed(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})") ||
            !feed(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})")) return false;
    }
    if (!feed(R"({"type":"assistant","parent_tool_use_id":null,"message":{"id":"m1","content":[{"type":"text","text":"hello"}]}})")) return false;
    if (second_message && !feed(R"({"type":"assistant","parent_tool_use_id":null,"message":{"id":"m2","content":[{"type":"text","text":"hello"}]}})")) return false;
    if (!feed(R"({"type":"result","subtype":"success","is_error":false,"result":"hello"})")) return false;
    const std::string expected = second_message ? "hello|hello|#" : "hello|#";
    std::printf("%s expected=%s actual=%s\n", name, expected.c_str(), trace.c_str());
    return trace == expected;
}

void test_claude_streamed() { CHECK(claude_final_case("streamed", true, false)); }
void test_claude_unstreamed() { CHECK(claude_final_case("unstreamed", false, false)); }
void test_claude_distinct_ids() { CHECK(claude_final_case("distinct", true, true)); }

void test_claude_fallback_identity() {
    HarnessAdapter adapter(Harness::Claude);
    std::vector<proto::DriverMessage> events;
    std::string trace;
    const auto feed = [&](std::string_view line, std::uint64_t turn = 42) {
        CHECK(adapter.feed_vendor_line(line, turn, events).is_ok());
        for (const auto& event : events) {
            if (const auto* text = std::get_if<proto::Text>(&event)) {
                CHECK(text->turn == turn);
                trace += text->delta;
            } else if (const auto* end = std::get_if<proto::TextEnd>(&event)) {
                CHECK(end->turn == turn);
                trace += '|';
            }
        }
    };
    const auto start = R"({"type":"stream_event","event":{"type":"message_start","message":{"id":"m1"}}})";
    const auto delta = R"({"type":"stream_event","event":{"type":"content_block_delta","delta":{"type":"text_delta","text":"streamed"}}})";
    const auto stop = R"({"type":"stream_event","event":{"type":"message_stop"}})";
    const auto complete = R"({"type":"assistant","message":{"id":"m1","content":[{"type":"text","text":"complete"}]}})";

    feed(start);
    feed(delta);
    feed(complete);
    CHECK(trace == "streamed");

    // A distinct assistant packet can arrive before the earlier stream's stop.
    const auto fallback = R"({"type":"assistant","message":{"id":"m2","content":[{"type":"text","text":"first"},{"type":"text","text":"second"}]}})";
    feed(fallback);
    feed(stop);
    feed(fallback);
    CHECK(trace == "streamed|first|second|");

    // A packet without an ID cannot borrow an unrelated streamed ID.
    feed(R"({"type":"assistant","message":{"content":[{"type":"text","text":"unidentified"}]}})");
    CHECK(trace == "streamed|first|second|unidentified|");

    // A start without any text deltas still permits fallback. Reusing an ID
    // in a new turn also must not inherit the preceding turn's dedup state.
    feed(start, 43);
    feed(stop, 43);
    feed(complete, 43);
    CHECK(trace == "streamed|first|second|unidentified|complete|");
}

void test_claude_boundaries() {
// v1 drivers/claude/test/unit/driver.test.ts:1031: Claude can split a word across blocks.
    {
        HarnessAdapter stream(Harness::Claude);
        std::vector<proto::DriverMessage> events;
        const auto feed = [&](std::string_view line) {
            CHECK(stream.feed_vendor_line(line, 7, events).is_ok());
        };
        const auto check_delta = [&](std::string_view expected) {
            CHECK(events.size() == 1);
            const auto* text = std::get_if<proto::Text>(&events.front());
            CHECK(text && text->turn == 7 && text->delta == expected);
        };
        feed(R"({"type":"stream_event","event":{"type":"message_start","message":{"id":"m1"}}})");
        CHECK(events.empty());
        feed(R"({"type":"stream_event","event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"sc"}}})");
        check_delta("sc");
        feed(R"({"type":"stream_event","event":{"type":"content_block_stop","index":0}})");
        CHECK(events.empty());
        feed(R"({"type":"stream_event","event":{"type":"content_block_delta","index":1,"delta":{"type":"text_delta","text":"oring"}}})");
        check_delta("oring");
        feed(R"({"type":"stream_event","event":{"type":"message_stop"}})");
        CHECK(events.size() == 1 && std::holds_alternative<proto::TextEnd>(events.front()));
        CHECK(std::get<proto::TextEnd>(events.front()).turn == 7);
        feed(R"({"type":"result","is_error":false,"result":"scoring"})");
        CHECK(events.size() == 1 && std::holds_alternative<proto::Done>(events.front()));
        CHECK(std::get<proto::Done>(events.front()).turn == 7);
    }

}

void test_codex_will_retry() {
    HarnessAdapter adapter(Harness::Codex);
    std::vector<proto::DriverMessage> events;
    auto feed = [&](std::string_view line) {
        CHECK(adapter.feed_vendor_line(line, 17, events, 1234).is_ok());
    };
    feed(R"({"method":"turn/started","params":{"threadId":"thread-A","turn":{"id":"turn-A"}}})");
    feed(R"({"method":"error","params":{"threadId":"thread-A","turnId":"turn-A","willRetry":true,"error":{"codexErrorInfo":"usageLimitExceeded"}}})");
    for (const auto& ev : events) {
        CHECK(!std::holds_alternative<proto::Error>(ev));
        CHECK(!std::holds_alternative<proto::Done>(ev));
    }
    feed(R"({"method":"item/agentMessage/delta","params":{"threadId":"thread-A","turnId":"turn-A","delta":"recovered"}})");
    CHECK(events.size() == 1);
    const auto* text = events.empty() ? nullptr : std::get_if<proto::Text>(&events.front());
    CHECK(text && text->turn == 17 && text->delta == "recovered");
    feed(R"({"method":"turn/completed","params":{"threadId":"thread-A","turn":{"id":"turn-A","status":"completed"}}})");
    CHECK(events.size() == 2);
    const auto* end = events.empty() ? nullptr : std::get_if<proto::TextEnd>(&events.front());
    const auto* done = events.empty() ? nullptr : std::get_if<proto::Done>(&events.back());
    CHECK(end && end->turn == 17);
    CHECK(done && done->turn == 17 && done->outcome == proto::Outcome::Ok);
}

void test_codex_no_retry_quota_fallback() {
    HarnessAdapter adapter(Harness::Codex);
    std::vector<proto::DriverMessage> events;
    auto feed = [&](std::string_view line) {
        CHECK(adapter.feed_vendor_line(line, 18, events, 1234).is_ok());
    };
    feed(R"({"method":"turn/started","params":{"threadId":"thread-A","turn":{"id":"turn-B"}}})");
    feed(R"({"method":"error","params":{"threadId":"thread-A","turnId":"turn-B","willRetry":false,"error":{"codexErrorInfo":"usageLimitExceeded"}}})");
    for (const auto& ev : events) CHECK(!std::holds_alternative<proto::Done>(ev));
    feed(R"({"method":"turn/completed","params":{"threadId":"thread-A","turn":{"id":"turn-B","status":"failed"}}})");
    // The manager treats an Error as terminal and may drain queued prompts immediately.
    CHECK(events.size() == 1);
    const auto* err = std::get_if<proto::Error>(&events.front());
    CHECK(err && err->turn == 18 && err->code == proto::ErrorCode::UsageLimit);
}

void test_codex_interrupted_text_boundary() {
    using namespace nexus::app::drivers;
    HarnessAdapter adapter(Harness::Codex);
    std::vector<proto::DriverMessage> events;
    CHECK(adapter.feed_vendor_line(
        R"({"method":"turn/started","params":{"threadId":"thr-a","turn":{"id":"vendor-17"}}})", 7, events).is_ok());
    CHECK(adapter.turn_active());
    CHECK(adapter.feed_vendor_line(
        R"({"method":"item/agentMessage/delta","params":{"threadId":"thr-a","turnId":"vendor-17","delta":"partial"}})",
        7, events).is_ok());
    CHECK(events.size() == 1);
    CHECK(std::get<proto::Text>(events.at(0)).turn == 7);
    CHECK(std::get<proto::Text>(events.at(0)).delta == "partial");
    CHECK(adapter.feed_vendor_line(
        R"({"method":"turn/completed","params":{"threadId":"thr-a","turn":{"id":"vendor-17","status":"interrupted"}}})",
        7, events).is_ok());
    CHECK(events.size() == 2);
    CHECK(std::get<proto::TextEnd>(events.at(0)).turn == 7);
    CHECK(std::get<proto::Done>(events.at(1)).turn == 7);
    CHECK(std::get<proto::Done>(events.at(1)).outcome == proto::Outcome::Stopped);
    CHECK(!adapter.turn_active());
    CHECK(adapter.feed_vendor_line(
        R"({"method":"turn/started","params":{"threadId":"thr-a","turn":{"id":"vendor-18"}}})", 8, events).is_ok());
    CHECK(adapter.feed_vendor_line(
        R"({"method":"turn/completed","params":{"threadId":"thr-a","turn":{"id":"vendor-18","status":"completed"}}})",
        8, events).is_ok());
    CHECK(events.size() == 1);
    CHECK(std::get<proto::Done>(events.at(0)).turn == 8);
    CHECK(std::get<proto::Done>(events.at(0)).outcome == proto::Outcome::Ok);
}

void test_codex_stop_targets_vendor_turn() {
    using namespace nexus::app::drivers;
    HarnessAdapter adapter(Harness::Codex);
    std::vector<proto::DriverMessage> events;
    CHECK(adapter.feed_vendor_line(
        R"({"method":"turn/started","params":{"threadId":"thr-a","turn":{"id":"vendor-17"}}})", 7, events).is_ok());
    JsonValue stop;
    CHECK(parse_json(adapter.encode_stop(93, 7, "thr-a"), stop).is_ok());
    CHECK(stop.get_str("method").value_or("") == "turn/interrupt");
    const auto* params = stop.get("params");
    CHECK(params != nullptr);
    CHECK(params->get_str("threadId").value_or("") == "thr-a");
    CHECK(params->get_str("turnId").value_or("") == "vendor-17");
}

void test_codex_late_completion_preserves_new_turn() {
    HarnessAdapter adapter(Harness::Codex);
    std::vector<proto::DriverMessage> events;
    auto feed = [&](std::uint64_t turn, std::string_view wire) {
        CHECK(adapter.feed_vendor_line(wire, turn, events).is_ok());
    };
    constexpr auto old_done = R"({"method":"turn/completed","params":{"threadId":"th","turn":{"id":"a","status":"completed"}}})";
    feed(41, R"({"method":"turn/started","params":{"threadId":"th","turn":{"id":"a"}}})");
    feed(41, old_done);
    CHECK(events.size() == 1 && std::holds_alternative<proto::Done>(events[0]) &&
          std::get<proto::Done>(events[0]).turn == 41);
    feed(42, R"({"method":"turn/started","params":{"threadId":"th","turn":{"id":"b"}}})");
    feed(42, R"({"method":"item/agentMessage/delta","params":{"threadId":"th","turnId":"b","itemId":"msg","delta":"hello"}})");
    CHECK(events.size() == 1 && std::holds_alternative<proto::Text>(events[0]) &&
          std::get<proto::Text>(events[0]).turn == 42);
    // Duplicate completion from A arrives while B is streaming. Only B can seal its text.
    feed(42, old_done);
    CHECK(events.empty());
    feed(42, R"({"method":"turn/completed","params":{"threadId":"th","turn":{"id":"b","status":"completed"}}})");
    CHECK(events.size() == 2 && std::holds_alternative<proto::TextEnd>(events[0]) &&
          std::get<proto::TextEnd>(events[0]).turn == 42 && std::holds_alternative<proto::Done>(events[1]) &&
          std::get<proto::Done>(events[1]).turn == 42 && std::get<proto::Done>(events[1]).outcome == proto::Outcome::Ok);
}

void test_codex_text_completion_once() {
    // Full message can occur in item/completed, turn/completed, or both.
    // Two equal deltas are legitimate fragments, not a retransmission.
    for (const unsigned mask : {7u, 3u, 5u, 1u, 2u, 4u, 6u, 8u}) {
        HarnessAdapter adapter(Harness::Codex);
        std::string text;
        unsigned ends = 0, done = 0;
        const auto feed = [&](std::string_view line) {
            std::vector<proto::DriverMessage> events;
            CHECK(adapter.feed_vendor_line(line, 17, events).is_ok());
            for (const auto& event : events) {
                if (const auto* part = std::get_if<proto::Text>(&event)) {
                    CHECK(part->turn == 17 && ends == 0 && done == 0);
                    text += part->delta;
                } else if (const auto* end = std::get_if<proto::TextEnd>(&event)) {
                    CHECK(end->turn == 17 && done == 0);
                    ++ends;
                } else if (const auto* finish = std::get_if<proto::Done>(&event)) {
                    CHECK(finish->turn == 17 && finish->outcome == proto::Outcome::Ok && ends == 1);
                    ++done;
                }
            }
        };
        feed(R"({"method":"turn/started","params":{"turn":{"id":"t"}}})");
        if (mask & 1u) {
            for (int i = 0; i != 2; ++i)
                feed(R"({"method":"item/agentMessage/delta","params":{"turnId":"t","itemId":"m","delta":"ha"}})");
        }
        if (mask & 2u)
            feed(R"({"method":"item/completed","params":{"turnId":"t","item":{"id":"m","type":"agentMessage","text":"haha"}}})");
        if (mask & 8u)
            feed(R"({"method":"item/completed","params":{"threadId":"session","turnId":"t","item":{"type":"agentMessage","text":"Reply ✅"}}})");
        if (mask & 4u)
            feed(R"({"method":"turn/completed","params":{"turn":{"id":"t","status":"completed","items":[{"id":"m","type":"agentMessage","text":"haha"}]}}})");
        else
            feed(R"({"method":"turn/completed","params":{"turn":{"id":"t","status":"completed"}}})");
        CHECK(text == (mask == 8u ? "Reply ✅" : "haha") && ends == 1 && done == 1);
    }
}

void test_codex_token_usage_meter() {
    HarnessAdapter adapter(Harness::Codex);
    std::vector<proto::DriverMessage> events;
    CHECK(adapter.feed_vendor_line(
        R"({"method":"turn/started","params":{"threadId":"root","turn":{"id":"t"}}})",
        7, events).is_ok());
    events.clear();
    // Last call determines context occupancy. Thread totals determine cumulative billing.
    CHECK(adapter.feed_vendor_line(
        R"({"method":"thread/tokenUsage/updated","params":{"threadId":"root","turnId":"t","tokenUsage":{)"
        R"("last":{"inputTokens":20,"cachedInputTokens":4,"outputTokens":7,"totalTokens":27},)"
        R"("total":{"inputTokens":100,"cachedInputTokens":30,"cacheWriteInputTokens":5,"outputTokens":19,"totalTokens":119},)"
        R"("modelContextWindow":200000}}})", 7, events).is_ok());
    unsigned updates = 0;
    for (const auto& event : events) {
        const auto* m = std::get_if<proto::MeterUpdate>(&event);
        if (!m) continue;
        ++updates;
        CHECK(m->context_used == 27);
        CHECK(m->context_window == 200000);
        CHECK(!m->cost_usd.has_value());
        CHECK(m->usage.has_value());
        if (m->usage) {
            CHECK(m->usage->input == 65);
            CHECK(m->usage->output == 19);
            CHECK(m->usage->cache_read == 30);
            CHECK(m->usage->cache_write == 5);
        }
    }
    CHECK(updates == 1);
    events.clear();
    // A compacted context may shrink even as the thread total increases.
    CHECK(adapter.feed_vendor_line(
        R"({"method":"thread/tokenUsage/updated","params":{"threadId":"root","turnId":"t","tokenUsage":{)"
        R"("last":{"inputTokens":8,"outputTokens":3,"totalTokens":11},)"
        R"("total":{"inputTokens":108,"outputTokens":22,"totalTokens":130},"modelContextWindow":200000}}})",
        7, events).is_ok());
    updates = 0;
    for (const auto& event : events) {
        if (const auto* m = std::get_if<proto::MeterUpdate>(&event)) {
            ++updates;
            CHECK(m->context_used == 11);
            CHECK(m->context_window == 200000);
        }
    }
    CHECK(updates == 1);
}

void test_claude_turn_zero() {
    for (const auto harness : {Harness::Claude}) {
        HarnessAdapter adapter(harness);
        const bool claude = harness == Harness::Claude;
        const auto delta = claude
            ? R"({"type":"stream_event","event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"sample"}}})"
            : R"({"method":"item/agentMessage/delta","params":{"threadId":"fixture","turnId":"t1","delta":"sample"}})";
        const auto done = claude
            ? R"({"type":"result","subtype":"success","is_error":false})"
            : R"({"method":"turn/completed","params":{"threadId":"fixture","turn":{"id":"t1","status":"completed"}}})";
        std::vector<proto::DriverMessage> events;
        auto trace = [&](std::uint64_t turn) {
            std::string seen;
            for (const char* line : {delta, done}) {
                CHECK(adapter.feed_vendor_line(line, turn, events, 1000).is_ok());
                for (const auto& event : events) {
                    if (const auto* text = std::get_if<proto::Text>(&event)) {
                        CHECK(text->turn == turn);
                        seen += text->delta;
                    } else if (const auto* end = std::get_if<proto::TextEnd>(&event)) {
                        CHECK(end->turn == turn);
                        seen += '|';
                    }
                }
            }
            return seen;
        };
        // Exercise a late delta after a real completion, then prove the next turn still works.
        CHECK(trace(1) == "sample|");
        const auto idle = trace(0);
        std::printf("  %s turn 0 text and boundaries: [%s]\n", claude ? "Claude" : "Codex", idle.c_str());
        CHECK(idle.empty());
        CHECK(trace(2) == "sample|");
    }
}

void test_codex_turn_zero() {
    for (const auto harness : {Harness::Codex}) {
        HarnessAdapter adapter(harness);
        const bool claude = harness == Harness::Claude;
        const auto delta = claude
            ? R"({"type":"stream_event","event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"sample"}}})"
            : R"({"method":"item/agentMessage/delta","params":{"threadId":"fixture","turnId":"t1","delta":"sample"}})";
        const auto done = claude
            ? R"({"type":"result","subtype":"success","is_error":false})"
            : R"({"method":"turn/completed","params":{"threadId":"fixture","turn":{"id":"t1","status":"completed"}}})";
        std::vector<proto::DriverMessage> events;
        auto trace = [&](std::uint64_t turn) {
            std::string seen;
            for (const char* line : {delta, done}) {
                CHECK(adapter.feed_vendor_line(line, turn, events, 1000).is_ok());
                for (const auto& event : events) {
                    if (const auto* text = std::get_if<proto::Text>(&event)) {
                        CHECK(text->turn == turn);
                        seen += text->delta;
                    } else if (const auto* end = std::get_if<proto::TextEnd>(&event)) {
                        CHECK(end->turn == turn);
                        seen += '|';
                    }
                }
            }
            return seen;
        };
        // Exercise a late delta after a real completion, then prove the next turn still works.
        CHECK(trace(1) == "sample|");
        const auto idle = trace(0);
        std::printf("  %s turn 0 text and boundaries: [%s]\n", claude ? "Claude" : "Codex", idle.c_str());
        CHECK(idle.empty());
        CHECK(trace(2) == "sample|");
    }
}



void test_grok_native_children_outlive_parent_reply() {
    HarnessAdapter grok(Harness::Grok);
    std::vector<proto::DriverMessage> events;
    CHECK(grok.feed_vendor_line(R"({"id":1,"result":{"sessionId":"root"}})", 0, events).is_ok());
    auto notify = [&](unsigned i, bool spawn, const std::string& parent) {
        const std::string line = R"({"method":"_x.ai/session_notification","params":{"sessionId":")" +
            parent + R"(","update":{"sessionUpdate":")" + (spawn ? "subagent_spawned" : "subagent_finished") +
            R"(","subagent_id":"worker-)" + std::to_string(i) + R"(","description":"Shard","model":"grok-fake","will_wake":true}}})";
        CHECK(grok.feed_vendor_line(line, spawn ? 1 : 0, events).is_ok());
    };
    notify(0, true, "elsewhere");
    CHECK(grok.active_child_count() == 0);
    for (unsigned i = 0; i < 64; ++i) notify(i, true, "root");
    CHECK(grok.active_child_count() == 64);
    CHECK(!events.empty() && std::holds_alternative<proto::ChildAgents>(events.front()));
    const auto& roster = std::get<proto::ChildAgents>(events.front());
    CHECK(roster.count == 64 && roster.labels.size() == 64 && roster.labels.front() == "Shard");
    CHECK(roster.models.size() == 64 && roster.models.back() == "grok-fake");
    CHECK(grok.feed_vendor_line(R"({"id":2,"result":{"stopReason":"end_turn"}})", 1, events).is_ok());
    CHECK(!events.empty() && std::holds_alternative<proto::Done>(events.back()));
    CHECK(grok.active_child_count() == 64);
    for (unsigned i = 0; i < 64; ++i) {
        notify(i, false, "root");
        CHECK(grok.active_child_count() == 63u - i);
        for (const auto& event : events) CHECK(!std::holds_alternative<proto::Wake>(event));
    }
    notify(63, false, "root");
    CHECK(events.empty());

    // A running grandchild still belongs to the family after its immediate parent finishes.
    notify(64, true, "root");
    notify(65, true, "worker-64");
    CHECK(grok.active_child_count() == 2);
    notify(64, false, "root");
    CHECK(grok.active_child_count() == 1);
    notify(65, false, "elsewhere");
    CHECK(events.empty() && grok.active_child_count() == 1);
    notify(65, false, "worker-64");
    CHECK(grok.active_child_count() == 0);
    CHECK(events.size() == 2 && std::holds_alternative<proto::ChildAgents>(events[0]) &&
          std::get<proto::ChildAgents>(events[0]).count == 0 &&
          std::holds_alternative<proto::Busy>(events[1]) && !std::get<proto::Busy>(events[1]).busy);
    notify(65, false, "worker-64");
    CHECK(events.empty());
}

void test_grok_idle_adapter_suppresses_reply_and_keeps_tool_notices() {
    HarnessAdapter adapter(Harness::Grok);
    const char* chunk = R"({"method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"agent_message_chunk","content":{"text":"late text"}}}})";
    const char* tool = R"({"method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"tool_call","toolCallId":"bg","kind":"mcp","title":"nexus_status"}}})";
    const char* end = R"({"method":"_x.ai/session_notification","params":{"sessionId":"root","sessionUpdate":"response_completed"}})";
    std::vector<proto::DriverMessage> events;
    CHECK(adapter.feed_vendor_line(chunk, 0, events).is_ok());
    CHECK(events.empty());
    CHECK(adapter.feed_vendor_line(tool, 0, events).is_ok());
    CHECK(events.size() == 1 && std::holds_alternative<proto::Tool>(events.front()));
    CHECK(std::get<proto::Tool>(events.front()).name == "nexus_status");
    CHECK(!adapter.has_active_mcp_call());
    CHECK(adapter.feed_vendor_line(end, 0, events).is_ok());
    CHECK(events.empty());

    CHECK(adapter.feed_vendor_line(chunk, 1, events).is_ok());
    CHECK(events.size() == 1 && std::holds_alternative<proto::Text>(events.front()));
    // A boundary arriving after the host drops an open turn cannot carry turn zero.
    CHECK(adapter.feed_vendor_line(end, 0, events).is_ok());
    CHECK(events.empty());
    CHECK(adapter.feed_vendor_line(chunk, 2, events).is_ok());
    CHECK(events.size() == 1 && std::holds_alternative<proto::Text>(events.front()));
    CHECK(adapter.feed_vendor_line(end, 2, events).is_ok());
    CHECK(events.size() == 1 && std::holds_alternative<proto::TextEnd>(events.front()));
}

void test_session_manager_ignores_unowned_text_and_preserves_background_activity() {
    for (const auto harness : {Harness::Grok, Harness::Antigravity, Harness::Mock}) {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "idle-text", st::OpenOptions{}, store).is_ok());
        MockProcessHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "idle-text", "/srv", mgr).is_ok());

        SessionConfig cfg;
        cfg.session_id = "idle";
        cfg.ai_name = "test-ai";
        cfg.harness = harness;
        cfg.binary = "/bin/fixture";
        // A real directory: a Grok or Antigravity start writes its profiles or room there (row 1.16, rooms.h).
        TempDir fixture_home("idle-text-home");
        cfg.account_home = (fixture_home.path / "account").string();
        cfg.include_project_tools = false;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        open_vendor_session(*mgr, host, "idle", "root");

        const char* chunk = R"({"method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"agent_message_chunk","content":{"text":"reply"}}}})";
        const char* done = R"({"jsonrpc":"2.0","id":3,"result":{"stopReason":"end_turn"}})";
        auto output = [&](const std::string& line) {
            host.enqueue_stdout_all(line);
            CHECK(mgr->poll_session("idle", 0, 1000).is_ok());
        };

        std::uint64_t first = 0;
        CHECK(mgr->submit_prompt("idle", "first", &first, false).is_ok());
        CHECK(first != 0);
        output(harness == Harness::Mock ? proto::encode_driver_message(proto::Text{first, "reply"}) : chunk);
        proto::Done mock_done;
        mock_done.turn = first;
        mock_done.outcome = proto::Outcome::Ok;
        output(harness == Harness::Mock ? proto::encode_driver_message(mock_done) : done);

        const auto* snap = mgr->session("idle");
        CHECK(snap->open_turn == 0);
        const auto transcript_size = snap->transcript.size();
        CHECK(transcript_size > 0 && snap->transcript.back().text == "reply");

        if (harness == Harness::Mock) {
            // A syntactically valid old turn can still arrive over a driver pipe.
            output(proto::encode_driver_message(proto::Text{first, "stale"}));
            output(proto::encode_driver_message(proto::TextEnd{first}));
        } else {
            output(chunk);
            output(R"({"method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"tool_call","toolCallId":"bg","kind":"subagent","title":"background worker"}}})");
            output(R"({"method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"tool_call","toolCallId":"mcp-1","kind":"mcp","title":"nexus_status"}}})");
            CHECK(snap->child_count == 1);
        }
        CHECK(snap->open_turn == 0);
        CHECK(snap->growing_text.empty());
        CHECK(snap->transcript.size() == transcript_size);
        CHECK(!snap->mcp_wait_active);

        CHECK(mgr->append_mid_turn_notice("idle", "Background tool finished.").is_ok());
        CHECK(snap->transcript.size() == transcript_size + 1);
        const auto& notice = snap->transcript.back();
        CHECK(notice.kind == SessionSnapshot::TranscriptItem::Kind::Notice);
        CHECK(notice.turn == 0 && notice.text == "Background tool finished.");

        std::uint64_t second = 0;
        CHECK(mgr->submit_prompt("idle", "second", &second, false).is_ok());
        CHECK(second > first);
        if (harness == Harness::Mock) {
            output(proto::encode_driver_message(proto::Text{second, "next "}));
            output(proto::encode_driver_message(proto::Text{first, "stale"}));
            output(proto::encode_driver_message(proto::TextEnd{first}));
            CHECK(snap->transcript.back().kind == SessionSnapshot::TranscriptItem::Kind::UserPrompt);
            output(proto::encode_driver_message(proto::Text{second, "reply"}));
            mock_done.turn = second;
            output(proto::encode_driver_message(mock_done));
        } else {
            output(chunk);
            output(R"({"jsonrpc":"2.0","id":4,"result":{"stopReason":"end_turn"}})");
        }
        CHECK(snap->open_turn == 0);
        CHECK(snap->transcript.back().turn == second);
        CHECK(snap->transcript.back().text == (harness == Harness::Mock ? "next reply" : "reply"));
    }
}

void test_codex_idless_and_partial() {
    HarnessAdapter adapter(Harness::Codex);
    std::vector<proto::DriverMessage> events;
    std::string text;
    unsigned ends = 0;
    const auto feed = [&](std::string_view line) {
        CHECK(adapter.feed_vendor_line(line, 42, events).is_ok());
        for (const auto& ev : events) {
            if (auto* t = std::get_if<proto::Text>(&ev)) text += t->delta;
            if (std::holds_alternative<proto::TextEnd>(ev)) ++ends;
        }
    };
    feed(R"({"method":"turn/started","params":{"turn":{"id":"t"}}})");
    feed(R"({"method":"item/completed","params":{"turnId":"t","item":{"type":"agentMessage","text":"Reply ✅"}}})");
    CHECK(text == "Reply ✅" && ends == 1);
    feed(R"({"method":"item/agentMessage/delta","params":{"turnId":"t","itemId":"m","delta":"part"}})");
    feed(R"({"method":"item/completed","params":{"turnId":"t","item":{"id":"m","type":"agentMessage","text":"partial"}}})");
    CHECK(text == "Reply ✅partial" && ends == 2);
    feed(R"({"method":"turn/completed","params":{"turn":{"id":"t","status":"completed","items":[{"id":"m","type":"agentMessage","text":"partial"}]}}})");
    CHECK(text == "Reply ✅partial" && ends == 2);
    CHECK(events.size() == 1 && std::holds_alternative<proto::Done>(events.front()));
}

void test_json_parser_and_protocol() {
    JsonValue doc;
    CHECK(parse_json("{\"a\":1,\"b\":[true,null,\"hi\\n\\u0041\"]}", doc).is_ok());
    CHECK(doc.get_i64("a") == 1);
    const auto* arr = doc.get("b")->as_array();
    CHECK(arr && arr->size() == 3);
    CHECK((*arr)[2].as_string() && *(*arr)[2].as_string() == "hi\nA");

    // Duplicate keys and bare surrogates must be refused.
    CHECK(!parse_json("{\"k\":1,\"k\":2}", doc).is_ok());
    CHECK(!parse_json("{\"s\":\"\\uD800\"}", doc).is_ok());
    CHECK(!parse_json("{\"x\":1} trailing", doc).is_ok());

    // Roundtrip all ServerMessage & DriverMessage variants.
    const std::string send_line = proto::encode_server_message(proto::Send{7, "hello", true, false});
    proto::ServerMessage sm;
    CHECK(proto::decode_server_message(send_line, sm).is_ok());
    CHECK(std::get<proto::Send>(sm).turn == 7);
    CHECK(std::get<proto::Send>(sm).wake);

    proto::DriverMessage dm;
    const std::string ca_line = proto::encode_driver_message(
        proto::ChildAgents{2, {"child\nline1", std::string(600, 'x')}, false, {}, {}});
    CHECK(proto::decode_driver_message(ca_line, dm).is_ok());
    const auto& ca = std::get<proto::ChildAgents>(dm);
    CHECK(ca.count == 2);
    CHECK(ca.labels.size() == 2);
    CHECK(ca.labels[0] == "child line1");
    CHECK(ca.labels[1].size() == proto::kMaxChildLabel);
    CHECK(proto::kMaxChildLabels == 1024);
    CHECK(proto::kMaxChildModel == 128);

    // 1100 labels cap cleanly at 1024 while count remains 1100; 1024 x 120-byte labels/models/efforts fit kMaxLineBytes.
    {
        proto::ChildAgents many;
        many.count = 1100;
        many.labels.assign(1100, "w");
        many.models.assign(1100, "gemini-4-hydrogen");
        many.efforts.assign(1100, "high");
        const std::string enc_many = proto::encode_driver_message(many);
        proto::DriverMessage dec_many_dm;
        CHECK(proto::decode_driver_message(enc_many, dec_many_dm).is_ok());
        const auto& dec_many = std::get<proto::ChildAgents>(dec_many_dm);
        CHECK(dec_many.count == 1100);
        CHECK(dec_many.labels.size() == 1024);
        CHECK(dec_many.models.size() == 1024);
        CHECK(dec_many.efforts.size() == 1024);

        proto::ChildAgents full;
        full.count = 1024;
        full.labels.assign(1024, std::string(120, 'w'));
        full.models.assign(1024, "gemini-4-hydrogen");
        full.efforts.assign(1024, "high");
        const std::string enc_full = proto::encode_driver_message(full);
        CHECK(enc_full.size() <= proto::kMaxLineBytes);
        proto::DriverMessage dec_full_dm;
        CHECK(proto::decode_driver_message(enc_full, dec_full_dm).is_ok());
        const auto& dec_full = std::get<proto::ChildAgents>(dec_full_dm);
        CHECK(dec_full.count == 1024 && dec_full.labels == full.labels &&
              dec_full.models == full.models && dec_full.efforts == full.efforts);

        // Bad model/effort with control char or > kMaxChildModel reads leniently as "".
        proto::DriverMessage dec_bad;
        CHECK(proto::decode_driver_message(
            R"({"kind":"child-agents","count":2,"models":["gpt-5.5","bad\nmodel"],"efforts":["high","aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"]})",
            dec_bad).is_ok());
        const auto& cb = std::get<proto::ChildAgents>(dec_bad);
        CHECK(cb.models.size() == 2 && cb.models[0] == "gpt-5.5" && cb.models[1].empty());
        CHECK(cb.efforts.size() == 2 && cb.efforts[0] == "high" && cb.efforts[1].empty());
    }

    proto::LineReader lr(32);
    std::vector<std::string> lines;
    CHECK(lr.feed("{\"kind\":", lines).is_ok() && lines.empty());
    CHECK(lr.feed("\"ready\"}\r\n{\"a\":1}\n", lines).is_ok() && lines.size() == 2);
    // A line past the limit is recorded, not returned as a reader error (the driver manager decides what it means):
    // nothing of it is delivered, and the line after it is.
    CHECK(lr.feed(std::string(40, 'z'), lines).is_ok() && lines.empty());
    CHECK(lr.feed("\n{\"b\":2}\n", lines).is_ok() && lines.size() == 1 && lines[0] == "{\"b\":2}");
    CHECK(lr.dropped_oversized_lines() == 1);

    std::printf("  PASS test_json_parser_and_protocol\n");
}

void test_pq_hybrid_ed25519_and_mldsa65() {
    // 1. Official RFC 8032 Section 7.1 Ed25519 Test Vector 1 (empty message).
    Bytes sk_hex, pk_hex, sig_hex;
    CHECK(hex_to_bytes("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60", sk_hex));
    CHECK(hex_to_bytes("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", pk_hex));
    CHECK(hex_to_bytes("e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
                       "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b", sig_hex));
    std::array<std::uint8_t, kEd25519SeedBytes> seed1{};
    std::memcpy(seed1.data(), sk_hex.data(), 32);
    std::array<std::uint8_t, kEd25519PublicKeyBytes> pk1{};
    std::array<std::uint8_t, kEd25519SecretKeyBytes> sk1{};
    ed25519_keypair_from_seed(seed1, pk1, sk1);
    CHECK(std::memcmp(pk1.data(), pk_hex.data(), 32) == 0);
    const Bytes sig1 = ed25519_sign(ByteSpan{}, sk1);
    CHECK(sig1 == sig_hex);
    CHECK(ed25519_verify(ByteSpan{}, ByteSpan(sig_hex), ByteSpan(pk_hex)));

    // 2. RFC 8032 Section 7.1 Test Vector 2 (`0x72` 1-byte message).
    Bytes sk2_hex, pk2_hex, sig2_hex;
    CHECK(hex_to_bytes("4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb", sk2_hex));
    CHECK(hex_to_bytes("3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", pk2_hex));
    CHECK(hex_to_bytes("92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da"
                       "085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00", sig2_hex));
    std::array<std::uint8_t, kEd25519SeedBytes> seed2{};
    std::memcpy(seed2.data(), sk2_hex.data(), 32);
    std::array<std::uint8_t, kEd25519PublicKeyBytes> pk2{};
    std::array<std::uint8_t, kEd25519SecretKeyBytes> sk2{};
    ed25519_keypair_from_seed(seed2, pk2, sk2);
    const std::uint8_t m2_byte = 0x72u;
    CHECK(ed25519_sign(ByteSpan(&m2_byte, 1), sk2) == sig2_hex);
    CHECK(ed25519_verify(ByteSpan(&m2_byte, 1), ByteSpan(sig2_hex), ByteSpan(pk2_hex)));

    // 3. ML-DSA-65 + Ed25519 + SHA-256 Hybrid Release Signing & Tamper Refusals.
    std::array<std::uint8_t, kMlDsa65SeedBytes> pq_seed{};
    pq_seed[0] = 0x42; pq_seed[31] = 0x99;
    Bytes pq_pk, pq_sk;
    CHECK(mldsa65_keypair_from_seed(pq_seed, pq_pk, pq_sk).is_ok());
    CHECK(pq_pk.size() == kMlDsa65PublicKeyBytes);
    CHECK(pq_sk.size() == kMlDsa65SecretKeyBytes);

    const std::string bin_str = "ELF-or-MachO-vendor-cli-payload-v2.1.322";
    const Bytes bin_bytes(reinterpret_cast<const std::uint8_t*>(bin_str.data()),
                          reinterpret_cast<const std::uint8_t*>(bin_str.data()) + bin_str.size());
    SignedReleaseManifest mf;
    CHECK(sign_release_manifest("claude", "2.1.322", "linux-x64", ByteSpan(bin_bytes), sk1,
                                ByteSpan(pq_sk), mf).is_ok());
    CHECK(mf.mldsa65_sig.size() == kMlDsa65SignatureBytes);
    HybridTrustedKeys keys{Bytes(pk1.begin(), pk1.end()), pq_pk};
    CHECK(verify_hybrid_release(mf, ByteSpan(bin_bytes), keys).is_ok());

    // Refuse classic-only (no ML-DSA-65), PQ-only (no Ed25519), unsigned, wrong hash, tampered sig!
    auto classic_only = mf;
    classic_only.mldsa65_sig.clear();
    CHECK(verify_hybrid_release(classic_only, ByteSpan(bin_bytes), keys).code() == st::Status::Code::Refused);

    auto pq_only = mf;
    pq_only.ed25519_sig.clear();
    CHECK(verify_hybrid_release(pq_only, ByteSpan(bin_bytes), keys).code() == st::Status::Code::Refused);

    auto bad_bin = bin_bytes;
    bad_bin[0] ^= 0x01u;
    CHECK(verify_hybrid_release(mf, ByteSpan(bad_bin), keys).code() == st::Status::Code::Refused);

    auto bad_pq = mf;
    bad_pq.mldsa65_sig[10] ^= 0x80u;
    CHECK(verify_hybrid_release(bad_pq, ByteSpan(bin_bytes), keys).code() == st::Status::Code::Refused);

    auto wrong_ver = mf;
    wrong_ver.version = "2.1.323";
    CHECK(verify_hybrid_release(wrong_ver, ByteSpan(bin_bytes), keys).code() == st::Status::Code::Refused);

    std::printf("  PASS test_pq_hybrid_ed25519_and_mldsa65\n");
}

void test_antigravity_settings_and_worker_agent() {
    TempDir tmp("agy");
    const fs::path home = tmp.path / "agy-acct";
    fs::create_directories(home);

    AntigravityRoomConfig room;
    room.home_dir = home.string();
    room.project_dir = "/Users/person/NexusWorkspaces/emma";
    room.instructions = "Standing rule: choose kindness.";
    room.dial_fd = 7;
    room.include_project_tools = true;
    CHECK(write_antigravity_room(room).is_ok());

    // settings.json is v1.0.80's: useG1Credits, agy's own five tools denied, and every MCP call an ask, never a deny
    // (v1 #1773; the whole text is checked byte for byte in rooms_test.cpp).
    const std::string settings_txt = read_text_file(home / ".gemini/antigravity-cli/settings.json");
    JsonValue sj;
    CHECK(parse_json(settings_txt, sj).is_ok());
    CHECK(sj.get_bool("useG1Credits") == true);
    CHECK(sj.get("permissions")->get("deny")->as_array()->size() == 5);
    CHECK(*sj.get("permissions")->get("ask") == JsonValue(JsonValue::Array{JsonValue("mcp(*)")}));

    // nexus-worker is v1.0.80's: the parent's served tools through inheritMcp and send_message, nothing of agy's own,
    // and the standing instructions and the project in its body.
    const std::string worker_md = read_text_file(home / "room/.agents/agents/nexus-worker/agent.md");
    CHECK(worker_md.find("name: nexus-worker") != std::string::npos);
    CHECK(worker_md.find("inheritMcp: true\n") != std::string::npos);
    CHECK(worker_md.find("tools:\n  - send_message\n---\n") != std::string::npos);
    CHECK(worker_md.find("Standing rule: choose kindness.") != std::string::npos);
    CHECK(worker_md.find(room.project_dir) != std::string::npos);

    const std::string mcp_txt = read_text_file(home / "room/.agents/mcp_config.json");
    JsonValue mj;
    CHECK(parse_json(mcp_txt, mj).is_ok());
    CHECK(mj.get("mcpServers")->get("nexus_project")->get_bool("eager") == true);

    // Verify `--cli_dir_name=.` + `--gemini-dir` + `AGY_CLI_FORCE_FILE_TOKEN_STORAGE=1` on Linux & macOS walls.
    HarnessLaunchOptions linux_opts;
    linux_opts.harness = Harness::Antigravity;
    linux_opts.binary = "/opt/bin/agy";
    linux_opts.account_home = home.string();
    linux_opts.include_project_tools = true;
    linux_opts.wall.use_linux_wall = true;
    linux_opts.wall.linux_sandbox_bin = "/usr/bin/nexus-sandbox";
    linux_opts.wall.cwd = room.project_dir;
    linux_opts.wall.read_dirs = {"/opt/sdk"};
    linux_opts.wall.write_dirs = {home.string() + "/.gemini", home.string() + "/tmp"};
    linux_opts.wall.dial_fd = 7;

    HarnessLaunchSpec lspec;
    CHECK(build_launch_spec(linux_opts, lspec).is_ok());
    CHECK(lspec.env.at("AGY_CLI_FORCE_FILE_TOKEN_STORAGE") == "1");
    auto has_arg = [&](const std::vector<std::string>& argv, std::string_view needle) {
        for (const auto& a : argv) if (a == needle) return true;
        return false;
    };
    CHECK(has_arg(lspec.argv, "--cli_dir_name=."));
    CHECK(has_arg(lspec.argv, "--gemini-dir"));
    CHECK(has_arg(lspec.argv, "--dial-fd"));
    CHECK(has_arg(lspec.argv, "--read-dir"));
    CHECK(has_arg(lspec.argv, "ephemeral"));

    // Linux project tools without dial_fd refused.
    linux_opts.wall.dial_fd.reset();
    CHECK(build_launch_spec(linux_opts, lspec).code() == st::Status::Code::Refused);

    // macOS sandbox-exec path also includes --cli_dir_name=.
    HarnessLaunchOptions mac_opts;
    mac_opts.harness = Harness::Antigravity;
    mac_opts.binary = "/Applications/agy";
    mac_opts.account_home = home.string();
    mac_opts.wall.use_macos_sandbox = true;
    mac_opts.wall.mcp_socket = "/tmp/sock";
    HarnessLaunchSpec mspec;
    CHECK(build_launch_spec(mac_opts, mspec).is_ok());
    CHECK(mspec.argv.front() == "/usr/bin/sandbox-exec");
    CHECK(has_arg(mspec.argv, "--cli_dir_name=."));

    std::printf("  PASS test_antigravity_settings_and_worker_agent\n");
}

void test_all_five_harness_wall_and_launch_specs() {
    for (Harness h : {Harness::Claude, Harness::Codex, Harness::Antigravity, Harness::Grok, Harness::Muse}) {
        CHECK(takes_read_dirs(h));
    }

    const std::map<std::string, std::string> dirty_env = {
        {"PATH", "/usr/bin"},
        {"ANTHROPIC_API_KEY", "sk-secret"},
        {"CLAUDE_CODE_OAUTH_TOKEN", "oauth-secret"},
        {"GH_TOKEN", "ghp_secret"},
        {"SSH_AUTH_SOCK", "/tmp/agent.sock"},
    };
    const auto non_admin_env = build_process_env(Harness::Claude, "/srv/acct", dirty_env, false, 3);
    CHECK(non_admin_env.find("ANTHROPIC_API_KEY") == non_admin_env.end());
    CHECK(non_admin_env.find("GH_TOKEN") == non_admin_env.end());
    CHECK(non_admin_env.find("SSH_AUTH_SOCK") == non_admin_env.end());
    CHECK(non_admin_env.at("CLAUDE_CODE_OAUTH_TOKEN_FILE_DESCRIPTOR") == "3");
    CHECK(non_admin_env.at("CLAUDE_CONFIG_DIR") == "/srv/acct/.claude");
    CHECK(non_admin_env.at("CLAUDE_CODE_TMPDIR") == "/srv/acct/tmp");
    {
        const auto admin_claude = build_process_env(Harness::Claude, "/srv/acct", {{"HOME", "/fixture/login"}}, true);
        CHECK(admin_claude.at("HOME") == "/fixture/login");
        CHECK(admin_claude.at("CLAUDE_CONFIG_DIR") == "/srv/acct/.claude");
        for (const char* name : {"XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME"}) {
            CHECK(admin_claude.count(name) == 0);
        }
    }
    {
        const auto empty_home_claude =
            build_process_env(Harness::Claude, "", {{"CLAUDE_CODE_TMPDIR", "/tmp/planted"}}, false, std::nullopt, "/wall/tmp/ada");
        CHECK(empty_home_claude.at("CLAUDE_CODE_TMPDIR") == "/wall/tmp/ada");
        const auto codex_env_chk = build_process_env(Harness::Codex, "/srv/acct", dirty_env, false);
        CHECK(codex_env_chk.find("CLAUDE_CODE_TMPDIR") == codex_env_chk.end());
    }

    // Codex wall & config overrides.
    HarnessLaunchOptions codex_opts;
    codex_opts.harness = Harness::Codex;
    codex_opts.binary = "/usr/bin/codex";
    codex_opts.account_home = "/srv/codex";
    codex_opts.model = "gpt-5.3";
    codex_opts.effort = "high";
    codex_opts.wall.use_linux_wall = true;
    codex_opts.wall.linux_sandbox_bin = "/usr/bin/nexus-sandbox";
    codex_opts.wall.cwd = "/proj";
    codex_opts.wall.read_dirs = {"/old/home"};
    codex_opts.wall.deny_write = {"/proj/.git/hooks"};
    HarnessLaunchSpec cspec;
    CHECK(build_launch_spec(codex_opts, cspec).is_ok());
    CHECK(cspec.env.at("CODEX_HOME") == "/srv/codex/.codex");
    bool has_read = false, has_deny_write = false, has_proj_doc = false;
    for (const auto& a : cspec.argv) {
        if (a == "--read-dir") has_read = true;
        if (a == "--deny-write") has_deny_write = true;
        if (a == "project_doc_max_bytes=0") has_proj_doc = true;
    }
    CHECK(has_read && has_deny_write && has_proj_doc);

    // Grok & Muse audited specs.
    CHECK(grok_version_audited("grok 1.0.88 (2fe3608f7398) [stable]\n"));
    CHECK(!grok_version_audited("grok 1.0.99 (unreviewed)"));
    CHECK(render_grok_worker_md().find("GrokBuild:use_tool") != std::string::npos);

    HarnessLaunchOptions muse_opts;
    muse_opts.harness = Harness::Muse;
    muse_opts.binary = "/usr/bin/muse";
    muse_opts.account_home = "/srv/muse";
    HarnessLaunchSpec mspec;
    CHECK(build_launch_spec(muse_opts, mspec).is_ok());
    CHECK(mspec.env.at("TBH_CREDENTIAL_BACKEND") == "file");
    CHECK(muse_subagent_instructions().find("mcp__nexus__project_shell") != std::string::npos);
    CHECK(muse_subagent_instructions().find("nexus_reserve") == std::string::npos);  // refused in v2: not theirs to try


    // wrap_with_wall fails closed when use_linux_wall is requested without a sandbox binary.
    {
        WallOptions missing_bin_non_admin;
        missing_bin_non_admin.admin = false;
        missing_bin_non_admin.use_linux_wall = true;
        missing_bin_non_admin.linux_sandbox_bin.clear();
        std::vector<std::string> wrapped_out;
        const Status wst = wrap_with_wall(Harness::Claude, missing_bin_non_admin, {"/usr/bin/claude"}, wrapped_out);
        CHECK(wst.code() == st::Status::Code::Refused);
        CHECK(wrapped_out.empty());
    }

    // validate_memory_dir rejects ~/.config/nova-secrets, ~/.config/nova-bus, symlinked cred dirs, and supervisor core roots.
    {
        const auto uniq = std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count());
        const fs::path mroot = fs::temp_directory_path() / ("nexus_validate_memdir_" + uniq);
        std::error_code ec;
        fs::remove_all(mroot, ec);
        const fs::path mhome = mroot / "home";
        const fs::path mssh = mhome / ".ssh";
        const fs::path msecrets = mhome / ".config" / "nova-secrets";
        const fs::path mbus = mhome / ".config" / "nova-bus";
        fs::create_directories(mssh, ec);
        fs::create_directories(msecrets, ec);
        fs::create_directories(mbus, ec);
        const fs::path sym_ssh = mroot / "sym_to_ssh";
        fs::create_directory_symlink(mssh, sym_ssh, ec);
        const fs::path sym_sec = mroot / "sym_to_secrets";
        fs::create_directory_symlink(msecrets, sym_sec, ec);

        const fs::path mcore = mhome / ".nexus" / "core";
        const fs::path ext_core = mroot / "custom_core_home";
        const fs::path prod_mem = mhome / ".nexus" / "ais" / "ada" / "memory";
        fs::create_directories(mcore, ec);
        fs::create_directories(ext_core, ec);
        fs::create_directories(prod_mem, ec);
        CHECK(validate_memory_dir(prod_mem.string(), mhome.string(), {}, ext_core.string()).is_ok());
        CHECK(validate_memory_dir(msecrets.string(), mhome.string(), {}).code() == st::Status::Code::Refused);
        CHECK(validate_memory_dir(mbus.string(), mhome.string(), {}).code() == st::Status::Code::Refused);
        CHECK(validate_memory_dir(mcore.string(), mhome.string(), {}).code() == st::Status::Code::Refused);
        CHECK(validate_memory_dir(sym_ssh.string(), mhome.string(), {}).code() == st::Status::Code::Refused);
        CHECK(validate_memory_dir(sym_sec.string(), mhome.string(), {}).code() == st::Status::Code::Refused);
        CHECK(validate_memory_dir(ext_core.string(), mhome.string(), {}, ext_core.string()).code() == st::Status::Code::Refused);
        CHECK(validate_memory_dir(mroot.string(), mhome.string(), {}, ext_core.string()).code() == st::Status::Code::Refused);
        fs::remove_all(mroot, ec);
    }

    std::printf("  PASS test_all_five_harness_wall_and_launch_specs\n");
}

// What the conversation holds is the AI's own last message's usage (v1 driver.ts meterContextUsed), which Claude's result
// leaves out: a sub-agent's message is not it, and the result changes nothing in it.
void test_claude_context_is_its_last_messages() {
    HarnessAdapter a(Harness::Claude);
    const auto held = [&](std::string_view line) {
        std::vector<proto::DriverMessage> out;
        CHECK(a.feed_vendor_line(line, 1, out, 1).is_ok());
        std::string all;
        for (const auto& m : out) {
            if (const auto* mu = std::get_if<proto::MeterUpdate>(&m)) {
                if (mu->context_used) all += std::to_string(*mu->context_used) + (mu->context_window ? " " : ";");
                if (mu->context_window) all += "of " + std::to_string(*mu->context_window) + ";";
            }
            if (const auto* dn = std::get_if<proto::Done>(&m)) all += dn->usage && dn->usage->context_used ? "done with it;" : "done;";
        }
        return all;
    };
    CHECK(held(R"({"type":"assistant","message":{"id":"m1","content":[],"usage":{"input_tokens":100,"output_tokens":20,"cache_read_input_tokens":30,"cache_creation_input_tokens":10}}})") == "160;");
    CHECK(held(R"({"type":"assistant","parent_tool_use_id":"t1","message":{"id":"m2","content":[],"usage":{"input_tokens":999}}})").empty());
    CHECK(held(R"({"type":"assistant","message":{"id":"m3","content":[]}})").empty());
    CHECK(held(R"({"type":"result","subtype":"success","is_error":false,"result":"done","usage":{"input_tokens":100,"output_tokens":20}})") == "done;");
    // Its size is the answering model's, among those that ran.
    CHECK(held(R"({"type":"assistant","message":{"id":"m4","model":"claude-opus-5-6","content":[],"usage":{"input_tokens":5}}})") == "5;");
    CHECK(held(R"({"type":"result","subtype":"success","is_error":false,"result":"done","usage":{},"modelUsage":{"claude-haiku-4-5":{"contextWindow":200000},"claude-opus-5-6":{"contextWindow":1000000}}})") == "of 1000000;done;");
    // Another model's size shows from its first word on, once a result has told it: at the turn's start, or at its message
    // with or without a usage. One no result has told yet leaves the size as it is.
    CHECK(held(R"({"type":"system","subtype":"init","session_id":"s1","model":"claude-haiku-4-5"})") == "of 200000;");
    CHECK(held(R"({"type":"assistant","message":{"id":"m5","model":"claude-opus-5-6","content":[],"usage":{"input_tokens":7}}})") == "7 of 1000000;");
    CHECK(held(R"({"type":"assistant","message":{"id":"m6","model":"claude-haiku-4-5","content":[]}})") == "of 200000;");
    CHECK(held(R"({"type":"assistant","parent_tool_use_id":"t1","message":{"id":"m7","model":"claude-opus-5-6","content":[]}})").empty());
    CHECK(held(R"({"type":"assistant","message":{"id":"m8","model":"claude-fable-5-2","content":[],"usage":{"input_tokens":3}}})") == "3;");
    // A result that leaves the answering model out goes by what an earlier one told of it.
    CHECK(held(R"({"type":"assistant","message":{"id":"m9","model":"claude-opus-5-6","content":[]}})") == "of 1000000;");
    CHECK(held(R"({"type":"result","subtype":"success","is_error":false,"result":"done","usage":{},"modelUsage":{"claude-haiku-4-5":{"contextWindow":200000}}})") == "of 1000000;done;");
}

void test_harness_adapters_and_catalog_sweep() {
    // 1. Claude adapter: init, stream delta, child Task start/end, rate_limit_event, result cost/usage.
    HarnessAdapter claude(Harness::Claude);
    std::vector<proto::DriverMessage> evs;
    CHECK(claude.feed_vendor_line(R"({"type":"system","subtype":"init","session_id":"c-sid-1"})", 1, evs).is_ok());
    CHECK(evs.size() == 1 && std::get<proto::Session>(evs[0]).id == "c-sid-1");
    CHECK(claude.feed_vendor_line(
        R"({"type":"assistant","message":{"content":[{"type":"tool_use","id":"t1","name":"Task","input":{"description":"Run audit"}}]}})",
        1, evs).is_ok());
    CHECK(claude.active_child_count() == 1);
    CHECK(claude.active_child_labels()[0] == "Run audit");
    // A rejected window is only noted: the turn that then ends well had no limit (v1 drivers/claude/src/driver.ts:
    // 2271-2283, "Only turn failures consume this observation").
    CHECK(claude.feed_vendor_line(
        R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"five_hour","message":"5h limit","resetsAt":1900000000}})",
        1, evs).is_ok());
    CHECK(evs.empty());
    CHECK(claude.feed_vendor_line(
        R"({"type":"result","is_error":false,"total_cost_usd":0.42,"usage":{"input_tokens":15400,"output_tokens":310},"context_used":40000,"context_window":200000})",
        1, evs).is_ok());
    CHECK(evs.size() == 1);
    CHECK(std::get<proto::Done>(evs[0]).session_cost_usd.value_or(0.0) > 0.41);
    // The turn that fails after it has that window's limit, with its reset time (v1 driver.ts:2508-2529).
    {
        HarnessAdapter failing(Harness::Claude);
        std::vector<proto::DriverMessage> fev;
        CHECK(failing.feed_vendor_line(
            R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"five_hour","resetsAt":1900000000}})",
            2, fev).is_ok());
        CHECK(fev.empty());
        CHECK(failing.feed_vendor_line(R"({"type":"result","subtype":"error_during_execution","is_error":true})", 2, fev)
                  .is_ok());
        CHECK(!fev.empty() && std::holds_alternative<proto::Error>(fev[0]));
        CHECK(std::get<proto::Error>(fev[0]).code == proto::ErrorCode::UsageLimit);
        CHECK(std::get<proto::Error>(fev[0]).resets_at == 1900000000ULL);
        CHECK(std::get<proto::Error>(fev[0]).turn == 2ULL);
    }

    // 2. Grok permission refusal + background subagent Wake.
    JsonValue g_params, g_outcome;
    CHECK(parse_json(R"({"sessionId":"main","toolCall":{"rawInput":{"tool_name":"open_page","subagent_type":"nexus-worker"}},"_meta":{"x.ai/requestingSessionId":"sub-1"},"options":[]})", g_params).is_ok());
    CHECK(parse_json(R"({"outcome":"rejected"})", g_outcome).is_ok());
    const auto ref = format_grok_permission_refusal(g_params, g_outcome);
    CHECK(ref.has_value() && ref->find("open_page") != std::string::npos && ref->find("sub-agent") != std::string::npos);

    HarnessAdapter grok(Harness::Grok);
    CHECK(grok.feed_vendor_line(
        R"({"jsonrpc":"2.0","method":"_x.ai/session_notification","params":{"type":"subagent_started","subagentSessionId":"sub1","description":"Shard A"}})",
        0, evs).is_ok());
    CHECK(grok.active_child_count() == 1);
    CHECK(grok.feed_vendor_line(
        R"({"jsonrpc":"2.0","method":"_x.ai/session_notification","params":{"type":"subagent_finished","subagentSessionId":"sub1","summary":"Done A"}})",
        0, evs).is_ok());
    CHECK(grok.active_child_count() == 0);
    CHECK(std::get<proto::Wake>(evs.back()).prompt == "Done A");

    // 3. Codex goal revision fence & 24h ModelCatalogStore persistence in app/store.
    CodexGoalTracker goal{"thr-1", "", "", 0};
    JsonValue gn, ga;
    CHECK(parse_json(R"({"threadId":"thr-1","goal":{"threadId":"thr-1","objective":"ship a8","status":"active"}})", gn).is_ok());
    CHECK(goal.on_notification("thread/goal/updated", gn).is_ok());
    CHECK(goal.active() && goal.revision == 1);
    // Stale answer from revision 0 must NOT overwrite newer notification!
    CHECK(parse_json(R"({"goal":null})", ga).is_ok());
    CHECK(goal.on_answer("thread/goal/get", ga, 0).is_ok());
    CHECK(goal.active());

    st::MemFs mem;
    std::unique_ptr<st::Store> s;
    CHECK(st::Store::open(mem, "cat", st::OpenOptions{}, s).is_ok());
    JsonValue cat_doc;
    CHECK(parse_json(R"({"data":[{"id":"gpt-5.3","defaultReasoningEffort":"high","supportedReasoningEfforts":[{"reasoningEffort":"medium"},{"reasoningEffort":"high"}]}]})", cat_doc).is_ok());
    HarnessCatalog cat;
    CHECK(parse_codex_catalog(cat_doc, 1000, cat).is_ok());
    CHECK(ModelCatalogStore::save(*s, cat).is_ok());
    std::optional<HarnessCatalog> loaded;
    CHECK(ModelCatalogStore::load(*s, Harness::Codex, loaded).is_ok() && loaded.has_value());
    CHECK(!ModelCatalogStore::needs_refresh(loaded, 1000 + kCatalogSweepIntervalMs - 1));
    CHECK(ModelCatalogStore::needs_refresh(loaded, 1000 + kCatalogSweepIntervalMs));

    std::printf("  PASS test_harness_adapters_and_catalog_sweep\n");
}

void test_session_meter_and_nexus_health() {
    CHECK(fmt_tokens(999) == "999");
    CHECK(fmt_tokens(15400) == "15.4k");
    CHECK(fmt_tokens(1200000) == "1.2M");
    CHECK(fmt_cost(0.0) == "$0.00");
    CHECK(fmt_cost(0.42) == "$0.42");
    CHECK(fmt_cost(0.0002) == "$0.0002");
    CHECK(fmt_cost(0.00004) == "<$0.0001");

    SessionMeter m;
    m.context_used = 40000;
    m.context_window = 200000;
    m.tokens = MeterTokens{15400, 1200, 8000, 0};
    m.cost_usd = 0.42;
    m.quota = {MeterQuota{10080, 40.0, "sonnet"}, MeterQuota{300, 100.0, ""}};

    HealthBusStatus bus{HealthBusStatus::Kind::Query, false, "Waiting 2 (1 in driver)"};
    const std::string ht = health_text({}, bus, "Subagents: 2 free of 3", m);
    CHECK(ht.find("Tools: up (this call came over them).") != std::string::npos);
    CHECK(ht.find("Bus: delivering; 2 messages waiting for this turn (1 in driver).") != std::string::npos);
    CHECK(ht.find("Subagents: 2 free of 3") != std::string::npos);
    CHECK(ht.find("Meter: context 40k/200k (20%); tokens 15.4k in (8k cached), 1.2k out; cost $0.42; quota 5h 0% left, 7d sonnet 60% left.") != std::string::npos);

    // 0% quota refuses Codex adminStart without fallback, but Antigravity (`useG1Credits`) allows!
    AdminStartCheckInput in;
    in.is_requester_admin = true;
    in.driver_down = true;
    in.harness = Harness::Codex;
    in.account_has_fallback = false;
    in.quota = {MeterQuota{300, 100.0, ""}};
    CHECK(can_admin_start(in).code() == st::Status::Code::Refused);

    in.harness = Harness::Antigravity;
    CHECK(can_admin_start(in).is_ok());

    in.harness = Harness::Codex;
    in.account_has_fallback = true;
    CHECK(can_admin_start(in).is_ok());

    std::printf("  PASS test_session_meter_and_nexus_health\n");
}

void test_credits_reset_at_hold_and_auto_wake() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "cred", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "srv1", "/srv", mgr).is_ok());

    SessionConfig cfg;
    cfg.session_id = "10";
    cfg.ai_name = "codex-ai";
    cfg.harness = Harness::Mock;
    cfg.account = "codex-acct";
    cfg.binary = "/bin/mock";
    CHECK(mgr->create_or_update_session(cfg).is_ok());

    CHECK(mgr->submit_prompt("10", "hello", nullptr, false).is_ok());
    // Report UsageLimit with reset_at = 2000s (2,000,000 ms).
    {
        proto::Error ue;
        ue.cause = "Usage limit"; ue.fix = "Wait"; ue.turn = 1;
        ue.code = proto::ErrorCode::UsageLimit; ue.resets_at = 2000ULL;
        host.enqueue_stdout_all(proto::encode_driver_message(ue));
    }
    CHECK(mgr->poll_session("10", 0, 1000000ULL).is_ok());
    CHECK(mgr->session("10")->credits.out());
    CHECK(CreditsBook::until(*store, "codex-acct", 1000ULL) == 2000ULL);

    // Before reset_at: automated wake refused (NothingSentWhileHeld) & reset wakeup fires nothing.
    CHECK(mgr->send_automated_wake("10", "early-wake", 1500000ULL).code() == st::Status::Code::Refused);
    CHECK(mgr->check_reset_auto_wakes(1999000ULL).empty());

    // At now >= reset_at: hold lifts, CreditsBook expires, and session wakes automatically! The out itself stays
    // until a turn answers, as v1's bubble does (src/server/credits.h:91-94; supervisor_test testCreditsResetAutoWake).
    const auto woke = mgr->check_reset_auto_wakes(2000000ULL);
    CHECK(woke.size() == 1 && woke[0] == "10");
    CHECK(mgr->session("10")->credits.out());
    CHECK(mgr->session("10")->credits.can_auto_send(2000000ULL, Harness::Mock, false));
    const std::uint64_t wake_turn = mgr->session("10")->open_turn;
    CHECK(wake_turn != 0);
    CHECK(CreditsBook::until(*store, "codex-acct", 2000ULL) == 0);
    host.enqueue_stdout_all(proto::encode_driver_message(proto::Text{wake_turn, "back"}));
    CHECK(mgr->poll_session("10", 0, 2000100ULL).is_ok());
    CHECK(!mgr->session("10")->credits.out());

    std::printf("  PASS test_credits_reset_at_hold_and_auto_wake\n");
}

// PR #1270 review, finding 4: a driver whose stdout closed before its exit is seen is reaped on a later poll, in
// the caller's now_ms, never by sleeping inside poll_session. Time is the argument; the mock has no clock.
void test_poll_session_reaps_eof_on_a_later_poll_without_sleeping() {
    auto open_started = [](MockProcessHost& host, std::unique_ptr<st::Store>& store, st::MemFs& mem,
                           std::unique_ptr<DriverSessionManager>& mgr, const char* id) {
        CHECK(st::Store::open(mem, "eof", st::OpenOptions{}, store).is_ok());
        CHECK(open_test_mgr(*store, host, "srv1", "/srv", mgr).is_ok());
        SessionConfig cfg;
        cfg.session_id = id;
        cfg.ai_name = "eof-ai";
        cfg.harness = Harness::Mock;
        cfg.binary = "/bin/mock";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        CHECK(mgr->start_driver(id).is_ok());
        CHECK(mgr->session(id)->driver_alive);
    };
    // 1. Stdout closes, the exit follows: the first poll returns with the driver still alive (it does not wait),
    //    and the poll that sees the exit records its status and resets the driver.
    {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        MockProcessHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        open_started(host, store, mem, mgr, "eof-1");
        host.close_stdout_all();
        CHECK(mgr->poll_session("eof-1", 0, 1000).is_ok());
        CHECK(mgr->session("eof-1")->driver_alive);
        CHECK(mgr->poll_session("eof-1", 0, 1100).is_ok());
        CHECK(mgr->session("eof-1")->driver_alive);
        host.exit_all(0);
        CHECK(mgr->poll_session("eof-1", 0, 1110).is_ok());
        CHECK(!mgr->session("eof-1")->driver_alive);
        CHECK(mgr->session("eof-1")->last_exit_status.has_value() && *mgr->session("eof-1")->last_exit_status == 0);
    }
    // 2. Stdout closes and the driver stays alive: reset once the grace (in now_ms) is spent, with no exit status.
    {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        MockProcessHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        open_started(host, store, mem, mgr, "eof-2");
        host.close_stdout_all();
        CHECK(mgr->poll_session("eof-2", 0, 1000).is_ok());
        CHECK(mgr->poll_session("eof-2", 0, 1000 + DriverSessionManager::kEofReapGraceMs - 1).is_ok());
        CHECK(mgr->session("eof-2")->driver_alive);
        CHECK(mgr->poll_session("eof-2", 0, 1000 + DriverSessionManager::kEofReapGraceMs).is_ok());
        CHECK(!mgr->session("eof-2")->driver_alive);
        CHECK(!mgr->session("eof-2")->last_exit_status.has_value());
    }
    // 3. A caller whose clock stands still: the poll bound still resets the driver.
    {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        MockProcessHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        open_started(host, store, mem, mgr, "eof-3");
        host.close_stdout_all();
        for (std::uint32_t i = 1; i < DriverSessionManager::kEofReapMaxPolls; ++i) {
            CHECK(mgr->poll_session("eof-3", 0, 5000).is_ok());
        }
        CHECK(mgr->session("eof-3")->driver_alive);
        CHECK(mgr->poll_session("eof-3", 0, 5000).is_ok());
        CHECK(!mgr->session("eof-3")->driver_alive);
    }
    std::printf("  PASS test_poll_session_reaps_eof_on_a_later_poll_without_sleeping\n");
}

void test_exit_zero_reaps_after_final_stdout() {
    struct Host final : ProcessHost {
        bool keep_stdout_open = false;
        struct Handle final : ProcessHandle {
            explicit Handle(bool keep_open) : keep_stdout_open(keep_open) {}
            bool keep_stdout_open;
            bool exited = false;
            int reads = 0;
            Status write_line(std::string_view) override { return Status::ok(); }
            Status close_stdin() override { return Status::ok(); }
            Status read_lines(int timeout_ms, std::vector<std::string>& lines, bool& eof) override {
                ++reads;
                eof = reads >= 3 && !keep_stdout_open;
                lines.clear();
                if (reads > 1) CHECK(timeout_ms == 0);
                if (reads == 2) lines.push_back(proto::encode_driver_message(proto::Text{1, "last reply"}));
                if (reads == 3) {
                    proto::Done done;
                    done.turn = 1;
                    lines.push_back(proto::encode_driver_message(done));
                }
                return Status::ok();
            }
            bool read_slice_full() const override { return keep_stdout_open || reads == 2; }
            ProcessExit poll_exit() override {
                exited = reads > 0;
                return ProcessExit{exited, 0, std::nullopt};
            }
            Status terminate(bool) override { return Status::ok(); }
            std::int64_t pid() const override { return 1234; }
        };
        Status spawn(const HarnessLaunchSpec&, const std::vector<int>&,
                     std::unique_ptr<ProcessHandle>& out) override {
            out = std::make_unique<Handle>(keep_stdout_open);
            return Status::ok();
        }
    } host;
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(st::Store::open(mem, "late", st::OpenOptions{}, store).is_ok());
    CHECK(open_test_mgr(*store, host, "srv1", "/srv", mgr).is_ok());
    SessionConfig cfg;
    cfg.session_id = "exit-first";
    cfg.ai_name = "fixture";
    cfg.harness = Harness::Mock;
    cfg.binary = "/bin/mock";
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    CHECK(mgr->submit_prompt(cfg.session_id, "question").is_ok());
    for (int i = 0; i < 3; ++i) CHECK(mgr->poll_session(cfg.session_id, 25, 1000).is_ok());
    const auto* snap = mgr->session(cfg.session_id);
    CHECK(snap && !snap->driver_alive && snap->last_exit_status == 0);
    CHECK(std::count_if(snap->transcript.begin(), snap->transcript.end(), [](const auto& item) {
        return item.kind == SessionSnapshot::TranscriptItem::Kind::AiText &&
               item.turn == 1 && item.text == "last reply";
    }) == 1);
    CHECK(snap->open_turn == 0 && snap->return_owed == 0 && !snap->driver_down);

    host.keep_stdout_open = true;
    cfg.session_id = "exit-inherited-pipe";
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    CHECK(mgr->submit_prompt(cfg.session_id, "question").is_ok());
    CHECK(mgr->poll_session(cfg.session_id, 0, 1000).is_ok());
    CHECK(mgr->poll_session(cfg.session_id, 0, 1100).is_ok());
    CHECK(mgr->session(cfg.session_id)->driver_alive);
    CHECK(mgr->poll_session(cfg.session_id, 0, 1000 + DriverSessionManager::kEofReapGraceMs).is_ok());
    snap = mgr->session(cfg.session_id);
    CHECK(snap && !snap->driver_alive && snap->last_exit_status == 0);
    CHECK(snap->open_turn == 0 && snap->return_owed == 0);
}

void test_eof_final_done_keeps_queued_prompt_off_closing_driver() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    std::unique_ptr<DriverSessionManager> mgr;
    std::vector<std::string> writes;
    MockProcessHost host([&](std::string_view line) {
        writes.emplace_back(line);
        return std::vector<std::string>{};
    });
    CHECK(st::Store::open(mem, "eof-final", st::OpenOptions{}, store).is_ok());
    CHECK(open_test_mgr(*store, host, "srv1", "/srv", mgr).is_ok());
    SessionConfig cfg;
    cfg.session_id = "eof-final";
    cfg.ai_name = "fixture";
    cfg.harness = Harness::Mock;
    cfg.binary = "/bin/mock";
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    CHECK(mgr->submit_prompt(cfg.session_id, "first").is_ok());
    CHECK(mgr->submit_prompt(cfg.session_id, "second").is_ok());
    proto::Done done;
    done.turn = 1;
    host.enqueue_stdout_all(proto::encode_driver_message(done));
    host.close_stdout_all();
    CHECK(mgr->poll_session(cfg.session_id, 0, 1000).is_ok());
    CHECK(writes.size() == 1);
    CHECK(mgr->session(cfg.session_id)->open_turn == 0);
    CHECK(mgr->session(cfg.session_id)->queue.size() == 1);
    CHECK(mgr->submit_prompt(cfg.session_id, "third").is_ok());
    CHECK(writes.size() == 1);
    host.exit_all(0);
    CHECK(mgr->poll_session(cfg.session_id, 0, 1001).is_ok());
    CHECK(host.spawned_specs().size() == 2);
    CHECK(writes.size() == 2 && writes.back().find("second") != std::string::npos);
    const auto* snap = mgr->session(cfg.session_id);
    CHECK(snap->open_turn == 2 && snap->return_owed == 0 && !snap->driver_down);
    CHECK(snap->queue.size() == 1 && snap->queue.front().text == "third");
}

void test_exit_zero_only_owes_return_for_open_work() {
    for (int work = 0; work < 3; ++work) {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        MockProcessHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(st::Store::open(mem, "exit-zero", st::OpenOptions{}, store).is_ok());
        CHECK(open_test_mgr(*store, host, "srv1", "/srv", mgr).is_ok());
        SessionConfig cfg;
        cfg.session_id = "exit-zero";
        cfg.ai_name = "fixture";
        cfg.harness = Harness::Mock;
        cfg.binary = "/bin/mock";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        CHECK(mgr->start_driver(cfg.session_id).is_ok());
        if (work == 1) CHECK(mgr->submit_prompt(cfg.session_id, "active").is_ok());
        if (work == 2) {
            host.enqueue_stdout_all(proto::encode_driver_message(
                proto::ChildAgents{1, {"background"}, false, {}, {}}));
            CHECK(mgr->poll_session(cfg.session_id, 0, 900).is_ok());
            CHECK(mgr->session(cfg.session_id)->open_turn == 0);
            CHECK(mgr->session(cfg.session_id)->child_count == 1);
        }
        host.exit_all(0);
        CHECK(mgr->poll_session(cfg.session_id, 0, 1000).is_ok());
        CHECK(mgr->poll_session(cfg.session_id, 0, 1001).is_ok());
        const auto* snap = mgr->session(cfg.session_id);
        CHECK(snap->last_exit_status == 0 && !snap->driver_alive && snap->open_turn == 0 && snap->child_count == 0);
        CHECK(snap->return_owed == (work == 0 ? 0U : 1U));
        CHECK(snap->driver_down == (work != 0));
    }
}

void test_one_turn_child_separation_and_ended_work_return() {
    st::MemFs mem;
    {
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "sess", st::OpenOptions{}, store).is_ok());
        MockProcessHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "guid-a", "/srv", mgr).is_ok());

        SessionConfig cfg;
        cfg.session_id = "42";
        cfg.ai_name = "emma";
        cfg.harness = Harness::Mock;
        cfg.binary = "/bin/mock";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        CHECK(mgr->session("42")->global_id == "guid-a.42");

        // Turn 1 opens; prompt 2 queues instead of overlapping (OneTurn).
        std::uint64_t t1 = 0, t2 = 99;
        CHECK(mgr->submit_prompt("42", "first", &t1, false).is_ok());
        CHECK(t1 == 1 && mgr->session("42")->open_turn == 1);
        CHECK(mgr->submit_prompt("42", "second", &t2, false).is_ok());
        CHECK(t2 == 0 && mgr->session("42")->open_turn == 1 && mgr->session("42")->queue.size() == 1);
        CHECK(!mgr->all_turns_quiet(Harness::Mock));

        // Simulate abrupt server death while turn 1 is open and durable_live is TRUE!
        store->abandon_lock_for_test();
    }

    // Reopen Store & DriverSessionManager: must detect durable_live/open_turn and record RETURNED notice!
    mem.clean_reboot();
    std::unique_ptr<st::Store> store2;
    CHECK(st::Store::open(mem, "sess", st::OpenOptions{}, store2).is_ok());
    MockProcessHost host2;
    std::vector<std::string> seen_writes;
    host2.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
        seen_writes.emplace_back(line);
        return {};
    });
    std::unique_ptr<DriverSessionManager> mgr2;
    CHECK(open_test_mgr(*store2, host2, "guid-a", "/srv", mgr2).is_ok());
    const auto* snap = mgr2->session("42");
    CHECK(snap != nullptr);
    // Not down: what was cut goes on by itself (owed_work_test.cpp), as every session of v1's next server.
    CHECK(snap->open_turn == 0 && !snap->driver_down && snap->return_owed >= 1);

    // Background child_agents between turns leave open_turn == 0 (`turn_open` separate from `child_count`).
    CHECK(mgr2->admin_start("42", true, 1000).is_ok()); // Auto-dispatches queued "second" with RETURNED notice!
    CHECK(seen_writes.size() == 1);
    CHECK(seen_writes[0].find("RETURNED:") != std::string::npos);
    CHECK(seen_writes[0].find("The session was interrupted. Please continue") != std::string::npos);

    // Second crash BEFORE Done(Ok) must keep return_owed & mark `(possibly repeated)` on next send!
    CHECK(mgr2->handle_driver_crash("42", "killed mid turn").is_ok());
    CHECK(mgr2->session("42")->return_owed >= 1);
    CHECK(mgr2->admin_start("42", true, 2000).is_ok());
    CHECK(mgr2->submit_prompt("42", "third", nullptr, false).is_ok());
    CHECK(seen_writes.back().find("possibly repeated") != std::string::npos);

    // Explicit Done(Ok) confirms delivery and clears return_owed; background child stays non-turn.
    host2.enqueue_stdout_all(proto::encode_driver_message(
        proto::ChildAgents{1, {"bg-subagent"}, false, {}, {}}));
    {
        proto::Done dn;
        dn.turn = mgr2->session("42")->open_turn; dn.outcome = proto::Outcome::Ok;
        host2.enqueue_stdout_all(proto::encode_driver_message(dn));
    }
    CHECK(mgr2->poll_session("42", 0, 3000).is_ok());
    // What waited behind the go on opens next, and ends too.
    for (int i = 0; i < 3 && mgr2->session("42")->open_turn != 0; ++i) {
        proto::Done dn;
        dn.turn = mgr2->session("42")->open_turn;
        dn.outcome = proto::Outcome::Ok;
        host2.enqueue_stdout_all(proto::encode_driver_message(dn));
        CHECK(mgr2->poll_session("42", 0, 3001).is_ok());
    }
    CHECK(mgr2->session("42")->open_turn == 0 && mgr2->session("42")->queue.empty());
    CHECK(mgr2->session("42")->child_count == 1);
    CHECK(mgr2->session("42")->return_owed == 0);
    CHECK(mgr2->all_turns_quiet(Harness::Mock)); // Background child does NOT block quiet check!

    std::printf("  PASS test_one_turn_child_separation_and_ended_work_return\n");
}

void test_harness_updater_pq_verify_canary_and_rollback() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "upd", st::OpenOptions{}, store).is_ok());

    std::array<std::uint8_t, kEd25519SeedBytes> ed_seed{};
    ed_seed[0] = 0x11;
    std::array<std::uint8_t, kEd25519PublicKeyBytes> ed_pk{};
    std::array<std::uint8_t, kEd25519SecretKeyBytes> ed_sk{};
    ed25519_keypair_from_seed(ed_seed, ed_pk, ed_sk);

    std::array<std::uint8_t, kMlDsa65SeedBytes> pq_seed{};
    pq_seed[0] = 0x22;
    Bytes pq_pk, pq_sk;
    CHECK(mldsa65_keypair_from_seed(pq_seed, pq_pk, pq_sk).is_ok());
    HybridTrustedKeys keys{Bytes(ed_pk.begin(), ed_pk.end()), pq_pk};

    // The updater's own steps, on codex: a Claude update needs its sign-in renewal check besides (claude_renewal.h),
    // and claude_renewal_test.cpp drives this same cycle for Claude with that check.
    HarnessUpdaterEngine eng;
    eng.use("codex", "/srv/bin/codex", "2.1.320");
    // Unused harness ("muse") is never fetched or updated.
    CHECK(!eng.is_used("muse"));
    CHECK(eng.plan_next("muse", kUpdateDayMs, UpdatePolicy{}, true).kind == UpdateStep::Kind::None);

    std::string active_binary = "2.1.320";
    std::string backup_binary;
    const Bytes v321{'c', 'l', 'i', '-', '3', '2', '1'};
    const Bytes v322{'c', 'l', 'i', '-', '3', '2', '2'};
    SignedReleaseManifest m321, m322;
    CHECK(sign_release_manifest("codex", "2.1.321", "linux-x64", ByteSpan(v321), ed_sk, ByteSpan(pq_sk), m321).is_ok());
    CHECK(sign_release_manifest("codex", "2.1.322", "linux-x64", ByteSpan(v322), ed_sk, ByteSpan(pq_sk), m322).is_ok());

    UpdatePorts ports;
    bool inject_classic_only = true;
    bool canary_breaks = false;
    ports.fetch_release = [&](const std::string&, const std::string& ver, Bytes& bin, SignedReleaseManifest& mf) {
        if (ver == "2.1.321") {
            bin = v321;
            mf = m321;
            if (inject_classic_only) mf.mldsa65_sig.clear();
            return Status::ok();
        }
        bin = v322; mf = m322; return Status::ok();
    };
    ports.stage_backup_and_relink = [&](const std::string&, const std::string&, const std::string& from,
                                        const std::string& to, ByteSpan, std::string& kept) {
        backup_binary = from;
        active_binary = to;
        kept = "harness-keep/codex/" + from;
        return Status::ok();
    };
    ports.restore_backup = [&](const std::string&, const std::string&) {
        active_binary = backup_binary;
        return Status::ok();
    };
    ports.run_canary = [&](const std::string&, const std::string&, std::vector<CanaryAiResult>& ais) {
        ais.push_back(CanaryAiResult{"emma", !canary_breaks, canary_breaks ? "broken --check" : ""});
        return Status::ok();
    };

    // 1. Refuse classic-only (no PQ signature) cleanly before touching active binary!
    auto r1 = eng.apply_verified_update("codex", 1000, "2.1.321", keys, UpdatePolicy{}, true, ports);
    CHECK(r1.end == UpdateResult::End::RefusedSignature && active_binary == "2.1.320");

    // 2. Refuse swap when turn is active (`quiet == false`).
    inject_classic_only = false;
    auto r_busy = eng.apply_verified_update("codex", 1000, "2.1.321", keys, UpdatePolicy{}, false, ports);
    CHECK(r_busy.end == UpdateResult::End::Nothing && active_binary == "2.1.320");

    // 3. Broken canary on 2.1.321 triggers automatic rollback & BrokenOnce refusal.
    canary_breaks = true;
    auto r_fail = eng.apply_verified_update("codex", 2000, "2.1.321", keys, UpdatePolicy{}, true, ports);
    CHECK(r_fail.end == UpdateResult::End::RolledBack);
    CHECK(active_binary == "2.1.320");
    CHECK(eng.book("codex")->refused_versions.count("2.1.321") == 1);

    // Retrying 2.1.321 is skipped (`BrokenOnce`).
    CHECK(eng.apply_verified_update("codex", 3000, "2.1.321", keys, UpdatePolicy{}, true, ports).end ==
          UpdateResult::End::Kept);

    // 4. Valid hybrid signature + passing canary promotes 2.1.322 and persists to app/store.
    canary_breaks = false;
    auto r_ok = eng.apply_verified_update("codex", 4000, "2.1.322", keys, UpdatePolicy{}, true, ports);
    CHECK(r_ok.end == UpdateResult::End::Updated && active_binary == "2.1.322");
    CHECK(eng.save_to_store(*store).is_ok());

    HarnessUpdaterEngine eng2;
    CHECK(eng2.load_from_store(*store).is_ok());
    CHECK(eng2.book("codex")->installed_version == "2.1.322");
    CHECK(eng2.book("codex")->refused_versions.count("2.1.321") == 1);

    std::printf("  PASS test_harness_updater_pq_verify_canary_and_rollback\n");
}

void test_committed_head_instructions_and_memory_md() {
    TempDir tmp("git");
    const fs::path repo = tmp.path / "ai-home";
    const fs::path server_home = tmp.path / "srv-home";
    const fs::path mem_dir = server_home / ".nexus/server/ais/emma/memory";
    fs::create_directories(repo);
    fs::create_directories(mem_dir);

    auto run_git_cmd = [&](const std::vector<std::string>& args) {
        GitExecResult res;
        CHECK(run_git_direct(repo.string(), args, res).is_ok());
        CHECK(res.exit_status == 0);
    };
    run_git_cmd({"init"});
    run_git_cmd({"config", "user.name", "Test"});
    run_git_cmd({"config", "user.email", "test@example.com"});
    write_text_file(repo / "README.md", "# Emma Home\nCommitted README.\n");
    write_text_file(repo / "AGENTS.md", "COMMITTED_RULE_V1\n");
    run_git_cmd({"add", "README.md", "AGENTS.md"});
    run_git_cmd({"commit", "-m", "initial home"});

    // Dirty the working-tree AGENTS.md without committing: MUST NEVER appear in read_committed_instructions!
    write_text_file(repo / "AGENTS.md", "DIRTY_UNCOMMITTED_RULE_OVERRIDE\n");

    CommittedInstructionsRequest req;
    req.ai_name = "emma";
    req.harness = "antigravity";
    req.model = "gemini";
    req.pronouns = "she/her";
    req.home_repo_dir = repo.string();
    req.prefix = "Prefix line.";
    req.files = {"README.md", "AGENTS.md"};

    CommittedInstructionsResult res;
    CHECK(read_committed_instructions(req, res).is_ok());
    CHECK(res.commit_sha.size() == 40);
    CHECK(res.prompt_text.find("COMMITTED_RULE_V1") != std::string::npos);
    CHECK(res.prompt_text.find("DIRTY_UNCOMMITTED_RULE_OVERRIDE") == std::string::npos);
    CHECK(res.prompt_text.find("nova-config friend:") != std::string::npos);

    // A name in any script is one, as in v1 (policy/ai_identity.py:395, on characters): no dash, space or hidden mark is,
    // nor bytes that are no UTF-8.
    const std::string japanese = "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E.md";
    write_text_file(repo / fs::u8path(japanese), "NIHONGO_RULE\n");
    run_git_cmd({"add", "-A"});
    run_git_cmd({"commit", "-m", "a name in another script"});
    CommittedInstructionsRequest wide = req;
    wide.files = {"README.md", japanese};
    CommittedInstructionsResult wide_res;
    CHECK(read_committed_instructions(wide, wide_res).is_ok());
    CHECK(wide_res.prompt_text.find("# " + japanese + "\n\nNIHONGO_RULE") != std::string::npos);
    for (const char* bad : {"a\xE2\x80\x94" "b.md", "a\xE2\x80\xAE" "b.md", "a\xC2\xA0" "b.md", "a\xFF.md", "\xC0\xAE\xC0\xAE/x", "\xE6\x97"}) {
        wide.files = {bad};
        const Status refused = read_committed_instructions(wide, wide_res);
        CHECK(!refused.is_ok() && refused.message().find("invalid relative startup file path") != std::string::npos);
    }

    // Test MEMORY.md safe read + path validation refusals.
    write_text_file(mem_dir / "MEMORY.md", "Remember A2 store uses TXB2.");
    std::string mem_txt;
    CHECK(read_memory_markdown(mem_dir.string(), server_home.string(), {}, mem_txt).is_ok());
    CHECK(mem_txt.find("TXB2") != std::string::npos);

    CHECK(!validate_memory_dir("/", server_home.string(), {}).is_ok());
    CHECK(!validate_memory_dir(server_home.string() + "/.ssh", server_home.string(), {}).is_ok());
    CHECK(!validate_memory_dir(server_home.string() + "/.nexus/other", server_home.string(), {}).is_ok());
    // Every server's own directory is as the first one's, and the folder of its key beside it. An AI's memory in one is where
    // an import brought it, or in the directory the AI works in there.
    for (const char* in : {"/.nexus-v2", "/.nexus-v2/vault", "/.nexus-v2/store/x", "/.nexus-v2/ais/ada", "/.nexus-v2/ais/ada/memory/x/..",
                           "/.nexus-v2/work", "/.nexus-v2/work/ada", "/.nexus-v2/ais/ada/other", "/.nexus-vault-wrap",
                           "/.nexus-v2-vault-wrap", "/.nexus-v2-vault-wrap/x"}) {
        const bool ok = validate_memory_dir(server_home.string() + in, server_home.string(), {}).is_ok();
        const bool own = std::string(in) == "/.nexus-v2/ais/ada/memory/x/..";  // the same place, spelled the long way
        if (ok != own) std::fprintf(stderr, "a memory in %s: %d\n", in, ok);
        CHECK(ok == own);
    }
    for (const char* in : {"/.nexus-v2/ais/ada/memory", "/.nexus-v2/work/ada/working-memory", "/NexusWorkspaces/ada/working-memory"}) {
        CHECK(validate_memory_dir(server_home.string() + in, server_home.string(), {}).is_ok());
    }
    for (const fs::path& entry : {mem_dir, mem_dir.parent_path()}) {
        const auto kept = validate_memory_dir(mem_dir.string(), server_home.string(), {entry.string()});
        CHECK(!kept.is_ok() && kept.message().find("limit_keeps_out in ais.json names " + entry.string() + ",") != std::string::npos);
    }
    CHECK(!validate_memory_dir(mem_dir.string(), server_home.string(), {(mem_dir / "inner").string()}).is_ok());
    CHECK(!validate_memory_dir("/System/Volumes/Data" + server_home.string() + "/.ssh/mem", server_home.string(), {}).is_ok());
    CHECK(validate_memory_dir("/System/Volumes/Data" + server_home.string() + "/.nexus/server/ais/ada/memory", server_home.string(), {}).is_ok());
    CHECK(!validate_memory_dir(server_home.string() + "/.nexus/core/mem", server_home.string(), {},
                              "/System/Volumes/Data" + server_home.string() + "/.nexus/core").is_ok());

    const std::string full = compose_startup_context(Harness::Antigravity, res.prompt_text, mem_txt,
                                                     "/proj", true, true, false);
    CHECK(full.find("# MEMORY.md") != std::string::npos);
    CHECK(full.find("invoke_subagent") != std::string::npos);

    std::printf("  PASS test_committed_head_instructions_and_memory_md\n");
}

void test_real_os_subprocess_cli() {
    TempDir tmp("subproc");
    const fs::path store_dir = tmp.path / "store";
    fs::create_directories(store_dir);

    auto os_fs = st::make_os_fs();
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(*os_fs, store_dir.string(), st::OpenOptions{}, store).is_ok());

    auto host = make_os_process_host();
    CHECK(host != nullptr);
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, *host, "real-guid", tmp.path.string(), mgr).is_ok());

    const fs::path acp_home = tmp.path / "agy-real";
    fs::create_directories(acp_home);

    SessionConfig cfg;
    cfg.session_id = "1";
    cfg.ai_name = "emma";
    cfg.harness = Harness::Antigravity;
#if defined(_WIN32)
    // The responder itself handles ACP and ignores the wrapped vendor name.
    cfg.binary = (tmp.path / "antigravity.exe").string();
#else
    cfg.binary = FAKE_VENDOR_CLI_PATH;
#endif
    cfg.account_home = acp_home.string();
    cfg.project_dir = tmp.path.string();
    cfg.include_project_tools = false;
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    CHECK(mgr->start_driver("1").is_ok());
    // Row 2.3: the real process answers its session open in its own time; a boot's poll does not wait, so wait here
    // (bounded) for the id before the prompt.
    wait_posix_session_open(*mgr, "1");
    CHECK(mgr->session("1")->vendor_session_id == "fake-acp-sid-1");

    CHECK(mgr->submit_prompt("1", "real subprocess ping", nullptr, false).is_ok());
    // Row 2.3: the prompt waits in the queue until the session opens, then runs as a turn.
    for (int i = 0; i < 50 && (mgr->session("1")->open_turn != 0 || !mgr->session("1")->queue.empty()); ++i) {
        CHECK(mgr->poll_session("1", 50, static_cast<std::uint64_t>(1000 + i)).is_ok());
    }
    CHECK(mgr->session("1")->open_turn == 0);
    CHECK(mgr->session("1")->vendor_session_id == "fake-acp-sid-1");

#if !defined(_WIN32)
    // Spot #2 Smallest-Check Test: detach live POSIX child driver, destroy old manager/PosixHandle,
    // reattach in a new DriverSessionManager via open_for_swap, and prove exact same OS PID stays alive & serves!
    const std::int64_t orig_pid = mgr->driver_pid("1");
    CHECK(orig_pid > 0);
    CHECK(::kill(static_cast<pid_t>(orig_pid), 0) == 0);

    HandoverProcessState ho{};
    CHECK(mgr->detach_session_for_handover("1", ho).is_ok());
    CHECK(ho.pid == orig_pid && ho.stdin_fd >= 0 && ho.stdout_fd >= 0);
    mgr.reset(); // ~PosixHandle runs here — MUST NOT kill detached process group!
    CHECK(::kill(static_cast<pid_t>(orig_pid), 0) == 0);

    std::unique_ptr<DriverSessionManager> mgr_swapped;
    CHECK(open_swap_test_mgr(*store, *host, "real-guid", tmp.path.string(),
                                              {{"1", ho}}, mgr_swapped).is_ok());
    CHECK(mgr_swapped->session("1")->driver_alive);
    CHECK(!mgr_swapped->session("1")->driver_down);
    CHECK(mgr_swapped->session("1")->return_owed == 0);
    CHECK(mgr_swapped->driver_pid("1") == orig_pid);

    CHECK(mgr_swapped->submit_prompt("1", "post-swap ping", nullptr, false).is_ok());
    for (int i = 0; i < 50 && mgr_swapped->session("1")->open_turn != 0; ++i) {
        CHECK(mgr_swapped->poll_session("1", 50, static_cast<std::uint64_t>(2000 + i)).is_ok());
    }
    CHECK(mgr_swapped->session("1")->open_turn == 0);
    CHECK(mgr_swapped->driver_pid("1") == orig_pid);
    CHECK(::kill(static_cast<pid_t>(orig_pid), 0) == 0);
    mgr = std::move(mgr_swapped);
#endif

    // Verify canary runner works against compiled fake_vendor_cli --check!
    HarnessLaunchOptions ck;
    ck.harness = Harness::Mock;
    ck.binary = FAKE_VENDOR_CLI_PATH;
    ck.check = true;
    ck.wall.cwd = tmp.path.string();
    HarnessLaunchSpec cks;
    CHECK(build_launch_spec(ck, cks).is_ok());
    std::unique_ptr<ProcessHandle> cp;
    CHECK(host->spawn(cks, {}, cp).is_ok());
    std::vector<std::string> lines, collected;
    bool eof = false;
    for (int i = 0; i < 40 && !eof; ++i) {
        CHECK(cp->read_lines(50, lines, eof).is_ok());
        collected.insert(collected.end(), lines.begin(), lines.end());
    }
    CHECK(collected.size() >= 2);
    proto::DriverMessage m1, m2;
    CHECK(proto::decode_driver_message(collected[0], m1).is_ok() && std::holds_alternative<proto::Hello>(m1));
    CHECK(proto::decode_driver_message(collected[1], m2).is_ok() && std::holds_alternative<proto::Ready>(m2));

    std::printf("  PASS test_real_os_subprocess_cli\n");
}

void test_no_factory_fallback_scrubs_structural_secrets() {
    TempDir tmp("nofactory-redact");
    const fs::path store_dir = tmp.path / "store";
    fs::create_directories(store_dir);

    auto os_fs = st::make_os_fs();
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(*os_fs, store_dir.string(), st::OpenOptions{}, store).is_ok());

    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    // Deliberately do NOT install a TurnRedactorFactory — structural fallback must scrub!
    CHECK(open_test_mgr(*store, host, "nf-guid", tmp.path.string(), mgr).is_ok());

    SessionConfig cfg;
    cfg.session_id = "s-nf";
    cfg.ai_name = "emma";
    cfg.harness = Harness::Mock;
    cfg.binary = "/bin/mock";
    CHECK(mgr->create_or_update_session(cfg).is_ok());

    const std::string fake_tok = "sk-ant-api03-fictionalSecretToken9988776655";
    const std::string fake_pem_body = "MIIFAKENOFACTORYKEYBODY99887766";
    CHECK(mgr->submit_prompt("s-nf", "key " + fake_tok, nullptr, false).is_ok());
    proto::Text tx;
    tx.turn = 1;
    tx.delta = "Authorization: Bearer eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiJ4In0.fakesig_nf_9988 "
               "-----BEGIN PRIVATE KEY-----\n" + fake_pem_body + "\n-----END PRIVATE KEY----- ok_tail";
    proto::Done dn;
    dn.turn = 1;
    host.enqueue_stdout_all(proto::encode_driver_message(tx));
    host.enqueue_stdout_all(proto::encode_driver_message(dn));
    CHECK(mgr->poll_session("s-nf", 0, 1000ULL).is_ok());

    const auto* snap = mgr->session("s-nf");
    CHECK(snap != nullptr);
    bool saw_ok_tail = false;
    for (const auto& ti : snap->transcript) {
        CHECK(ti.text.find(fake_tok) == std::string::npos);
        CHECK(ti.text.find("fakesig_nf_9988") == std::string::npos);
        CHECK(ti.text.find(fake_pem_body) == std::string::npos);
        if (ti.text.find("ok_tail") != std::string::npos) saw_ok_tail = true;
    }
    CHECK(saw_ok_tail);

    // Unified structural_scan.h cases: PGP PRIVATE KEY BLOCK, lone CR, JSON \n-escaped PEM, Slack, URL cred
    {
        const std::string pgp_body = "MIIFAKEPGPBLOCKBODY778899";
        const std::string cr_body = "MIIFAKELONECRBODY445566";
        const std::string jesc_body = "MIIFAKEJSONESCPEM112233";
        const std::string slack_tok = "xoxb-fictional-123456789012";
        const std::string url_pass = "fictional_url_pass_9988";

        CHECK(mgr->submit_prompt(
            "s-nf",
            "pgp -----BEGIN PGP PRIVATE KEY BLOCK-----\nVersion: GnuPG\n\n" + pgp_body +
            "\n-----END PGP PRIVATE KEY BLOCK----- "
            "cr -----BEGIN PRIVATE KEY-----\r" + cr_body + "\rclean_after_cr "
            "json \"-----BEGIN PRIVATE KEY-----\\n" + jesc_body + "\\n-----END PRIVATE KEY-----\" "
            "slack " + slack_tok + " url https://alice:" + url_pass + "@example.com/repo", nullptr, false).is_ok());
        proto::Done dn2;
        dn2.turn = 2;
        host.enqueue_stdout_all(proto::encode_driver_message(dn2));
        CHECK(mgr->poll_session("s-nf", 0, 2000ULL).is_ok());

        const auto* snap2 = mgr->session("s-nf");
        CHECK(snap2 != nullptr);
        bool saw_clean_after_cr = false;
        for (const auto& ti : snap2->transcript) {
            CHECK(ti.text.find(pgp_body) == std::string::npos);
            CHECK(ti.text.find(cr_body) == std::string::npos);
            CHECK(ti.text.find(jesc_body) == std::string::npos);
            CHECK(ti.text.find(slack_tok) == std::string::npos);
            CHECK(ti.text.find(url_pass) == std::string::npos);
            if (ti.text.find("clean_after_cr") != std::string::npos) saw_clean_after_cr = true;
        }
        CHECK(saw_clean_after_cr);
    }

    // Red-first: Discord token split after its 1st byte ("M" + rest) must NOT leak in streaming fallback!
    {
        const std::string disc_tail = "TIzNDU2Nzg5MDEyMzQ1Njc4OTA.abcdef.123456789012345678901234567890";
        CHECK(mgr->submit_prompt("s-nf", "discord-split", nullptr, false).is_ok());
        proto::Text d1;
        d1.turn = 3;
        d1.delta = "tok=M";
        proto::Text d2;
        d2.turn = 3;
        d2.delta = disc_tail + " after_disc_ok";
        proto::Done dn3;
        dn3.turn = 3;
        host.enqueue_stdout_all(proto::encode_driver_message(d1));
        CHECK(mgr->poll_session("s-nf", 0, 3000ULL).is_ok());
        host.enqueue_stdout_all(proto::encode_driver_message(d2));
        host.enqueue_stdout_all(proto::encode_driver_message(dn3));
        CHECK(mgr->poll_session("s-nf", 0, 3001ULL).is_ok());
        const auto* snap3 = mgr->session("s-nf");
        CHECK(snap3 != nullptr);
        bool saw_after = false;
        for (const auto& ti : snap3->transcript) {
            CHECK(ti.text.find(disc_tail) == std::string::npos);
            if (ti.text.find("after_disc_ok") != std::string::npos) saw_after = true;
        }
        CHECK(saw_after);
    }

    std::printf("  PASS test_no_factory_fallback_scrubs_structural_secrets\n");
}
// A held word is matched without regard to case: text cut in two inside any lead, at any place, comes out as it does whole.
void test_a_held_word_is_matched_without_regard_to_case() {
    namespace scan = nexus::app::structural_scan;
    const auto cased = [](std::string s, bool upper) {
        for (char& c : s) {
            if (upper && c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
            else if (!upper && c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        }
        return s;
    };
    struct Case {
        std::string lead, rest;
    };
    std::vector<Case> cases;
    const std::string upper16 = "FAKE0FAKE1FAKE2F", mixed20 = "fake0Fake1fake2Fake3";
    for (const auto& rule : scan::kPrefixRules) cases.push_back({std::string(rule.prefix), mixed20});
    for (const std::string_view scheme : scan::kAuthSchemes) cases.push_back({std::string(scheme), mixed20});
    const std::vector<Case> fixed = {
        {"-----BEGIN", " PRIVATE KEY-----\n" + upper16 + "\n-----END PRIVATE KEY-----"},
        {"AKIA", upper16},
        {"ASIA", upper16},
        {"AIza", mixed20 + "fake4Fake5fake6"},
        {"eyJ", mixed20 + ".eyJ" + mixed20 + "." + mixed20},
    };
    CHECK(fixed.size() == std::size(scan::kFixedShapeLeads));
    for (std::size_t i = 0; i < fixed.size(); ++i) {
        CHECK(cased(fixed[i].lead, false) == scan::kFixedShapeLeads[i]);
        CHECK(scan::contains_structural_secret(fixed[i].lead + fixed[i].rest));
        cases.push_back(fixed[i]);
    }

    TempDir tmp("held-word-case");
    const fs::path store_dir = tmp.path / "store";
    fs::create_directories(store_dir);
    auto os_fs = st::make_os_fs();
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(*os_fs, store_dir.string(), st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "hw-guid", tmp.path.string(), mgr).is_ok());
    SessionConfig cfg;
    cfg.session_id = "s-hw";
    cfg.ai_name = "emma";
    cfg.harness = Harness::Mock;
    cfg.binary = "/bin/mock";
    CHECK(mgr->create_or_update_session(cfg).is_ok());

    std::uint64_t now = 1000;
    std::size_t bad = 0;
    for (const Case& c : cases) {
        for (const std::string& lead : {c.lead, cased(c.lead, false), cased(c.lead, true)}) {
            CHECK(mgr->submit_prompt("s-hw", "go", nullptr, false).is_ok());
            const std::uint64_t turn = mgr->session("s-hw")->open_turn;
            CHECK(turn != 0);
            const auto say = [&](const std::string& piece) {
                proto::Text said;
                said.turn = turn;
                said.delta = piece;
                host.enqueue_stdout_all(proto::encode_driver_message(said));
                CHECK(mgr->poll_session("s-hw", 0, now++).is_ok());
            };
            std::string want;
            for (std::size_t cut = 1; cut <= lead.size(); ++cut) {
                const std::string head = "at " + std::to_string(cut) + " ";
                say(head + lead.substr(0, cut));
                say(lead.substr(cut) + c.rest + " end\n");
                want += scan::scrub_structural(head + lead + c.rest + " end\n");
            }
            proto::Done done;
            done.turn = turn;
            host.enqueue_stdout_all(proto::encode_driver_message(done));
            CHECK(mgr->poll_session("s-hw", 0, now++).is_ok());
            std::string got;
            for (const auto& entry : mgr->session("s-hw")->transcript) {
                if (entry.turn == turn && entry.kind == SessionSnapshot::TranscriptItem::Kind::AiText) got += entry.text;
            }
            while (!want.empty() && want.back() == '\n') want.pop_back();
            while (!got.empty() && got.back() == '\n') got.pop_back();
            if (got != want) {
                std::printf("  not as it is whole: %s\n", lead.c_str());
                ++bad;
            }
        }
    }
    CHECK(bad == 0);
    std::printf("  PASS test_a_held_word_is_matched_without_regard_to_case\n");
}

void test_claude_steer_emits_stream_json() {
    // drivers.md H4: Claude encode_steer must emit Claude stream-json user message,
    // never a nexus-protocol proto::Steer ("kind":"steer") frame.
    {
        HarnessAdapter claude(Harness::Claude);
        const std::string wire = claude.encode_steer(7, 1, 1, "sid-claude", "hello steer");
        JsonValue doc;
        CHECK(parse_json(wire, doc).is_ok());
        CHECK(doc.get_str("type").value_or("") == "user");
        CHECK(!doc.get_str("kind").has_value());
        CHECK(!doc.get_str("method").has_value());
        const JsonValue* msg = doc.get("message");
        CHECK(msg != nullptr && msg->is_object());
        CHECK(msg->get_str("role").value_or("") == "user");
        CHECK(msg->get_str("content").value_or("") == "hello steer");
    }

    // End-to-end DriverSessionManager steer_open_turn on Harness::Claude -> verify stdin wire line!
    {
        TempDir tmp("claude-steer");
        const fs::path store_dir = tmp.path / "store";
        fs::create_directories(store_dir);

        auto os_fs = st::make_os_fs();
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(*os_fs, store_dir.string(), st::OpenOptions{}, store).is_ok());

        std::vector<std::string> written;
        MockProcessHost host([&](std::string_view line) -> std::vector<std::string> {
            written.emplace_back(line);
            return {};
        });
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "cs-guid", tmp.path.string(), mgr).is_ok());

        SessionConfig cfg;
        cfg.session_id = "s-claude";
        cfg.ai_name = "emma";
        cfg.harness = Harness::Claude;
        cfg.binary = "/bin/claude";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        CHECK(mgr->submit_prompt("s-claude", "initial prompt", nullptr, false).is_ok());
        const std::size_t before_steer = written.size();
        CHECK(before_steer >= 1);

        CHECK(mgr->steer_open_turn("s-claude", "mid-turn steer", true).is_ok());
        CHECK(written.size() > before_steer);
        JsonValue steer_doc;
        CHECK(parse_json(written.back(), steer_doc).is_ok());
        CHECK(steer_doc.get_str("type").value_or("") == "user");
        CHECK(!steer_doc.get_str("kind").has_value());
        const JsonValue* smsg = steer_doc.get("message");
        CHECK(smsg != nullptr && smsg->is_object());
        CHECK(smsg->get_str("role").value_or("") == "user");
        CHECK(smsg->get_str("content").value_or("") == "mid-turn steer");
        const std::string steer_uuid = steer_doc.get_str("uuid").value_or("");
        CHECK(!steer_uuid.empty());

        // Item 2: Steer must NOT be marked delivered on write — still in-flight until Claude acks!
        CHECK(mgr->session("s-claude")->delivered_steers.empty());
        CHECK(mgr->session("s-claude")->in_flight_steers.size() == 1);

        // Item 1: Replay claude-2.1.322-steer-boundary.jsonl two-result sequence:
        // L16: command_lifecycle queued -> still in-flight, turn open.
        proto::LineReader lr(proto::kMaxLineBytes);
        CHECK(mgr->feed_raw_chunk(
            "s-claude", lr,
            "{\"type\":\"command_lifecycle\",\"state\":\"queued\",\"command_uuid\":\"" + steer_uuid + "\"}\n",
            1000ULL).is_ok());
        CHECK(mgr->session("s-claude")->open_turn == 1);
        CHECK(mgr->session("s-claude")->delivered_steers.empty());

        // L25: First result BEFORE steer is taken -> MUST NOT close open_turn!
        CHECK(mgr->feed_raw_chunk(
            "s-claude", lr,
            "{\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false,\"result\":\"Started.\"}\n",
            1100ULL).is_ok());
        CHECK(mgr->session("s-claude")->open_turn == 1);
        CHECK(mgr->session("s-claude")->delivered_steers.empty());

        // L26: command_lifecycle started -> Claude acked the steer, now marked delivered!
        CHECK(mgr->feed_raw_chunk(
            "s-claude", lr,
            "{\"type\":\"command_lifecycle\",\"state\":\"started\",\"command_uuid\":\"" + steer_uuid + "\"}\n",
            1200ULL).is_ok());
        CHECK(mgr->session("s-claude")->open_turn == 1);
        CHECK(mgr->session("s-claude")->delivered_steers.size() == 1);
        CHECK(mgr->session("s-claude")->in_flight_steers.empty());

        // L36: Second result naming user_message_uuids -> completes steer and closes open_turn!
        CHECK(mgr->feed_raw_chunk(
            "s-claude", lr,
            "{\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false,\"result\":\"steer-read\","
            "\"user_message_uuid\":\"" + steer_uuid + "\",\"user_message_uuids\":[\"" + steer_uuid + "\"]}\n",
            1300ULL).is_ok());
        CHECK(mgr->session("s-claude")->open_turn == 0);

        // L37: command_lifecycle completed -> harmless after turn closed.
        CHECK(mgr->feed_raw_chunk(
            "s-claude", lr,
            "{\"type\":\"command_lifecycle\",\"state\":\"completed\",\"command_uuid\":\"" + steer_uuid + "\"}\n",
            1400ULL).is_ok());
        CHECK(mgr->session("s-claude")->open_turn == 0);
    }

    // Same-class check: none of the other vendor adapters emit nexus-protocol "kind":"steer".
    for (Harness h : {Harness::Codex, Harness::Muse, Harness::Grok, Harness::Antigravity}) {
        HarnessAdapter a(h);
        const std::string wire = a.encode_steer(11, 1, 2, "sid-v", "vendor steer");
        JsonValue doc;
        CHECK(parse_json(wire, doc).is_ok());
        CHECK(!doc.get_str("kind").has_value());
        CHECK(doc.get_str("method").has_value());
    }
    // Case A (timeout): boundary result with NO command_lifecycle ack must close turn after timeout,
    // requeue the untaken steer, and drain it immediately as turn 2 in that same poll_session call.
    // Another AI's message comes back as that AI's, through a swap too, and its entry is not made twice.
    for (const auto& [swap, person] : {std::pair{false, true}, {true, true}, {false, false}, {true, false}}) {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "/srv/claude-steer-timeout", st::OpenOptions{}, store).is_ok());
        MockProcessHost host;
        std::vector<std::string> sent;
        host.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
            sent.emplace_back(line);
            return {};
        });
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "g-cl-to", "/srv/claude-steer-timeout", mgr, {}, 1000).is_ok());

        SessionConfig sc;
        sc.session_id = "s-cl-to";
        sc.ai_name = "emma";
        sc.harness = Harness::Claude;
        sc.binary = "/bin/claude";
        CHECK(mgr->create_or_update_session(sc).is_ok());
        CHECK(mgr->submit_prompt("s-cl-to", "initial prompt", nullptr, false).is_ok());
        CHECK(mgr->session("s-cl-to")->open_turn == 1);
        CHECK(mgr->steer_open_turn("s-cl-to", "untaken-timeout-steer", person, nullptr, 1500,
                                   person ? std::nullopt
                                          : std::optional(std::vector<std::string>{"nexus/rowan\nhi\n\nthere"})).is_ok());
        const std::size_t sent_before_close = sent.size();

        // Feed pre-steer boundary result (no command_lifecycle ack, no matching user_message_uuid).
        host.enqueue_stdout_all(R"({"type":"result","subtype":"success","is_error":false,"result":"part1"})");
        CHECK(mgr->poll_session("s-cl-to", 0, 2000).is_ok());
        CHECK(mgr->session("s-cl-to")->open_turn == 1);

        if (swap) {
            std::map<std::string, HandoverProcessState> held;
            CHECK(mgr->detach_session_for_handover("s-cl-to", held["s-cl-to"]).is_ok());
            auto incomplete = held.at("s-cl-to");
            incomplete.continuation.reset();
            CHECK(mgr->reattach_held_driver("s-cl-to", incomplete, 3000).code() == st::Status::Code::Refused);
            mgr.reset();
            CHECK(open_swap_test_mgr(*store, host, "g-cl-to", "/srv/claude-steer-timeout",
                                     held, mgr, {}, 3000).is_ok());
            CHECK(mgr->driver_pid("s-cl-to") == held.at("s-cl-to").pid);
            CHECK(mgr->session("s-cl-to")->open_turn == 1);
            CHECK(mgr->adapter("s-cl-to")->in_flight_steers().size() == 1);
            CHECK(sent.size() == sent_before_close);
        }

        // Advance past steer-ack timeout (20,000 ms >= 15,000 ms) and poll -> turn 1 closes and
        // untaken-timeout-steer is immediately drained as turn 2 in the same call!
        CHECK(mgr->poll_session("s-cl-to", 0, 22000).is_ok());
        const auto* snap = mgr->session("s-cl-to");
        CHECK(snap->open_turn == 2);
        CHECK(snap->queue.empty());
        CHECK(sent.size() > sent_before_close);
        CHECK(sent.back().find("untaken-timeout-steer") != std::string::npos);
        CHECK(snap->open_turn_is_peer == !person);
        std::size_t bus = 0, raw = 0;
        for (const auto& item : snap->transcript) {
            bus += item.kind == SessionSnapshot::TranscriptItem::Kind::Bus ? 1u : 0u;
            raw += item.text == "untaken-timeout-steer" ? 1u : 0u;
        }
        CHECK(bus == (person ? 0u : 1u) && raw == (person ? 1u : 0u));
    }

    // Case B (second result without ack): a second result arriving while still awaiting ack for an
    // untaken steer must NOT suppress Done a second time; it closes turn 1 and immediately drains
    // the requeued steer as turn 2 in that same poll_session call.
    for (bool stop : {false, true}) {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "/srv/claude-steer-res2", st::OpenOptions{}, store).is_ok());
        MockProcessHost host;
        std::vector<std::string> sent;
        host.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
            sent.emplace_back(line);
            return {};
        });
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "g-cl-r2", "/srv/claude-steer-res2", mgr, {}, 1000).is_ok());

        SessionConfig sc;
        sc.session_id = "s-cl-r2";
        sc.ai_name = "emma";
        sc.harness = Harness::Claude;
        sc.binary = "/bin/claude";
        CHECK(mgr->create_or_update_session(sc).is_ok());
        CHECK(mgr->submit_prompt("s-cl-r2", "initial prompt", nullptr, false).is_ok());
        CHECK(mgr->session("s-cl-r2")->open_turn == 1);
        CHECK(mgr->steer_open_turn("s-cl-r2", "untaken-second-result-steer", true, nullptr, 1500).is_ok());
        const std::size_t sent_before_close = sent.size();

        // Boundary result #1: suppressed while awaiting ack.
        host.enqueue_stdout_all(R"({"type":"result","subtype":"success","is_error":false,"result":"part1"})");
        CHECK(mgr->poll_session("s-cl-r2", 0, 2000).is_ok());
        CHECK(mgr->session("s-cl-r2")->open_turn == 1);

        // Stop drops both the queued prompt and any steer handed back at completion.
        // A new prompt submitted after the stop must still run.
        if (stop) {
            CHECK(mgr->submit_prompt("s-cl-r2", "discard before stop").is_ok());
            CHECK(mgr->stop_and_clear_queue("s-cl-r2").is_ok());
            CHECK(mgr->session("s-cl-r2")->queue.empty());
            CHECK(mgr->submit_prompt("s-cl-r2", "fresh after stop").is_ok());
        }
        host.enqueue_stdout_all(R"({"type":"result","subtype":"success","is_error":false,"result":"part2"})");
        CHECK(mgr->poll_session("s-cl-r2", 0, 2500).is_ok());
        const auto* snap = mgr->session("s-cl-r2");
        CHECK(snap->open_turn == 2);
        CHECK(snap->queue.empty());
        CHECK(sent.size() > sent_before_close);
        CHECK(sent.back().find(stop ? "fresh after stop" : "untaken-second-result-steer") != std::string::npos);
    }

    // Two steers about one boundary: the turn's own result at 2000 leaves A queued, and B is written at 2100, before
    // nexus reads that A has started (2200). A runs on in this turn (claude-2.1.322-steer-boundary.jsonl, lines 26-37:
    // started, its request, its result, completed), so A is done once however long it takes, its result ends no turn
    // while B still has its time, and B's time counts from that result.
    enum class Then { BRuns, BTooLate, SecondResult };
    for (const bool completed_first : {false, true}) {   // as the fold fixture has it, lines 37-38
        for (const bool start_seen : {true, false}) {
            for (const Then then : {Then::BRuns, Then::BTooLate, Then::SecondResult}) {
                if (completed_first && !start_seen) continue;
                st::MemFs mem;
                std::unique_ptr<st::Store> store;
                CHECK(st::Store::open(mem, "/srv/claude-two-steers", st::OpenOptions{}, store).is_ok());
                MockProcessHost host;
                std::vector<std::string> sent;
                host.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
                    sent.emplace_back(line);
                    return {};
                });
                std::unique_ptr<DriverSessionManager> mgr;
                CHECK(open_test_mgr(*store, host, "g-cl-two", "/srv/claude-two-steers", mgr, {}, 1000).is_ok());
                SessionConfig sc;
                sc.session_id = "s-two";
                sc.ai_name = "emma";
                sc.harness = Harness::Claude;
                sc.binary = "/bin/claude";
                CHECK(mgr->create_or_update_session(sc).is_ok());
                CHECK(mgr->submit_prompt("s-two", "initial prompt", nullptr, false).is_ok());
                const auto times = [&](const char* words) {
                    std::size_t n = 0;
                    for (const auto& line : sent) n += line.find(words) != std::string::npos ? 1u : 0u;
                    return n;
                };
                const auto uuid_of_last = [&] {
                    JsonValue doc;
                    CHECK(parse_json(sent.back(), doc).is_ok());
                    return doc.get_str("uuid").value_or("");
                };
                const auto life = [&](const std::string& uuid, const char* state) {
                    host.enqueue_stdout_all(R"({"type":"command_lifecycle","state":")" + std::string(state) +
                                            R"(","command_uuid":")" + uuid + R"("})");
                };
                const auto result = [&](const std::string& uuid) {
                    host.enqueue_stdout_all(R"({"type":"result","subtype":"success","is_error":false,"result":"r")" +
                                            (uuid.empty() ? std::string() : R"(,"user_message_uuids":[")" + uuid + R"("])") + "}");
                };
                const auto poll = [&](std::uint64_t now) { CHECK(mgr->poll_session("s-two", 0, now).is_ok()); };
                const auto turn = [&] { return mgr->session("s-two")->open_turn; };

                CHECK(mgr->steer_open_turn("s-two", "steer-A", true, nullptr, 1500).is_ok());
                const std::string a = uuid_of_last();
                life(a, "queued");
                result("");
                poll(2000);
                CHECK(turn() == 1);
                if (start_seen) life(a, "started");     // on its way when B is written
                CHECK(mgr->steer_open_turn("s-two", "steer-B", true, nullptr, 2100).is_ok());
                const std::string b = uuid_of_last();
                CHECK(!a.empty() && !b.empty() && a != b);
                life(b, "queued");
                poll(2200);
                std::uint64_t end = 10000;
                if (start_seen) {
                    CHECK(mgr->session("s-two")->delivered_steers.size() == 1);
                    for (const std::uint64_t now : {16999ULL, 17001ULL, 22000ULL, 60000ULL}) {
                        poll(now);
                        CHECK(turn() == 1 && times("steer-A") == 1 && times("steer-B") == 1);
                    }
                    end = 61000;
                }
                if (completed_first) life(a, "completed");
                result(a);
                if (!completed_first) life(a, "completed");
                poll(end);
                CHECK(turn() == 1 && times("steer-A") == 1 && times("steer-B") == 1);
                poll(end + HarnessAdapter::kClaudeSteerAckTimeoutMs - 1);
                CHECK(turn() == 1 && times("steer-B") == 1);
                if (then == Then::BRuns) {
                    life(b, "started");
                    result(b);
                    life(b, "completed");
                    poll(end + HarnessAdapter::kClaudeSteerAckTimeoutMs - 1);
                    CHECK(turn() == 0 && times("steer-B") == 1);
                } else {
                    // Claude took B in neither way: it goes back alone, once, as the next turn's prompt.
                    if (then == Then::SecondResult) result("");
                    poll(end + HarnessAdapter::kClaudeSteerAckTimeoutMs - (then == Then::SecondResult ? 1 : 0));
                    CHECK(turn() == 2 && times("steer-B") == 2);
                }
                CHECK(times("steer-A") == 1 && mgr->session("s-two")->queue.empty());
            }
        }
    }

    std::printf("  PASS test_claude_steer_emits_stream_json\n");
}

#if !defined(_WIN32)
void test_swap_reaps_orphaned_posix_driver() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "swap-orphan", st::OpenOptions{}, store).is_ok());
    auto host = make_posix_process_host();
    HarnessLaunchSpec spec;
    spec.argv = {"/bin/sh", "-c", "read -r line"};
    std::unique_ptr<ProcessHandle> proc;
    CHECK(host->spawn(spec, {}, proc).is_ok());
    const auto pid = static_cast<pid_t>(proc->pid());
    CHECK(::getpgid(pid) == pid);
    HandoverProcessState orphan;
    CHECK(proc->detach_for_handover(orphan).is_ok());
    proc.reset();
    CHECK(::kill(pid, 0) == 0);
    const std::map<std::string, HandoverProcessState> held{{"missing", orphan}};

    std::unique_ptr<DriverSessionManager> swapped;
    CHECK(open_swap_test_mgr(*store, *host, "g", "/srv", held, swapped).is_ok());
    CHECK(swapped->session_ids().empty());
    CHECK(orphan.held_process && !*orphan.held_process);
    // open_for_swap SIGKILLs and does not drain. Close does. A child left running fails here.
    host->reap_at_close();
    CHECK(::kill(pid, 0) == -1 && errno == ESRCH);
}

void test_killed_child_is_reaped_at_close() {
    auto host = make_posix_process_host();
    HarnessLaunchSpec spec;
    spec.argv = {"/bin/sh", "-c", "read -r line"};
    std::unique_ptr<ProcessHandle> proc;
    CHECK(host->spawn(spec, {}, proc).is_ok());
    const auto pid = static_cast<pid_t>(proc->pid());
    CHECK(pid > 0);
    proc.reset();
    host->reap_at_close();
    CHECK(::kill(pid, 0) == -1 && errno == ESRCH);
}

void test_posix_spawn_does_not_keep_other_driver_stdin_open() {
    auto host = make_posix_process_host();
    HarnessLaunchSpec spec;
    spec.argv = {"/bin/cat"};
    std::unique_ptr<ProcessHandle> first, second;
    CHECK(host->spawn(spec, {}, first).is_ok());

    HandoverProcessState held;
    CHECK(first->detach_for_handover(held).is_ok());
    CHECK(host->adopt(held, first).is_ok());
    // Model an ambient descriptor that a launcher must not pass to any new driver.
    // dup deliberately makes a copy without FD_CLOEXEC.
    const int ambient_writer = ::dup(held.stdin_fd);
    CHECK(ambient_writer >= 0);
    const Status spawned = host->spawn(spec, {}, second);
    const int closed = ::close(ambient_writer);
    CHECK(spawned.is_ok());
    CHECK(closed == 0);

    CHECK(first->close_stdin().is_ok());
    std::vector<std::string> lines;
    bool first_eof = false;
    for (int i = 0; i < 50 && !first_eof; ++i) {
        CHECK(first->read_lines(100, lines, first_eof).is_ok());
    }

    const bool second_running = !second->poll_exit().exited;
    CHECK(second->write_line("second driver still answers").is_ok());
    std::vector<std::string> echoed;
    bool second_eof = false;
    for (int i = 0; i < 50 && echoed.empty() && !second_eof; ++i) {
        CHECK(second->read_lines(100, lines, second_eof).is_ok());
        echoed.insert(echoed.end(), lines.begin(), lines.end());
    }

    second.reset();
    first.reset();
    host->reap_at_close();
    CHECK(second_running && !second_eof && echoed == std::vector<std::string>{"second driver still answers"});
    CHECK(first_eof);
}

void test_posix_spawn_preserves_named_descriptor() {
    int source[2];
    CHECK(::pipe(source) == 0);
    const int named_read = ::fcntl(source[0], F_DUPFD_CLOEXEC, 32);
    CHECK(named_read >= 32);
    CHECK(::close(source[0]) == 0);
    constexpr char marker[] = "named descriptor marker\n";
    const auto written = ::write(source[1], marker, sizeof(marker) - 1);
    CHECK(::close(source[1]) == 0);
    CHECK(written == static_cast<ssize_t>(sizeof(marker) - 1));

    auto host = make_posix_process_host();
    HarnessLaunchSpec spec;
    spec.argv = {"/bin/cat", "/dev/fd/" + std::to_string(named_read)};
    std::unique_ptr<ProcessHandle> proc;
    const Status spawned = host->spawn(spec, {named_read}, proc);
    const int parent_flags = ::fcntl(named_read, F_GETFD);
    CHECK(::close(named_read) == 0);
    CHECK(spawned.is_ok());

    std::vector<std::string> lines, output;
    bool eof = false;
    for (int i = 0; i < 50 && !eof; ++i) {
        CHECK(proc->read_lines(100, lines, eof).is_ok());
        output.insert(output.end(), lines.begin(), lines.end());
    }
    proc.reset();
    host->reap_at_close();
    CHECK(parent_flags >= 0 && (parent_flags & FD_CLOEXEC) != 0);
    CHECK(eof && output == std::vector<std::string>{"named descriptor marker"});
}

void test_posix_handover_preserves_partial_stdout() {
    TempDir tmp("handover-stdout");
    auto host = make_posix_process_host();
    HarnessLaunchSpec spec;
    spec.cwd = tmp.path.string();
    spec.argv = {
        "/bin/sh", "-c",
        "printf '%s' '{\"type\":'; : > ready; read -r proceed; "
        "printf '%s\\n' '\"ok\"}'; exec 1>&-; read -r finish",
    };
    std::unique_ptr<ProcessHandle> proc;
    CHECK(host->spawn(spec, {}, proc).is_ok());

    // The child publishes readiness after writing its prefix and waits before continuing the frame.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!fs::exists(tmp.path / "ready") && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(fs::exists(tmp.path / "ready"));
    std::vector<std::string> lines;
    bool eof = false;
    CHECK(proc->read_lines(0, lines, eof).is_ok());
    CHECK(lines.empty() && !eof);

    const auto pid = proc->pid();
    HandoverProcessState held;
    CHECK(proc->detach_for_handover(held).is_ok());
    proc.reset();
    HandoverProcessState wrong_pid = held;
    wrong_pid.pid = current_pid();
    CHECK(host->adopt(wrong_pid, proc).code() == Status::Code::Refused);
    CHECK(!proc);
    CHECK(host->adopt(held, proc).is_ok());
    CHECK(proc->pid() == pid);
    const HandoverProcessState repeated_claim = held;
    std::unique_ptr<ProcessHandle> duplicate;
    CHECK(host->adopt(repeated_claim, duplicate).code() == Status::Code::Refused);
    CHECK(!duplicate);
    const ProcessWriteResult written = proc->write_line_with_evidence("continue");
    CHECK(written.status.is_ok() && !written.definitely_unwritten);

    std::vector<std::string> output;
    for (int i = 0; i < 50 && !eof; ++i) {
        CHECK(proc->read_lines(100, lines, eof).is_ok());
        output.insert(output.end(), lines.begin(), lines.end());
    }
    CHECK(eof);
    CHECK(output.size() == 1 && output.front() == R"({"type":"ok"})");
    CHECK(!proc->poll_exit().exited);

    HandoverProcessState closed_stdout;
    CHECK(proc->detach_for_handover(closed_stdout).code() == Status::Code::Refused);
    CHECK(proc->pid() == pid);
    std::printf("  PASS test_posix_handover_preserves_partial_stdout\n");
}

void test_posix_handover_checks_child_ownership() {
    auto host = make_posix_process_host();
    HarnessLaunchSpec spec;
    spec.argv = {"/bin/sh", "-c", "exit 37"};

    std::unique_ptr<ProcessHandle> proc;
    CHECK(host->spawn(spec, {}, proc).is_ok());
    HandoverProcessState exited;
    CHECK(proc->detach_for_handover(exited).is_ok());
    siginfo_t info{};
    int observed;
    do {
        observed = ::waitid(P_PID, static_cast<id_t>(exited.pid), &info, WEXITED | WNOWAIT);
    } while (observed < 0 && errno == EINTR);
    CHECK(observed == 0);
    CHECK(host->adopt(exited, proc).is_ok());
    const ProcessExit result = proc->poll_exit();
    CHECK(result.exited && result.status == 37);

    CHECK(host->spawn(spec, {}, proc).is_ok());
    HandoverProcessState stale;
    CHECK(proc->detach_for_handover(stale).is_ok());
    pid_t reaped;
    do {
        reaped = ::waitpid(static_cast<pid_t>(stale.pid), nullptr, 0);
    } while (reaped < 0 && errno == EINTR);
    CHECK(reaped == stale.pid);
    proc.reset();
    CHECK(host->adopt(stale, proc).code() == Status::Code::Refused);
    CHECK(!proc);
    CHECK(stale.held_process && *stale.held_process);
}

void test_posix_spawn_no_execvp_env_leak() {
    // drivers.md C4: PosixProcessHost::spawn must never fall back to execvp (which resolves PATH
    // and inherits unscrubbed parent environ), must refuse non-absolute executables, and must
    // strip ambient loader/agent vars even if passed in spec.env.
    ::setenv("FICTIONAL_PARENT_SECRET", "do-not-leak-9988", 1);
    ::setenv("ANTHROPIC_API_KEY", "sk-ant-fictional-0000", 1);
    ::setenv("SSH_AUTH_SOCK", "/tmp/fictional-agent.sock", 1);

    auto host = make_os_process_host();
    CHECK(host != nullptr);

    // 1. Relative executable ("env") MUST be refused before fork — never execvp'd with parent environ.
    {
        HarnessLaunchSpec rel;
        rel.argv = {"env"};
        rel.env = {{"NEXUS_ALLOWED_VAR", "ok-123"}};
        std::unique_ptr<ProcessHandle> proc;
        const Status st = host->spawn(rel, {}, proc);
        CHECK(!st.is_ok());
        CHECK(proc == nullptr);
    }

    // 2. Absolute executable ("/usr/bin/env") runs strictly via execve with scrubbed spec.env only.
    {
        HarnessLaunchSpec abs;
        abs.argv = {"/usr/bin/env"};
        abs.env = {
            {"NEXUS_ALLOWED_VAR", "ok-123"},
            {"SSH_AUTH_SOCK", "/tmp/spec-agent.sock"},
            {"LD_LIBRARY_PATH", "/tmp/fictional-ld"},
            {"DYLD_INSERT_LIBRARIES", "/tmp/fictional-dyld"},
        };
        std::unique_ptr<ProcessHandle> proc;
        CHECK(host->spawn(abs, {}, proc).is_ok());
        CHECK(proc != nullptr);
        std::vector<std::string> lines;
        for (int i = 0; i < 50; ++i) {
            std::vector<std::string> batch;
            bool eof = false;
            (void)proc->read_lines(50, batch, eof);
            for (auto& l : batch) lines.push_back(std::move(l));
            if (eof) break;
        }
        bool saw_allowed = false;
        bool saw_leak = false;
        for (const auto& l : lines) {
            if (l == "NEXUS_ALLOWED_VAR=ok-123") saw_allowed = true;
            if (l.rfind("FICTIONAL_PARENT_SECRET=", 0) == 0 ||
                l.rfind("ANTHROPIC_API_KEY=", 0) == 0 ||
                l.rfind("SSH_AUTH_SOCK=", 0) == 0 ||
                l.rfind("LD_LIBRARY_PATH=", 0) == 0 ||
                l.rfind("DYLD_INSERT_LIBRARIES=", 0) == 0) {
                saw_leak = true;
            }
        }
        CHECK(saw_allowed);
        CHECK(!saw_leak);
    }

    // 3. Absolute nonexistent binary fails cleanly with exit 127 (no PATH fallback).
    {
        HarnessLaunchSpec missing;
        missing.argv = {"/nonexistent/nexus-fictional-bin"};
        missing.env = {{"NEXUS_ALLOWED_VAR", "ok-123"}};
        std::unique_ptr<ProcessHandle> proc;
        CHECK(host->spawn(missing, {}, proc).is_ok());
        CHECK(proc != nullptr);
        ProcessExit ex;
        for (int i = 0; i < 500; ++i) {
            std::vector<std::string> ignored;
            bool eof = false;
            (void)proc->read_lines(20, ignored, eof);
            ex = proc->poll_exit();
            if (ex.exited) break;
            if (eof) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        CHECK(ex.exited);
        CHECK(ex.status.value_or(-1) == 127);
    }

    ::unsetenv("FICTIONAL_PARENT_SECRET");
    ::unsetenv("ANTHROPIC_API_KEY");
    ::unsetenv("SSH_AUTH_SOCK");
    std::printf("  PASS test_posix_spawn_no_execvp_env_leak\n");
}
#endif


std::string test_b64_encode(const std::vector<std::uint8_t>& bytes) {
    static constexpr char kAlpha[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((bytes.size() + 2u) / 3u) * 4u);
    for (std::size_t i = 0; i < bytes.size(); i += 3u) {
        const std::uint32_t b0 = bytes[i];
        const bool has1 = (i + 1u < bytes.size());
        const bool has2 = (i + 2u < bytes.size());
        const std::uint32_t b1 = has1 ? bytes[i + 1u] : 0u;
        const std::uint32_t b2 = has2 ? bytes[i + 2u] : 0u;
        const std::uint32_t n = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kAlpha[(n >> 18) & 63u]);
        out.push_back(kAlpha[(n >> 12) & 63u]);
        out.push_back(has1 ? kAlpha[(n >> 6) & 63u] : '=');
        out.push_back(has2 ? kAlpha[n & 63u] : '=');
    }
    return out;
}

void write_bytes_file(const fs::path& file, const std::vector<std::uint8_t>& data) {
    fs::create_directories(file.parent_path());
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    CHECK(static_cast<bool>(out));
    if (!data.empty()) {
        out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    }
    CHECK(static_cast<bool>(out));
}

std::vector<std::uint8_t> read_bytes_file(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    CHECK(static_cast<bool>(in));
    return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::vector<std::uint8_t> make_png(std::uint32_t w, std::uint32_t h) {
    auto push_be32 = [](std::vector<std::uint8_t>& v, std::uint32_t x) {
        v.push_back(static_cast<std::uint8_t>((x >> 24) & 0xFFu));
        v.push_back(static_cast<std::uint8_t>((x >> 16) & 0xFFu));
        v.push_back(static_cast<std::uint8_t>((x >> 8) & 0xFFu));
        v.push_back(static_cast<std::uint8_t>(x & 0xFFu));
    };
    std::vector<std::uint8_t> out = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    push_be32(out, 13u);
    out.insert(out.end(), {'I', 'H', 'D', 'R'});
    push_be32(out, w);
    push_be32(out, h);
    out.insert(out.end(), {8, 2, 0, 0, 0, 0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xAE, 0x42, 0x60, 0x82});
    return out;
}

void test_codex_failed_turn_keeps_driver_and_child() {
    const TempDir tmp("codex-turn-refusal");
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "refusal", st::OpenOptions{}, store).is_ok());
    std::vector<std::string> methods;
    MockProcessHost host([&](std::string_view line) -> std::vector<std::string> {
        JsonValue request;
        CHECK(parse_json(line, request).is_ok());
        const auto method = request.get_str("method").value_or("");
        methods.push_back(method);
        const auto id = request.get_u64("id").value_or(0);
        if (method == "initialize") {
            return {"{\"id\":" + std::to_string(id) + R"(,"result":{}})"};
        }
        if (method == "account/read") {
            return {"{\"id\":" + std::to_string(id) + R"(,"result":{"account":{"type":"chatgpt","planType":"plus"}}})"};
        }
        if (method == "thread/start") {
            return {"{\"id\":" + std::to_string(id) + R"(,"result":{"thread":{"id":"root"}}})"};
        }
        return {};
    });

    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "g-refusal", tmp.path.string(), mgr).is_ok());
    SessionConfig cfg;
    cfg.session_id = "codex";
    cfg.ai_name = "fixture";
    cfg.harness = Harness::Codex;
    cfg.binary = "/bin/codex";
    cfg.project_dir = tmp.path.string();
    cfg.account_home = tmp.path.string();
    cfg.include_project_tools = false;
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    CHECK(mgr->submit_prompt(cfg.session_id, "first prompt").is_ok());

    const auto poll = [&](std::uint64_t now) { CHECK(mgr->poll_session(cfg.session_id, 0, now).is_ok()); };
    poll(1000);
    poll(1001);
    poll(1001);  // initialize, account/read, thread/start: one answer a poll
    CHECK(mgr->session(cfg.session_id)->open_turn == 1);
    const auto pid = mgr->driver_pid(cfg.session_id);
    CHECK(pid > 0);
    host.enqueue_stdout_all(
        R"({"method":"turn/started","params":{"threadId":"root","turn":{"id":"first"}}})");
    host.enqueue_stdout_all(
        R"({"method":"item/completed","params":{"threadId":"root","turnId":"first","item":{"type":"subAgentActivity","kind":"started","agentThreadId":"child","agentPath":"/root/worker"}}})");
    poll(1002);
    CHECK(mgr->session(cfg.session_id)->child_count == 1);

    const std::string failure =
        R"({"method":"turn/completed","params":{"threadId":"root","turn":{"id":"first","status":"failed","error":{"codexErrorInfo":{"other":{}},"message":"Synthetic refusal"}}}})";
    host.enqueue_stdout_all(failure);
    poll(1003);
    const auto* failed = mgr->session(cfg.session_id);
    CHECK(failed->open_turn == 0 && failed->last_turn_errored);
    CHECK(failed->last_error_message == "Codex did not complete the turn (failed) [other]: Synthetic refusal");
    CHECK(failed->transcript.back().text == failed->last_error_message);
    CHECK(failed->driver_alive && !failed->driver_down && failed->child_count == 1);
    CHECK(mgr->session_activity(cfg.session_id, 1003) == SessionActivity::Working);

    CHECK(mgr->submit_prompt(cfg.session_id, "second prompt").is_ok());
    CHECK(mgr->session(cfg.session_id)->open_turn == 2);
    host.enqueue_stdout_all(failure);
    poll(1004);
    CHECK(mgr->session(cfg.session_id)->open_turn == 2);
    host.enqueue_stdout_all(
        R"({"method":"turn/started","params":{"threadId":"root","turn":{"id":"second"}}})");
    host.enqueue_stdout_all(
        R"({"method":"turn/completed","params":{"threadId":"child","turn":{"id":"child-turn","status":"completed"}}})");
    host.enqueue_stdout_all(
        R"({"method":"item/agentMessage/delta","params":{"threadId":"root","turnId":"second","delta":"Recovered"}})");
    host.enqueue_stdout_all(
        R"({"method":"turn/completed","params":{"threadId":"root","turn":{"id":"second","status":"completed"}}})");
    poll(1005);
    const auto* recovered = mgr->session(cfg.session_id);
    // The agent ended in the turn and the AI did not wait for it: its result opens the wake after it (own_turn_test).
    CHECK(recovered->open_turn == 3 && recovered->open_turn_is_wake && recovered->child_count == 0);
    CHECK(!recovered->last_turn_errored && recovered->last_error_message.empty());
    CHECK(recovered->transcript.back().text == "Recovered");
    CHECK(mgr->driver_pid(cfg.session_id) == pid);
    CHECK(host.spawned_specs().size() == 1);
    CHECK(methods == (std::vector<std::string>{"initialize", "initialized", "account/read", "thread/start",
                                                "thread/goal/get", "model/list", "turn/start", "turn/start",
                                                "turn/start"}));
}

void test_codex_boot_waits_for_thread_before_first_prompt() {
    const TempDir tmp("codex-boot-gates");
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "boot", st::OpenOptions{}, store).is_ok());
    std::vector<JsonValue> writes;
    MockProcessHost host([&](std::string_view line) -> std::vector<std::string> {
        JsonValue request;
        CHECK(parse_json(line, request).is_ok());
        writes.push_back(std::move(request));
        return {};
    });
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "g-boot", tmp.path.string(), mgr).is_ok());
    SessionConfig cfg;
    cfg.session_id = "42";
    cfg.ai_name = "beta";
    cfg.harness = Harness::Codex;
    cfg.binary = "/bin/codex";
    cfg.project_dir = tmp.path.string();
    cfg.account_home = tmp.path.string();
    cfg.include_project_tools = false;
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    CHECK(mgr->submit_prompt("42", "first prompt", nullptr, false, 10).is_ok());
    const auto pump = [&](std::uint64_t now) {
        for (int i = 0; i < 4; ++i) CHECK(mgr->poll_session("42", 0, now).is_ok());
    };
    pump(11);
    CHECK(writes.size() == 1);
    CHECK(writes.front().get_str("method") == "initialize");
    CHECK(mgr->session("42")->queue.size() == 1);
    CHECK(mgr->session("42")->open_turn == 0);
    CHECK(mgr->submit_prompt("42", "second prompt", nullptr, false, 11).is_ok());
    const auto init_id = writes.front().get_u64("id");
    CHECK(init_id.has_value());
    host.enqueue_stdout_all(R"({"id":999,"result":{"thread":{"id":"wrong"}}})");
    pump(11);
    CHECK(writes.size() == 1);
    CHECK(mgr->session("42")->vendor_session_id.empty());
    host.enqueue_stdout_all("{\"id\":" + std::to_string(*init_id) + ",\"result\":{\"userAgent\":\"fixture\"}}");
    pump(12);
    CHECK(writes.size() == 3);
    CHECK(writes[1].get_str("method") == "initialized");
    CHECK(writes[1].get("id") == nullptr);
    // The account before the thread (v1 backends.py:1736-1745).
    CHECK(writes[2].get_str("method") == "account/read");
    CHECK(writes[2].get("params")->get_bool("refreshToken") == false);
    const auto account_id = writes[2].get_u64("id");
    CHECK(account_id.has_value() && account_id != init_id);
    host.enqueue_stdout_all("{\"id\":" + std::to_string(*init_id) + ",\"result\":{\"account\":null}}");
    pump(12);
    CHECK(writes.size() == 3);
    CHECK(!mgr->session("42")->sign_in_held);
    host.enqueue_stdout_all("{\"id\":" + std::to_string(*account_id) +
                            R"(,"result":{"account":{"type":"chatgpt","email":"beta@example.com","planType":"pro"}}})");
    pump(12);
    CHECK(writes.size() == 4);
    writes.erase(writes.begin() + 2);  // the indices below are the boot's without its account step
    CHECK(writes[2].get_str("method") == "thread/start");
    const auto start_id = writes[2].get_u64("id");
    CHECK(start_id.has_value() && start_id != init_id && start_id != account_id);
    host.enqueue_stdout_all(R"({"method":"thread/started","params":{"thread":{"id":"wrong"}}})");
    host.enqueue_stdout_all("{\"id\":" + std::to_string(*init_id) + ",\"result\":{\"thread\":{\"id\":\"wrong\"}}}");
    pump(12);
    CHECK(writes.size() == 3);
    CHECK(mgr->session("42")->queue.size() == 2);
    CHECK(mgr->session("42")->open_turn == 0);
    CHECK(mgr->session("42")->vendor_session_id.empty());
    host.enqueue_stdout_all("{\"id\":" + std::to_string(*start_id) + ",\"result\":{\"thread\":{\"id\":\"th-42\"}}}");
    host.enqueue_stdout_all(R"({"id":999,"result":{"thread":{"id":"stale"}}})");
    pump(13);
    CHECK(writes.size() == 6);
    CHECK(writes[3].get_str("method") == "thread/goal/get");
    CHECK(writes[4].get_str("method") == "model/list");
    CHECK(writes[5].get_str("method") == "turn/start");
    const auto* params = writes[5].get("params");
    CHECK(params && params->get_str("threadId") == "th-42");
    CHECK(mgr->session("42")->vendor_session_id == "th-42");
    CHECK(mgr->session("42")->open_turn != 0);
    CHECK(mgr->session("42")->queue.size() == 1);
    CHECK(mgr->session("42")->queue.front().text == "second prompt");
    const auto* input = params->get("input");
    CHECK(input && input->as_array() && input->as_array()->size() == 1);
    CHECK(input->as_array()->front().get_str("text") == "first prompt");
    host.enqueue_stdout_all(
        R"({"method":"turn/completed","params":{"threadId":"stale","turn":{"id":"wrong","status":"completed"}}})");
    pump(13);
    CHECK(writes.size() == 6);
    CHECK(mgr->session("42")->open_turn != 0);
    CHECK(mgr->handle_driver_crash("42", "fixture stopped").is_ok());
    CHECK(mgr->admin_start("42", true, 14).is_ok());
    CHECK(writes.size() == 7);
    CHECK(writes.back().get_str("method") == "initialize");
    const auto retry_init = writes.back().get_u64("id");
    CHECK(retry_init && retry_init != init_id);
    host.enqueue_stdout_all("{\"id\":" + std::to_string(*retry_init) + ",\"result\":{}}");
    pump(15);
    CHECK(writes.size() == 9);
    CHECK(writes[7].get_str("method") == "initialized");
    CHECK(writes[8].get_str("method") == "account/read");
    host.enqueue_stdout_all("{\"id\":" + std::to_string(*writes[8].get_u64("id")) +
                            R"(,"result":{"account":{"type":"chatgpt","planType":"plus"}}})");
    pump(15);
    CHECK(writes.size() == 10);
    writes.erase(writes.begin() + 8);
    CHECK(writes[8].get_str("method") == "thread/resume");
    CHECK(writes[8].get("params")->get_str("threadId") == "th-42");
    const auto resume_id = writes[8].get_u64("id");
    CHECK(resume_id);
    host.enqueue_stdout_all("{\"id\":" + std::to_string(*resume_id) +
                            R"(,"error":{"code":-1,"message":"synthetic failure"}})");
    CHECK(!mgr->poll_session("42", 0, 16).is_ok());
    CHECK(writes.size() == 9);
    CHECK(mgr->session("42")->driver_down);
    CHECK(mgr->session("42")->open_turn == 0);
    CHECK(mgr->session("42")->last_error_code == "codex_startup");
    CHECK(mgr->session("42")->vendor_session_id == "th-42");
    CHECK(mgr->session("42")->queue.size() == 1);
    CHECK(mgr->session("42")->queue.front().text == "second prompt");
}

void test_codex_boot_timeout_preserves_queued_prompt() {
    class RecordingHost final : public ProcessHost {
    public:
        struct Handle final : ProcessHandle {
            Handle(RecordingHost& host) : host(host) {}
            ~Handle() override { ++host.destroyed; }
            Status write_line(std::string_view line) override {
                JsonValue request;
                CHECK(parse_json(line, request).is_ok());
                host.writes.push_back(std::move(request));
                return Status::ok();
            }
            Status close_stdin() override { return Status::ok(); }
            Status read_lines(int timeout_ms, std::vector<std::string>& lines, bool& eof) override {
                host.read_timeouts.push_back(timeout_ms);
                lines.swap(host.replies);
                eof = false;
                return Status::ok();
            }
            ProcessExit poll_exit() override { return ProcessExit{stopping && host.exit_ready, {}, {}}; }
            Status terminate(bool) override {
                stopping = true;
                ++host.terminated;
                return Status::ok();
            }
            std::int64_t pid() const override { return 123; }
            RecordingHost& host;
            bool stopping = false;
        };
        Status spawn(const HarnessLaunchSpec&, const std::vector<int>&, std::unique_ptr<ProcessHandle>& out) override {
            out = std::make_unique<Handle>(*this);
            return Status::ok();
        }
        void answer(std::string_view payload) {
            const auto id = writes.back().get_u64("id");
            CHECK(id);
            replies.push_back("{\"id\":" + std::to_string(*id) + ",\"result\":" + std::string(payload) + "}");
        }
        std::vector<JsonValue> writes;
        std::vector<std::string> replies;
        std::vector<int> read_timeouts;
        int terminated = 0;
        int destroyed = 0;
        bool exit_ready = false;
    };

    // The step the boot waits at: 0 initialize, 1 account/read, 2 the thread.
    for (int step : {0, 1, 2}) {
        const bool wait_for_thread = step == 2;
        const TempDir tmp("codex-timeout");
        st::MemFs fs;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(fs, "boot-deadline", st::OpenOptions{}, store).is_ok());
        RecordingHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "g-boot-deadline", tmp.path.string(), mgr).is_ok());
        SessionConfig cfg;
        cfg.session_id = "42";
        cfg.ai_name = "beta";
        cfg.harness = Harness::Codex;
        cfg.binary = "/bin/codex";
        cfg.project_dir = tmp.path.string();
        cfg.account_home = tmp.path.string();
        cfg.include_project_tools = false;
        CHECK(mgr->create_or_update_session(cfg).is_ok());

        CHECK(mgr->submit_prompt("42", "exactly once", nullptr, false, 100).is_ok());
        CHECK(mgr->poll_session("42", 5000, 100).is_ok());
        std::uint64_t phase_start = 100;
        if (step >= 1) {
            host.answer(R"({"userAgent":"fixture"})");
            phase_start += 44'999;
            CHECK(mgr->poll_session("42", 5000, phase_start).is_ok());
        }
        if (step >= 2) {
            host.answer(R"({"account":{"type":"chatgpt","planType":"plus"}})");
            phase_start += 44'999;
            CHECK(mgr->poll_session("42", 5000, phase_start).is_ok());
        }
        CHECK(host.writes.size() == (step == 0 ? 1u : step == 1 ? 3u : 4u));
        CHECK(mgr->poll_session("42", 5000, phase_start + 44'999).is_ok());
        CHECK(host.terminated == 0);
        CHECK(!mgr->poll_session("42", 5000, phase_start + 45'000).is_ok());
        CHECK(host.terminated == 1);
        const auto* snap = mgr->session("42");
        CHECK(snap->driver_down);
        CHECK(snap->open_turn == 0);
        CHECK(snap->vendor_session_id.empty());
        CHECK(snap->queue.size() == 1);
        CHECK(snap->queue.front().text == "exactly once");
        CHECK(snap->last_error_message.find(wait_for_thread ? "thread open timed out"
                                            : step == 1     ? "account check timed out"
                                                            : "initialize timed out") != std::string::npos);

        CHECK(host.destroyed == 0);
        const auto reads_at_timeout = host.read_timeouts.size();
        CHECK(mgr->poll_session("42", 5000, phase_start + 45'001).is_ok());
        CHECK(host.read_timeouts.size() == reads_at_timeout);
        CHECK(host.destroyed == 0);
        host.exit_ready = true;
        CHECK(mgr->poll_session("42", 5000, phase_start + 45'001).is_ok());
        CHECK(host.destroyed == 1);
        CHECK(mgr->admin_start("42", true, phase_start + 45'001).is_ok());
        host.answer(R"({"userAgent":"fixture"})");
        CHECK(mgr->poll_session("42", 5000, phase_start + 45'002).is_ok());
        host.answer(R"({"account":{"type":"chatgpt","planType":"plus"}})");
        CHECK(mgr->poll_session("42", 5000, phase_start + 45'002).is_ok());
        host.answer(R"({"thread":{"id":"retry-th"}})");
        CHECK(mgr->poll_session("42", 5000, phase_start + 45'003).is_ok());
        CHECK(snap->queue.empty());
        CHECK(snap->open_turn == 1);
        unsigned turns = 0;
        for (const auto& request : host.writes) {
            if (request.get_str("method") == "turn/start") {
                ++turns;
                const auto* params = request.get("params");
                CHECK(params && params->get_str("threadId") == "retry-th");
                const auto* input = params->get("input");
                CHECK(input && input->as_array() && input->as_array()->size() == 1);
                CHECK(input->as_array()->front().get_str("text") == "exactly once");
            }
        }
        CHECK(turns == 1);
        for (int timeout : host.read_timeouts) CHECK(timeout == 0);
    }
}

void test_codex_generated_image_staging_and_adapter() {
    TempDir tmp("codeximg");
    const std::vector<std::uint8_t> png_1x1 = make_png(1, 1);
    const std::vector<std::uint8_t> png_2x2 = make_png(2, 2);
    const std::vector<std::uint8_t> gif_1x1 = {
        'G', 'I', 'F', '8', '9', 'a', 1, 0, 1, 0, 0x80, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0xFF, '!', 0xF9, 4, 1, 0, 0, 0, 0,
        ',', 0, 0, 0, 0, 1, 0, 1, 0, 0, 2, 2, 'D', 1, 0, ';',
    };
    const std::vector<std::uint8_t> jpeg_1x1 = {
        0xFF, 0xD8, 0xFF, 0xC0, 0x00, 0x0B, 0x08, 0x00, 0x01, 0x00, 0x01, 0x01, 0x01, 0x11, 0x00, 0xFF, 0xD9,
    };
    const std::vector<std::uint8_t> webp_vp8x = {
        'R', 'I', 'F', 'F', 0x20, 0, 0, 0, 'W', 'E', 'B', 'P', 'V', 'P', '8', 'X',
        0,   0,   0,   0,   0,    0, 0, 0, 9,   0,   0,   9,   0,   0,
    };
    const std::string png_1x1_b64 = test_b64_encode(png_1x1);
    const std::string png_2x2_b64 = test_b64_encode(png_2x2);

    const fs::path home = tmp.path / "acct";
    const fs::path codex_gen = home / ".codex" / "generated_images" / "provider-session";
    const fs::path gen_file = codex_gen / "exec-9442eb44-65ca-4854-b481-5f13ccc84bb3.png";
    write_bytes_file(gen_file, png_1x1);

    const fs::path cwd = tmp.path / "workspace";
    fs::create_directories(cwd);
    std::string real_cwd;
    CHECK(posix_realpath(cwd.string(), real_cwd).is_ok());

    // 1. Authentic codex app-server wire flow: item/started -> item/completed -> agentMessage -> turn/completed.
    HarnessAdapter adapter(Harness::Codex);
    adapter.set_image_scope(CodexImageScope{cwd.string(), home.string(), {}});

    auto make_img_line = [](const char* method, const std::string& id, const std::string& status,
                            const std::string& prompt, const std::string& saved, const std::string& b64,
                            bool fail_obj = false) {
        JsonValue item = JsonValue::object();
        (*item.as_object_mut())["type"] = "imageGeneration";
        (*item.as_object_mut())["id"] = id;
        (*item.as_object_mut())["status"] = status;
        (*item.as_object_mut())["revisedPrompt"] = prompt;
        (*item.as_object_mut())["result"] = b64;
        (*item.as_object_mut())["failure"] = fail_obj ? JsonValue("quota") : JsonValue(nullptr);
        if (!saved.empty()) (*item.as_object_mut())["savedPath"] = saved;

        JsonValue params = JsonValue::object();
        (*params.as_object_mut())["threadId"] = "provider-session";
        (*params.as_object_mut())["turnId"] = "t1";
        (*params.as_object_mut())["item"] = std::move(item);

        JsonValue root = JsonValue::object();
        (*root.as_object_mut())["method"] = method;
        (*root.as_object_mut())["params"] = std::move(params);
        return root.dump();
    };

    std::vector<proto::DriverMessage> collected;
    auto feed = [&](const std::string& ln) {
        std::vector<proto::DriverMessage> evs;
        CHECK(adapter.feed_vendor_line(ln, 1, evs).is_ok());
        for (auto& ev : evs) collected.push_back(std::move(ev));
    };

    feed(R"({"method":"turn/started","params":{"turn":{"id":"t1"}}})");
    feed(make_img_line("item/started", "exec-9442eb44-65ca-4854-b481-5f13ccc84bb3", "in_progress", "", "", ""));
    const std::string completed_line = make_img_line(
        "item/completed", "exec-9442eb44-65ca-4854-b481-5f13ccc84bb3", "completed", "a poster", gen_file.string(),
        png_1x1_b64);
    feed(completed_line);
    // Duplicate item/completed and different item id pointing to exact same savedPath are deduped.
    feed(completed_line);
    feed(make_img_line("item/completed", "exec-dup-path", "completed", "a poster", gen_file.string(), png_1x1_b64));
    feed(R"({"method":"item/agentMessage/delta","params":{"delta":"Done."}})");
    {
        JsonValue item = JsonValue::object();
        (*item.as_object_mut())["type"] = "imageGeneration";
        (*item.as_object_mut())["id"] = "exec-9442eb44-65ca-4854-b481-5f13ccc84bb3";
        (*item.as_object_mut())["status"] = "completed";
        (*item.as_object_mut())["revisedPrompt"] = "a poster";
        (*item.as_object_mut())["savedPath"] = gen_file.string();

        JsonValue items = JsonValue::array();
        std::get<JsonValue::Array>(items.data).push_back(std::move(item));
        JsonValue turn_obj = JsonValue::object();
        (*turn_obj.as_object_mut())["id"] = "t1";
        (*turn_obj.as_object_mut())["status"] = "completed";
        (*turn_obj.as_object_mut())["items"] = std::move(items);
        JsonValue params = JsonValue::object();
        (*params.as_object_mut())["threadId"] = "provider-session";
        (*params.as_object_mut())["turn"] = std::move(turn_obj);
        JsonValue root = JsonValue::object();
        (*root.as_object_mut())["method"] = "turn/completed";
        (*root.as_object_mut())["params"] = std::move(params);
        feed(root.dump());
    }

    const fs::path expected_staged =
        fs::path(real_cwd) / "incoming" / "generated" / "exec-9442eb44-65ca-4854-b481-5f13ccc84bb3.png";
    CHECK(collected.size() == 5u);
    CHECK(std::holds_alternative<proto::Text>(collected[0]));
    CHECK(std::get<proto::Text>(collected[0]).delta ==
          ("![a poster](" + expected_staged.generic_string() + ")"));
    CHECK(std::holds_alternative<proto::TextEnd>(collected[1]));
    CHECK(std::holds_alternative<proto::Text>(collected[2]));
    CHECK(std::get<proto::Text>(collected[2]).delta == "Done.");
    CHECK(std::holds_alternative<proto::TextEnd>(collected[3]));
    CHECK(std::holds_alternative<proto::Done>(collected[4]));
    CHECK(std::get<proto::Done>(collected[4]).outcome == proto::Outcome::Ok);
    CHECK(read_bytes_file(expected_staged) == png_1x1);
#if !defined(_WIN32)
    {
        struct stat st_out{};
        CHECK(::lstat(expected_staged.c_str(), &st_out) == 0);
        CHECK((st_out.st_mode & 0777) == 0644);
        CHECK(st_out.st_nlink == 1);
    }
#endif

    // 2. Fallback item in turn/completed items flushes open text block before Done, and maps turn.status cleanly.
    collected.clear();
    feed(R"({"method":"turn/started","params":{"turn":{"id":"t2"}}})");
    feed(R"({"method":"item/agentMessage/delta","params":{"delta":"Rendered:"}})");
    {
        JsonValue item = JsonValue::object();
        (*item.as_object_mut())["type"] = "imageGeneration";
        (*item.as_object_mut())["id"] = "fallback-1";
        (*item.as_object_mut())["status"] = "completed";
        (*item.as_object_mut())["revisedPrompt"] = "late poster";
        (*item.as_object_mut())["result"] = png_2x2_b64;

        JsonValue items = JsonValue::array();
        std::get<JsonValue::Array>(items.data).push_back(std::move(item));
        JsonValue turn_obj = JsonValue::object();
        (*turn_obj.as_object_mut())["id"] = "t2";
        (*turn_obj.as_object_mut())["status"] = "failed";
        (*turn_obj.as_object_mut())["items"] = std::move(items);
        JsonValue params = JsonValue::object();
        (*params.as_object_mut())["turn"] = std::move(turn_obj);
        JsonValue root = JsonValue::object();
        (*root.as_object_mut())["method"] = "turn/completed";
        (*root.as_object_mut())["params"] = std::move(params);
        feed(root.dump());
    }
    CHECK(collected.size() == 5u);
    CHECK(std::get<proto::Text>(collected[0]).delta == "Rendered:");
    CHECK(std::holds_alternative<proto::TextEnd>(collected[1]));
    CHECK(std::get<proto::Text>(collected[2]).delta.find("incoming/generated/fallback-1.png") != std::string::npos);
    CHECK(std::holds_alternative<proto::TextEnd>(collected[3]));
    CHECK(std::get<proto::Done>(collected[4]).outcome == proto::Outcome::Error);

    // 3. Preserve clean non-hidden cwd path vs hidden .codex/ dir staging vs keep_out refusal.
    const fs::path direct = cwd / "outputs" / "direct.png";
    write_bytes_file(direct, png_1x1);
    const fs::path hidden_cwd = cwd / ".codex" / "hidden.png";
    write_bytes_file(hidden_cwd, png_1x1);
    const fs::path kept_out_dir = cwd / "kept-out";
    const fs::path kept_out_img = kept_out_dir / "secret.png";
    write_bytes_file(kept_out_img, png_1x1);

    CodexTurnImages handler;
    const CodexImageScope scope{cwd.string(), home.string(), {kept_out_dir.string()}};

    auto item_obj = [](const std::string& id, const std::string& status, const std::string& saved,
                       const std::string& result, const std::string& prompt = "") {
        JsonValue it = JsonValue::object();
        (*it.as_object_mut())["type"] = "imageGeneration";
        (*it.as_object_mut())["id"] = id;
        (*it.as_object_mut())["status"] = status;
        (*it.as_object_mut())["savedPath"] = saved;
        (*it.as_object_mut())["result"] = result;
        if (!prompt.empty()) (*it.as_object_mut())["revisedPrompt"] = prompt;
        return it;
    };

    std::string real_direct;
    CHECK(posix_realpath(direct.string(), real_direct).is_ok());
    const auto md_direct = handler.handle_item(item_obj("d1", "completed", direct.string(), "", "keep"), scope);
    CHECK(md_direct.has_value() && *md_direct == ("![keep](" + real_direct + ")"));

    const auto md_hidden = handler.handle_item(item_obj("h1", "completed", hidden_cwd.string(), "", "hid"), scope);
    CHECK(md_hidden.has_value());
    CHECK(md_hidden->find("incoming/generated/hidden.png") != std::string::npos);

    CHECK(!handler.handle_item(item_obj("k1", "completed", kept_out_img.string(), "", "ko"), scope).has_value());

    // 4. Hardlinks, outside paths, traversal, SVG, oversize, corrupt dimensions, and symlinks refused.
    const fs::path outside = tmp.path / "outside.png";
    write_bytes_file(outside, png_1x1);
    const fs::path hard = codex_gen / "hard.png";
    std::error_code ec;
    fs::create_hard_link(outside, hard, ec);
    if (!ec) {
        CHECK(!handler.handle_item(item_obj("hl1", "completed", hard.string(), ""), scope).has_value());
    }
    CHECK(!handler.handle_item(item_obj("out1", "completed", outside.string(), ""), scope).has_value());
    CHECK(!handler.handle_item(item_obj("tr1", "completed", (codex_gen / "../../outside.png").string(), ""), scope)
               .has_value());
#if !defined(_WIN32)
    {
        const fs::path sym_out = codex_gen / "sym-out.png";
        fs::create_symlink(outside, sym_out);
        CHECK(!handler.handle_item(item_obj("sy1", "completed", sym_out.string(), ""), scope).has_value());

        const fs::path sym_in = cwd / "sym-in.png";
        fs::create_symlink(direct, sym_in);
        CHECK(!handler.handle_item(item_obj("sy2", "completed", sym_in.string(), ""), scope).has_value());

        const fs::path sym_cwd = tmp.path / "sym-incoming-cwd";
        const fs::path outside_inc = tmp.path / "outside-inc";
        fs::create_directories(sym_cwd);
        fs::create_directories(outside_inc);
        fs::create_symlink(outside_inc, sym_cwd / "incoming");
        CHECK(!handler.handle_item(item_obj("sy3", "completed", "", png_1x1_b64),
                                   CodexImageScope{sym_cwd.string(), home.string(), {}}).has_value());
        CHECK(!fs::exists(outside_inc / "generated"));

        const fs::path outside_sec_dir = tmp.path / "outside-secrets";
        fs::create_directories(outside_sec_dir);
        const fs::path outside_sec_img = outside_sec_dir / "secret.png";
        write_bytes_file(outside_sec_img, png_1x1);

        // Directory symlink at <account_home>/generated_images -> outside_sec_dir must be refused
        // whether saved_path names the symlinked path or the resolved target path directly.
        const fs::path bad_home1 = tmp.path / "acct-sym-gen";
        fs::create_directories(bad_home1);
        fs::create_symlink(outside_sec_dir, bad_home1 / "generated_images");
        const CodexImageScope bad_scope1{cwd.string(), bad_home1.string(), {}};
        CHECK(!handler.handle_item(item_obj("sy4", "completed", (bad_home1 / "generated_images/secret.png").string(), ""),
                                   bad_scope1).has_value());
        CHECK(!handler.handle_item(item_obj("sy5", "completed", outside_sec_img.string(), ""),
                                   bad_scope1).has_value());

        // Directory symlink at <account_home>/.codex/generated_images -> outside_sec_dir must be refused.
        const fs::path bad_home2 = tmp.path / "acct-sym-codex-gen";
        fs::create_directories(bad_home2 / ".codex");
        fs::create_symlink(outside_sec_dir, bad_home2 / ".codex" / "generated_images");
        const CodexImageScope bad_scope2{cwd.string(), bad_home2.string(), {}};
        CHECK(!handler.handle_item(item_obj("sy6", "completed",
                                            (bad_home2 / ".codex/generated_images/secret.png").string(), ""),
                                   bad_scope2).has_value());
        CHECK(!handler.handle_item(item_obj("sy7", "completed", outside_sec_img.string(), ""),
                                   bad_scope2).has_value());

        // Directory symlink at <account_home>/.codex -> outside_dir_with_gen must be refused.
        const fs::path outside_codex_tree = tmp.path / "outside-codex-tree";
        fs::create_directories(outside_codex_tree / "generated_images");
        write_bytes_file(outside_codex_tree / "generated_images" / "secret2.png", png_1x1);
        const fs::path bad_home3 = tmp.path / "acct-sym-dotcodex";
        fs::create_directories(bad_home3);
        fs::create_symlink(outside_codex_tree, bad_home3 / ".codex");
        const CodexImageScope bad_scope3{cwd.string(), bad_home3.string(), {}};
        CHECK(!handler.handle_item(item_obj("sy8", "completed",
                                            (bad_home3 / ".codex/generated_images/secret2.png").string(), ""),
                                   bad_scope3).has_value());

        // Symlinked account_home leaf itself must be refused.
        const fs::path sym_acct_leaf = tmp.path / "acct-leaf-link";
        fs::create_symlink(home, sym_acct_leaf);
        const CodexImageScope bad_scope4{cwd.string(), sym_acct_leaf.string(), {}};
        CHECK(!handler.handle_item(item_obj("sy9", "completed", gen_file.string(), ""), bad_scope4).has_value());
    }
#endif

    const std::string svg_b64 = test_b64_encode({'<', 's', 'v', 'g', '/', '>'});
    CHECK(!handler.handle_item(item_obj("bad1", "completed", "", svg_b64), scope).has_value());
    CHECK(!handler.handle_item(item_obj("bad2", "completed", "", "data:image/svg+xml;base64," + svg_b64), scope)
               .has_value());
    CHECK(!handler.handle_item(item_obj("bad3", "completed", "", "not-base64!!!"), scope).has_value());
    const std::vector<std::uint8_t> huge_png = make_png(9000u, 100u);
    CHECK(!handler.handle_item(item_obj("bad4", "completed", "", test_b64_encode(huge_png)), scope).has_value());
    const std::string oversize_b64(((kMaxGeneratedImageBytes + 4u) / 3u) * 4u + 8u, 'A');
    CHECK(!handler.handle_item(item_obj("bad5", "completed", "", oversize_b64), scope).has_value());
    CHECK(!handler.handle_item(item_obj("bad6", "in_progress", "", png_1x1_b64), scope).has_value());
    CHECK(!handler.handle_item(item_obj("bad7", "failed", "", png_1x1_b64), scope).has_value());
    {
        JsonValue f = item_obj("bad8", "completed", "", png_1x1_b64);
        (*f.as_object_mut())["failure"] = JsonValue("denied");
        CHECK(!handler.handle_item(f, scope).has_value());
    }

    // 5. Spaces/parens in cwd, JPEG/GIF/WebP formats, collision hash suffix, and alt-text sanitization.
    const fs::path space_cwd = tmp.path / "my work (2)";
    fs::create_directories(space_cwd);
    const CodexImageScope space_scope{space_cwd.string(), home.string(), {}};

    const auto md_jpg =
        handler.handle_item(item_obj("fmt1", "completed", "/bad/photo.txt", test_b64_encode(jpeg_1x1),
                                     "A [poster]\nwith `bad` (parens) <tags>"),
                            space_scope);
    CHECK(md_jpg.has_value());
    CHECK(md_jpg->rfind("![A poster with bad parens tags](<", 0) == 0);
    CHECK(md_jpg->find("/incoming/generated/photo.txt.jpg>)") != std::string::npos);

    const auto md_gif = handler.handle_item(
        item_obj("fmt2", "completed", "", "data:image/gif;base64," + test_b64_encode(gif_1x1),
                 std::string(100, 'x')),
        space_scope);
    CHECK(md_gif.has_value());
    CHECK(md_gif->find("\xe2\x80\xa6](<") != std::string::npos);
    CHECK(md_gif->find("/incoming/generated/fmt2.gif>)") != std::string::npos);

    const auto md_webp = handler.handle_item(
        item_obj("fmt3", "completed", "", "DATA:IMAGE/WEBP;BASE64," + test_b64_encode(webp_vp8x), ""),
        space_scope);
    CHECK(md_webp.has_value());
    CHECK(md_webp->rfind("![Generated image](<", 0) == 0);
    CHECK(md_webp->find("/incoming/generated/fmt3.webp>)") != std::string::npos);

    // Collision handling: same basename with different content appends SHA-256 prefix without clobbering.
    const auto md_col1 = handler.handle_item(
        item_obj("col1", "completed", "/tmp/poster.png", png_1x1_b64, "c1"), space_scope);
    const auto md_col_same = handler.handle_item(
        item_obj("col2", "completed", "/tmp/poster.png", png_1x1_b64, "c2"), space_scope);
    const auto md_col_diff = handler.handle_item(
        item_obj("col3", "completed", "/tmp/poster.png", png_2x2_b64, "c3"), space_scope);
    CHECK(md_col1.has_value() && md_col1->find("/incoming/generated/poster.png>)") != std::string::npos);
    CHECK(md_col_same.has_value() && md_col_same->find("/incoming/generated/poster.png>)") != std::string::npos);
    CHECK(md_col_diff.has_value() && md_col_diff->find("/incoming/generated/poster-") != std::string::npos);
    CHECK(md_col_diff->find("/incoming/generated/poster.png>)") == std::string::npos);

    // 6. DriverSessionManager end-to-end scope wiring through poll_session().
    const fs::path store_dir = tmp.path / "store";
    fs::create_directories(store_dir);
    auto os_fs = st::make_os_fs();
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(*os_fs, store_dir.string(), st::OpenOptions{}, store).is_ok());

    const fs::path mgr_img = codex_gen / "mgr-exec.png";
    write_bytes_file(mgr_img, png_1x1);

    MockProcessHost mock_host([&](std::string_view line) -> std::vector<std::string> {
        JsonValue req;
        CHECK(parse_json(line, req).is_ok());
        if (req.get_str("method") == "initialize") {
            return {R"({"id":1,"result":{"userAgent":"fixture"}})"};
        }
        if (req.get_str("method") == "account/read") {
            return {R"({"id":2,"result":{"account":{"type":"chatgpt","planType":"plus"}}})"};
        }
        if (req.get_str("method") == "thread/start") {
            return {R"({"id":3,"result":{"thread":{"id":"thr-mgr"}}})"};
        }
        if (line.find("\"turn/start\"") != std::string_view::npos) {
            JsonValue item = JsonValue::object();
            (*item.as_object_mut())["type"] = "imageGeneration";
            (*item.as_object_mut())["id"] = "mgr-exec";
            (*item.as_object_mut())["status"] = "completed";
            (*item.as_object_mut())["revisedPrompt"] = "wired";
            (*item.as_object_mut())["savedPath"] = mgr_img.string();

            JsonValue ip = JsonValue::object();
            (*ip.as_object_mut())["threadId"] = "thr-mgr";
            (*ip.as_object_mut())["item"] = std::move(item);
            JsonValue ev_item = JsonValue::object();
            (*ev_item.as_object_mut())["method"] = "item/completed";
            (*ev_item.as_object_mut())["params"] = std::move(ip);

            return {
                R"({"method":"turn/started","params":{"turn":{"id":"t1"}}})",
                ev_item.dump(),
                R"({"method":"turn/completed","params":{"threadId":"thr-mgr","turn":{"id":"t1","status":"completed"}}})",
            };
        }
        return {};
    });

    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, mock_host, "g-codex", tmp.path.string(), mgr).is_ok());
    SessionConfig sc;
    sc.session_id = "codex-1";
    sc.ai_name = "stella";
    sc.harness = Harness::Codex;
    sc.binary = "/bin/codex";
    sc.account_home = home.string();
    sc.project_dir = cwd.string();
    sc.include_project_tools = false;
    CHECK(mgr->create_or_update_session(sc).is_ok());
    CHECK(mgr->submit_prompt("codex-1", "make a poster", nullptr, false).is_ok());
    for (std::uint64_t i = 0; i < 4; ++i) CHECK(mgr->poll_session("codex-1", 0, 1000 + i).is_ok());
    CHECK(mgr->session("codex-1")->open_turn == 0);
    const fs::path expected_mgr_staged = fs::path(real_cwd) / "incoming" / "generated" / "mgr-exec.png";
    CHECK(fs::exists(expected_mgr_staged));
    CHECK(read_bytes_file(expected_mgr_staged) == png_1x1);

    std::printf("  PASS test_codex_generated_image_staging_and_adapter\n");
}

void test_person_steer_preempts_antigravity_mcp_without_cancel() {
    const TempDir tmp("preempt");
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(fs, "p1", st::OpenOptions{}, store).is_ok());

    std::vector<std::string> written;
    MockProcessHost host([&](std::string_view line) -> std::vector<std::string> {
        written.emplace_back(line);
        return {};
    });

    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "g-preempt", tmp.path.string(), mgr).is_ok());

    SessionConfig cfg;
    cfg.session_id = "agy-1";
    cfg.ai_name = "emma";
    cfg.harness = Harness::Antigravity;
    cfg.binary = "/bin/agy";
    cfg.account_home = tmp.path.string();
    cfg.project_dir = tmp.path.string();
    cfg.include_project_tools = false;
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    open_vendor_session(*mgr, host, "agy-1", "agy-root");

    // Open a peer turn on Antigravity (QUEUES) with an active background subagent + blocked BusQuery MCP wait.
    std::uint64_t turn_num = 0;
    CHECK(mgr->submit_prompt("agy-1", "[peer message from stella]", &turn_num, /*is_peer=*/true).is_ok());
    CHECK(turn_num == 1);
    CHECK(mgr->session("agy-1")->open_turn_is_peer);

    host.enqueue_stdout_all(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"update":{"sessionUpdate":"tool_call","toolCallId":"sub-9","kind":"subagent","title":"worker child"}}})");
    host.enqueue_stdout_all(proto::encode_driver_message(
        proto::BusQuery{turn_num, "nonce-wait-1", "pending", "", "", "", "", {}}));
    // Also test direct ACP mcp tool call tracking + BusQuery wait.
    CHECK(mgr->poll_session("agy-1", 0, 1000).is_ok());
    CHECK(mgr->begin_mcp_wait("agy-1", "nonce-wait-1", "nexus_bus_status").is_ok());
    CHECK(mgr->session("agy-1")->child_count == 1);
    CHECK(mgr->session("agy-1")->mcp_wait_active);

    // Non-person steer (person == false) MUST NOT preempt the MCP wait!
    std::string non_person_yield;
    CHECK(mgr->steer_open_turn("agy-1", "automated note", /*person=*/false, &non_person_yield).is_ok());
    CHECK(non_person_yield.empty());
    CHECK(mgr->session("agy-1")->mcp_wait_active);
    CHECK(mgr->session("agy-1")->mcp_preempt_count == 0);

    // Live user steer (person == true) MUST preempt immediately with fast yield notice, ZERO session/cancel, preserving child!
    written.clear();
    std::string yield_notice;
    CHECK(mgr->steer_open_turn("agy-1", "person live steer!", /*person=*/true, &yield_notice).is_ok());
    CHECK(!yield_notice.empty());
    CHECK(yield_notice.find("PREEMPTED") != std::string::npos);
    CHECK(yield_notice.find("peer") != std::string::npos);
    CHECK(!mgr->session("agy-1")->mcp_wait_active);
    CHECK(mgr->session("agy-1")->mcp_preempt_count == 1);
    CHECK(!mgr->session("agy-1")->last_steer_sent_cancel);
    CHECK(mgr->session("agy-1")->child_count == 1);
    bool saw_bus_yield = false;
    bool saw_cancel = false;
    bool saw_steer_prompt = false;
    for (const auto& w : written) {
        if (w.find("bus-result") != std::string::npos && w.find("nonce-wait-1") != std::string::npos) saw_bus_yield = true;
        if (w.find("session/cancel") != std::string::npos) saw_cancel = true;
        if (w.find("session/prompt") != std::string::npos) saw_steer_prompt = true;
    }
    CHECK(saw_bus_yield);
    CHECK(!saw_cancel);
    CHECK(saw_steer_prompt);
    std::printf("  PASS test_person_steer_preempts_antigravity_mcp_without_cancel\n");
}

// Fault 1 (beside #2511): an Antigravity tool update with status "canceled" or "cancelled" ends the tool call, as
// completed and failed do (v1 driver.py _TERMINAL_TOOL_STATUSES, backends.py _CHILD_TOOL_ENDS): the call stops
// blocking later steers.
void test_antigravity_canceled_statuses_end_the_mcp_call() {
    for (const char* st : {"canceled", "cancelled", "completed", "failed"}) {
        HarnessAdapter agy(Harness::Antigravity);
        std::vector<proto::DriverMessage> evs;
        CHECK(agy.feed_vendor_line(
            R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s","update":{"sessionUpdate":"tool_call","toolCallId":"mcp-1","kind":"mcp","title":"nexus_status"}}})",
            1, evs).is_ok());
        CHECK(agy.has_active_mcp_call());
        const std::string upd =
            std::string(R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s","update":{"sessionUpdate":"tool_call_update","toolCallId":"mcp-1","status":")") +
            st + R"("}}})";
        CHECK(agy.feed_vendor_line(upd, 1, evs).is_ok());
        CHECK(!agy.has_active_mcp_call());
    }
    std::printf("  PASS test_antigravity_canceled_statuses_end_the_mcp_call\n");
}


void test_antigravity_canceled_parent_tool_settle_behaviour() {
    // Behaviour check on the Antigravity parent-tool gate, not a pin on its parent_tools_ edit: no order of fed
    // lines isolates that edit, since the reply text itself also settles the gate. A canceled tool, the reply text
    // after its end, and a usage_update let queued steers dispatch again once idle-settled (fault 1's statuses).
    const char* call =
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s","update":{"sessionUpdate":"tool_call","toolCallId":"t1","kind":"read","title":"read"}}})";
    const char* text =
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s","update":{"sessionUpdate":"agent_message_chunk","content":{"text":"working"}}}})";
    const char* usage =
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s","update":{"sessionUpdate":"usage_update"}}})";
    for (const char* st : {"canceled", "cancelled", "completed", "failed", "rejected"}) {
        HarnessAdapter agy(Harness::Antigravity);
        std::vector<proto::DriverMessage> events;
        CHECK(agy.feed_vendor_line(call, 1, events).is_ok());
        const std::string upd =
            std::string(R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s","update":{"sessionUpdate":"tool_call_update","toolCallId":"t1","status":")") +
            st + R"("}}})";
        CHECK(agy.feed_vendor_line(upd, 1, events).is_ok());
        CHECK(agy.feed_vendor_line(text, 1, events).is_ok());
        CHECK(agy.feed_vendor_line(usage, 1, events).is_ok());
        CHECK(agy.can_dispatch_queued_steer(HarnessAdapter::kAntigravityIdleSettleMs + 1, 1));
    }
    // A tool still running holds the gate: nothing has settled it.
    {
        HarnessAdapter agy(Harness::Antigravity);
        std::vector<proto::DriverMessage> events;
        CHECK(agy.feed_vendor_line(call, 1, events).is_ok());
        CHECK(agy.feed_vendor_line(
                  R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s","update":{"sessionUpdate":"tool_call_update","toolCallId":"t1","status":"running"}}})",
                  1, events)
                  .is_ok());
        CHECK(!agy.can_dispatch_queued_steer(HarnessAdapter::kAntigravityIdleSettleMs + 1, 1));
    }
    std::printf("  PASS test_antigravity_canceled_parent_tool_settle_behaviour\n");
}


void test_r244_antigravity_quota_usage_update_and_usage_report() {
    // 1. Parse Google Cloud Code / G1 retrieveUserQuota buckets JSON + ISO-8601 resetTime.
    const std::string cloud_code_json = R"({
        "_meta": {"antigravity": {"tier": {"id": "g1-pro-tier", "name": "Google AI Pro"}}},
        "buckets": [
            {"modelId": "gemini-3-pro", "remainingFraction": 0.82, "resetTime": "2026-12-06T20:00:00Z"},
            {"modelId": "claude-sonnet-4-5", "remainingFraction": 0.0, "windowDurationMins": 10080}
        ]
    })";
    std::vector<proto::Quota> qrows;
    CHECK(parse_antigravity_quota_json(cloud_code_json, 1796500000000ULL, qrows).is_ok());
    CHECK(qrows.size() == 2);
    CHECK(qrows[0].model == "gemini-3-pro" && qrows[0].used_percent == 18 && qrows[0].has_fallback_credits);
    CHECK(qrows[0].resets_at.has_value());
    CHECK(qrows[1].model == "claude-sonnet-4-5" && qrows[1].used_percent == 100 && qrows[1].minutes == 10080);

    // 2. Wire Cloud Code quota + live ACP usage_update + result.usage into DriverSessionManager::usage_report().
    const TempDir tmp("r244");
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(fs, "u1", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "g-r244", tmp.path.string(), mgr).is_ok());

    SessionConfig cfg;
    cfg.session_id = "agy-u1";
    cfg.ai_name = "emma";
    cfg.harness = Harness::Antigravity;
    cfg.account = "person-google";
    cfg.binary = "/bin/agy";
    cfg.account_home = tmp.path.string();
    cfg.project_dir = tmp.path.string();
    cfg.include_project_tools = false;
    CHECK(mgr->create_or_update_session(cfg).is_ok());

    CHECK(mgr->apply_antigravity_quota_json("agy-u1", cloud_code_json, 1796500000000ULL).is_ok());
    open_vendor_session(*mgr, host, "agy-u1", "agy-s1");
    CHECK(mgr->submit_prompt("agy-u1", "report usage", nullptr, false).is_ok());
    host.enqueue_stdout_all(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"agy-s1","update":{"sessionUpdate":"usage_update","used":42000,"size":1000000,"cost":{"currency":"USD","amount":0.0},"usage":{"inputTokens":12000,"outputTokens":850,"cachedTokens":9000}}}})");
    host.enqueue_stdout_all(
        R"({"jsonrpc":"2.0","id":2,"result":{"stopReason":"end_turn","usage":{"inputTokens":15000,"outputTokens":1100,"cachedReadTokens":11500,"contextUsed":45000,"contextWindow":1000000}}})");
    CHECK(mgr->poll_session("agy-u1", 0, 2000).is_ok());

    const auto& meter = mgr->session("agy-u1")->meter;
    CHECK(meter.has_value());
    CHECK(meter->context_used.value_or(0) == 45000);
    CHECK(meter->context_window.value_or(0) == 1000000);
    CHECK(meter->tokens.has_value());
    // v1 backends.py acp_usage: an ACP prompt's inputTokens holds its cached reads; the input is what is left
    // (15000 - 11500), never the cached tokens counted twice.
    CHECK(meter->tokens->input == 3500);
    CHECK(meter->tokens->output == 1100);
    CHECK(meter->tokens->cached_read.value_or(0) == 11500);
    // The usage book: the prompt's own count, added; the usage_update's tokens are none of it.
    const auto booked = mgr->usage_book().session(mgr->session("agy-u1")->global_id);
    CHECK(booked.has_value() && booked->input_tokens == 3500 && booked->output_tokens == 1100);
    CHECK(booked->cache_read_tokens == 11500 && !booked->saw_session_tokens);

    const std::string report = mgr->usage_report("agy-u1");
    CHECK(report == "**Usage**\nUsage 100% used");
    std::printf("  PASS test_r244_antigravity_quota_usage_update_and_usage_report\n");
}

void test_r243_seal_growing_text_before_mid_turn_commands() {
    const TempDir tmp("r243");
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(fs, "r243", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    // The session's model is told on the live session (session_settings.cpp): answer the tell, so the held
    // prompt goes and the streamed text lands in growing_text as it did before the tell existed.
    host.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
        JsonValue req;
        if (!parse_json(line, req).is_ok() || !req.is_object()) return {};
        const auto method = req.get_str("method").value_or("");
        if (method != "session/set_model" && method != "session/set_config_option") return {};
        const auto id = req.get_u64("id");
        if (!id) return {};
        return {R"({"jsonrpc":"2.0","id":)" + std::to_string(*id) + R"(,"result":{}})"};
    });
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "g-r243", tmp.path.string(), mgr).is_ok());

    SessionConfig cfg;
    cfg.session_id = "agy-seal";
    cfg.ai_name = "emma";
    cfg.harness = Harness::Antigravity;
    cfg.account = "glenn";
    cfg.model = "gemini-3-pro";
    cfg.binary = "/bin/agy";
    cfg.account_home = tmp.path.string();
    cfg.project_dir = tmp.path.string();
    cfg.include_project_tools = false;
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    open_vendor_session(*mgr, host, "agy-seal", "agy-seal-root");
    CHECK(mgr->submit_prompt("agy-seal", "write a long reply", nullptr, false).is_ok());

    // Stream first partial chunk (held in `growing_text`, unsealed).
    host.enqueue_stdout_all(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"First half before command. "}}}})");
    CHECK(mgr->poll_session("agy-seal", 0, 1000).is_ok());
    CHECK(mgr->session("agy-seal")->growing_text == "First half before command. ");

    // Mid-turn user slash command `/usage` MUST seal `growing_text` FIRST so notice renders chronologically below!
    // (A reading is known, so the locked card has a line to show.)
    CHECK(mgr->apply_antigravity_quota_json(
                 "agy-seal", R"({"buckets":[{"modelId":"gemini-3-pro","remainingFraction":0.75}]})", 0)
              .is_ok());
    std::string usage_out;
    CHECK(mgr->submit_user_command("agy-seal", "/usage", &usage_out).is_ok());
    CHECK(usage_out == "**Usage**\nUsage 25% used");
    CHECK(mgr->session("agy-seal")->growing_text.empty());

    // Stream second chunk + end turn.
    host.enqueue_stdout_all(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Second half after command."}}}})");
    host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":1,"result":{"stopReason":"end_turn"}})");
    CHECK(mgr->poll_session("agy-seal", 0, 2000).is_ok());

    const auto& tr = mgr->session("agy-seal")->transcript;
    CHECK(tr.size() == 4);
    CHECK(tr[0].kind == SessionSnapshot::TranscriptItem::Kind::UserPrompt);
    CHECK(tr[1].kind == SessionSnapshot::TranscriptItem::Kind::AiText);
    CHECK(tr[1].text == "First half before command. ");
    CHECK(tr[2].kind == SessionSnapshot::TranscriptItem::Kind::Notice);
    CHECK(tr[2].text.find("**Usage**") != std::string::npos);
    CHECK(tr[3].kind == SessionSnapshot::TranscriptItem::Kind::AiText);
    CHECK(tr[3].text == "Second half after command.");
    std::printf("  PASS test_r243_seal_growing_text_before_mid_turn_commands\n");
}


void test_r249_antigravity_silent_empty_output_and_whitespace_reply_filter() {
    const TempDir tmp("r249");
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(fs, "r249", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "g-r249", tmp.path.string(), mgr).is_ok());

    SessionConfig cfg;
    cfg.session_id = "agy-silent";
    cfg.ai_name = "emma";
    cfg.harness = Harness::Antigravity;
    cfg.account = "person-google";
    cfg.account_has_fallback = true;
    cfg.binary = "/bin/agy";
    cfg.account_home = tmp.path.string();
    cfg.project_dir = tmp.path.string();
    cfg.include_project_tools = false;
    CHECK(mgr->create_or_update_session(cfg).is_ok());

    open_vendor_session(*mgr, host, "agy-silent", "agy-silent-root");
    // 1. Direct human prompt with zero tools and zero text MUST still surface ErrorCode::Harness!
    CHECK(mgr->submit_prompt("agy-silent", "Hello Emma", nullptr, false).is_ok());
    host.enqueue_stdout_all(
        R"({"jsonrpc":"2.0","id":3,"error":{"code":-32603,"message":"Agent executor error: model output must contain either output text or tool calls"}})");
    CHECK(mgr->poll_session("agy-silent", 0, 1000).is_ok());
    CHECK(mgr->session("agy-silent")->open_turn == 0);

    // The failed turn ended its host (take_host_spent): reap the exit, then the wake boots a fresh driver. The
    // rig answers the fresh boot's open with its own id, whatever the next request ids are.
    host.set_reply_handler([](std::string_view line) {
        JsonValue v;
        if (!parse_json(line, v).is_ok() || !v.get("id")) return std::vector<std::string>{};
        const std::string method = v.get_str("method").value_or("");
        const std::string id = v.get("id")->dump();
        if (method == "initialize") {
            return std::vector<std::string>{std::string(R"({"jsonrpc":"2.0","id":)") + id + R"(,"result":{}})"};
        }
        if (method == "session/load") {
            return std::vector<std::string>{std::string(R"({"jsonrpc":"2.0","id":)") + id +
                                            R"(,"result":{"sessionId":"agy-silent-root"}})"};
        }
        return std::vector<std::string>{};
    });
    CHECK(mgr->poll_session("agy-silent", 0, 1500).is_ok());
    // 2. Automated wake turn with empty model output MUST translate to clean Ok completion + preserve usage!
    CHECK(mgr->send_automated_wake("agy-silent", "Sub-agents finished.", 2000).is_ok());
    CHECK(mgr->poll_session("agy-silent", 0, 2001).is_ok());
    CHECK(mgr->poll_session("agy-silent", 0, 2002).is_ok());
    CHECK(mgr->session("agy-silent")->open_turn != 0);
    host.enqueue_stdout_all(
        R"({"jsonrpc":"2.0","id":6,"error":{"code":-32603,"message":"model output must contain either output text or tool calls","data":{"usage":{"inputTokens":3100,"outputTokens":0,"cachedReadTokens":2900}}}})");
    CHECK(mgr->poll_session("agy-silent", 0, 2100).is_ok());
    CHECK(mgr->session("agy-silent")->open_turn == 0);
    CHECK(!mgr->session("agy-silent")->driver_down);
    CHECK(mgr->session("agy-silent")->meter.has_value());
    // v1 backends.py acp_usage: the silent-steer inputTokens holds its cached reads (3100 - 2900).
    CHECK(mgr->session("agy-silent")->meter->tokens->input == 200);
    CHECK(mgr->session("agy-silent")->meter->tokens->cached_read.value_or(0) == 2900);

    // 3. Peer bus envelope turn (with leading [nexus: ...] system note) translates to clean Ok completion!
    CHECK(mgr->submit_prompt(
        "agy-silent",
        "[nexus: status note]\n\nNexus message from rowan (id 42)\n\nFYI landed.",
        nullptr, /*is_peer=*/false).is_ok());
    host.enqueue_stdout_all(
        R"({"jsonrpc":"2.0","id":7,"error":{"code":-32603,"message":"model output must contain either output text or tool calls"}})");
    CHECK(mgr->poll_session("agy-silent", 0, 3000).is_ok());
    CHECK(mgr->session("agy-silent")->open_turn == 0);
    CHECK(!mgr->session("agy-silent")->driver_down);

    // 4. Direct human prompt AFTER a tool call executed + standalone whitespace-only reply filtering:
    const std::size_t tr_before = mgr->session("agy-silent")->transcript.size();
    CHECK(mgr->submit_prompt("agy-silent", "Send bus ack and stop", nullptr, false).is_ok());
    host.enqueue_stdout_all(
        "{\"jsonrpc\":\"2.0\",\"method\":\"session/update\",\"params\":{\"update\":{\"sessionUpdate\":\"agent_message_chunk\",\"content\":{\"type\":\"text\",\"text\":\"  \\n\\t  \"}}}}");
    host.enqueue_stdout_all(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"update":{"sessionUpdate":"tool_call","toolCallId":"tc-bus-1","kind":"mcp","title":"nexus_bus_send"}}})");
    host.enqueue_stdout_all(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"update":{"sessionUpdate":"tool_call_update","toolCallId":"tc-bus-1","status":"completed"}}})");
    host.enqueue_stdout_all(
        R"({"jsonrpc":"2.0","id":8,"error":{"code":-32603,"message":"model output must contain either output text or tool calls"}})");
    CHECK(mgr->poll_session("agy-silent", 0, 4000).is_ok());
    CHECK(mgr->session("agy-silent")->open_turn == 0);
    CHECK(!mgr->session("agy-silent")->driver_down);
    CHECK(mgr->session("agy-silent")->transcript.size() == tr_before + 1);
    CHECK(mgr->session("agy-silent")->transcript.back().kind == SessionSnapshot::TranscriptItem::Kind::UserPrompt);

    // 5. Whitespace on a CONTINUED chunk (after mid-turn command cut) MUST be preserved verbatim!
    CHECK(mgr->submit_prompt("agy-silent", "Stream with cut", nullptr, false).is_ok());
    host.enqueue_stdout_all(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Word1"}}}})");
    CHECK(mgr->poll_session("agy-silent", 0, 5000).is_ok());
    CHECK(mgr->append_mid_turn_notice("agy-silent", "Mid-turn notice").is_ok());
    host.enqueue_stdout_all(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"   "}}}})");
    host.enqueue_stdout_all(
        R"({"jsonrpc":"2.0","id":9,"result":{"stopReason":"end_turn"}})");
    CHECK(mgr->poll_session("agy-silent", 0, 5100).is_ok());
    const auto& tr = mgr->session("agy-silent")->transcript;
    CHECK(tr.size() >= 3);
    CHECK(tr[tr.size() - 3].text == "Word1");
    CHECK(tr[tr.size() - 2].text == "Mid-turn notice");
    CHECK(tr[tr.size() - 1].kind == SessionSnapshot::TranscriptItem::Kind::AiText);
    CHECK(tr[tr.size() - 1].text == "   ");
    std::printf("  PASS test_r249_antigravity_silent_empty_output_and_whitespace_reply_filter\n");
}

void test_r250_antigravity_back_to_back_steer_fifo_no_midflight_cancel() {
    const TempDir tmp("r250");
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(fs, "r250", st::OpenOptions{}, store).is_ok());

    // Simulate real Antigravity physics: if a new session/prompt arrives while an earlier prompt is mid-generation
    // (not parked on background subagents!), Antigravity aborts the earlier prompt with an RPC error!
    bool agy_mid_generation = false;
    std::string active_prompt_rpc_id;
    std::vector<std::string> prompt_writes;
    bool mid_flight_abort_triggered = false;

    MockProcessHost host([&](std::string_view line) -> std::vector<std::string> {
        if (line.find("session/prompt") == std::string::npos) return {};
        prompt_writes.emplace_back(line);
        JsonValue req;
        CHECK(parse_json(line, req).is_ok());
        std::string new_id;
        if (auto s = req.get_str("id")) new_id = *s;
        else if (auto n = req.get_u64("id")) new_id = std::to_string(*n);
        std::vector<std::string> replies;
        if (agy_mid_generation && !active_prompt_rpc_id.empty()) {
            mid_flight_abort_triggered = true;
            replies.push_back("{\"jsonrpc\":\"2.0\",\"id\":\"" + active_prompt_rpc_id +
                              "\",\"error\":{\"code\":-32800,\"message\":\"prompt cancelled by concurrent session/prompt\"}}");
        }
        active_prompt_rpc_id = new_id;
        agy_mid_generation = true;
        return replies;
    });

    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "g-r250", tmp.path.string(), mgr).is_ok());

    SessionConfig cfg;
    cfg.session_id = "agy-fifo";
    cfg.ai_name = "emma";
    cfg.harness = Harness::Antigravity;
    cfg.binary = "/bin/agy";
    cfg.account_home = tmp.path.string();
    cfg.project_dir = tmp.path.string();
    cfg.include_project_tools = false;
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    // The session opens (session/new, id 2, answers sid-1) before the first prompt is written (row 2.3).
    open_vendor_session(*mgr, host, "agy-fifo", "sid-1");

    // 1. P0 (id: 3) opens, spawns background subagent, replies, and parks waiting on subagent at t=1300ms.
    std::uint64_t turn_id = 0;
    CHECK(mgr->submit_prompt("agy-fifo", "Run sprint workers", &turn_id, false).is_ok());
    CHECK(prompt_writes.size() == 1);

    host.enqueue_stdout_all(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"sid-1","update":{"sessionUpdate":"tool_call","toolCallId":"inv-1","name":"invoke_subagent","status":"in_progress","rawInput":{"Role":"Worker 1"}}}})");
    host.enqueue_stdout_all(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"sid-1","update":{"sessionUpdate":"tool_call_update","toolCallId":"inv-1","status":"completed"}}})");
    host.enqueue_stdout_all(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"sid-1","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Worker 1 running."}}}})");
    CHECK(mgr->poll_session("agy-fifo", 0, 1000).is_ok());
    CHECK(mgr->session("agy-fifo")->child_count == 1);

    // P0 parks on background subagent at t=1300ms (>= 1000 + 250ms).
    agy_mid_generation = false;
    CHECK(mgr->poll_session("agy-fifo", 0, 1300).is_ok());

    // 2. the person presses Enter on S1 ("Please give Stella your hydrogen WIP") then S2 ("So she can update the RESULTS.md")
    //    and S3 ("And ping Rowan") back-to-back while subagent is still running!
    CHECK(mgr->steer_open_turn("agy-fifo", "Please give Stella your hydrogen WIP", true, nullptr, 1310).is_ok());
    CHECK(mgr->steer_open_turn("agy-fifo", "So she can update the RESULTS.md", true, nullptr, 1320).is_ok());
    CHECK(mgr->steer_open_turn("agy-fifo", "And ping Rowan", true, nullptr, 1330).is_ok());

    // ONLY S1 was written; S2 and S3 are held safely in pending_steers (ZERO mid-flight abort!).
    CHECK(!mid_flight_abort_triggered);
    CHECK(prompt_writes.size() == 2);
    CHECK(prompt_writes[1].find("nexus-steer-1") != std::string::npos);
    CHECK(prompt_writes[1].find("Please give Stella your hydrogen WIP") != std::string::npos);
    CHECK(mgr->session("agy-fifo")->pending_steers.size() == 2);

    // 3. Antigravity hands off from parked P0 (id: 3 -> end_turn) to S1, and S1 thinks + runs a parent tool + replies.
    host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":3,"result":{"stopReason":"end_turn"}})");
    host.enqueue_stdout_all(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"sid-1","update":{"sessionUpdate":"agent_thought_chunk","content":{"type":"text","text":"Preparing WIP..."}}}})");
    host.enqueue_stdout_all(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"sid-1","update":{"sessionUpdate":"tool_call","toolCallId":"parent-tc-1","name":"nexus_bus_send","status":"in_progress"}}})");
    CHECK(mgr->poll_session("agy-fifo", 0, 1400).is_ok());
    CHECK(mgr->session("agy-fifo")->open_turn == turn_id);
    CHECK(prompt_writes.size() == 2); // S2 still held while parent tool runs!

    // Parent tool completes and S1 streams its reply at t=1500ms.
    host.enqueue_stdout_all(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"sid-1","update":{"sessionUpdate":"tool_call_update","toolCallId":"parent-tc-1","status":"completed"}}})");
    host.enqueue_stdout_all(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"sid-1","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Sent WIP to Stella."}}}})");
    CHECK(mgr->poll_session("agy-fifo", 0, 1500).is_ok());
    CHECK(prompt_writes.size() == 2); // Not settled yet!

    // 4. At t=1800ms (>= 1500 + 250ms), S1 parks on subagent wait -> driver IMMEDIATELY hands off to S2 (and NOT S3 yet!),
    //    even while background subagent emits `<sub_uuid>:<call_uuid>` tool calls!
    agy_mid_generation = false;
    host.enqueue_stdout_all(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"sid-1","update":{"sessionUpdate":"tool_call","toolCallId":"1755b521-9efe-498f-bf81-9f2aa8bc4245:sub-call-1","name":"project_shell","status":"in_progress"}}})");
    CHECK(mgr->poll_session("agy-fifo", 0, 1800).is_ok());
    CHECK(!mid_flight_abort_triggered);
    CHECK(prompt_writes.size() == 3);
    CHECK(prompt_writes[2].find("nexus-steer-2") != std::string::npos);
    CHECK(prompt_writes[2].find("So she can update the RESULTS.md") != std::string::npos);
    CHECK(mgr->session("agy-fifo")->pending_steers.size() == 1);

    // 5. Antigravity hands off from parked S1 ("nexus-steer-1" -> end_turn) to S2; S2 finishes and subagent finishes so S2 returns end_turn -> S3 IMMEDIATELY dispatches!
    host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":"nexus-steer-1","result":{"stopReason":"end_turn"}})");
    host.enqueue_stdout_all(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"sid-1","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Told Stella about RESULTS.md."}}}})");
    agy_mid_generation = false;
    host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":"nexus-steer-2","result":{"stopReason":"end_turn"}})");
    CHECK(mgr->poll_session("agy-fifo", 0, 2200).is_ok());
    CHECK(!mid_flight_abort_triggered);
    CHECK(prompt_writes.size() == 4);
    CHECK(prompt_writes[3].find("nexus-steer-3") != std::string::npos);
    CHECK(mgr->session("agy-fifo")->open_turn == turn_id);

    // 6. S3 completes -> turn closes cleanly with exact FIFO delivery [1, 2, 3] and zero refused/lost steers!
    host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":"nexus-steer-3","result":{"stopReason":"end_turn"}})");
    CHECK(mgr->poll_session("agy-fifo", 0, 2500).is_ok());
    CHECK(!mid_flight_abort_triggered);
    CHECK(!mgr->session("agy-fifo")->concurrent_steer_sent);
    CHECK(mgr->session("agy-fifo")->open_turn == 0);
    const std::vector<std::uint64_t> expected_order{1, 2, 3};
    CHECK(mgr->session("agy-fifo")->delivered_steers == expected_order);
    CHECK(mgr->session("agy-fifo")->refused_steers.empty());
    CHECK(mgr->session("agy-fifo")->child_count == 0);
    std::printf("  PASS test_r250_antigravity_back_to_back_steer_fifo_no_midflight_cancel\n");
}

void test_antigravity_ordered_stop_keeps_unwritten_peer_steers(bool scrub) {
    class TestRedactor final : public TurnStreamRedactor {
    public:
        std::string feed(std::string_view chunk) override {
            constexpr std::string_view marker = "synthetic-mask";
            std::string text(chunk);
            if (const auto at = text.find(marker); at != std::string::npos) {
                text.replace(at, marker.size(), "[masked]");
            }
            return text;
        }
        std::string finish() override { return {}; }
        bool mark_cut() override { return false; }
        std::vector<std::size_t> take_cuts() override { return {}; }
        bool holds_input() const override { return false; }
    };

    const TempDir tmp("agy-stop-steers");
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(fs, "agy-stop-steers", st::OpenOptions{}, store).is_ok());

    std::vector<std::string> prompts;
    MockProcessHost host([&](std::string_view line) -> std::vector<std::string> {
        if (line.find("session/prompt") != std::string_view::npos) prompts.emplace_back(line);
        if (line.find("session/load") != std::string_view::npos) {
            return {R"({"jsonrpc":"2.0","id":2,"result":{"sessionId":"agy-session"}})"};
        }
        return {};
    });
    constexpr const char* sid = "agy-stop-steers";
    const char* in_flight = scrub ? "peer steer already written synthetic-mask" : "peer steer already written";
    const char* first_waiting = scrub ? "first unwritten peer steer synthetic-mask" : "first unwritten peer steer";
    const char* first_stored = scrub ? "first unwritten peer steer [masked]" : first_waiting;
    constexpr const char* second_waiting = "second unwritten peer steer";
    constexpr const char* person_steer = "still waiting for a person steer";
    const char* next_prompt = scrub ? "queued person prompt synthetic-mask" : "queued person prompt";
    const char* next_stored = scrub ? "queued person prompt [masked]" : next_prompt;
    constexpr const char* go_on = "The session was interrupted. Please continue";
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, sid, tmp.path.string(), mgr).is_ok());
    if (scrub) mgr->set_turn_redactor_factory([] { return std::make_unique<TestRedactor>(); });

    SessionConfig cfg;
    cfg.session_id = sid;
    cfg.ai_name = "ada";
    cfg.harness = Harness::Antigravity;
    cfg.binary = "/bin/agy";
    cfg.account_home = tmp.path.string();
    cfg.project_dir = tmp.path.string();
    cfg.include_project_tools = false;
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    open_vendor_session(*mgr, host, sid, "agy-session", 1000);
    CHECK(mgr->submit_prompt(sid, "original open prompt", nullptr, false, 1100).is_ok());
    host.enqueue_stdout_all(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"agy-session","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Checking the result."}}}})");
    CHECK(mgr->poll_session(sid, 0, 1200).is_ok());
    CHECK(mgr->poll_session(sid, 0, 1500).is_ok());  // The open prompt is ready for a steer.

    CHECK(mgr->steer_bus_turn(sid, in_flight, BusGive{41, 1}).is_ok());
    CHECK(mgr->steer_bus_turn(sid, first_waiting, BusGive{41, 2}).is_ok());
    CHECK(mgr->steer_bus_turn(sid, second_waiting, BusGive{41, 3}).is_ok());
    CHECK(mgr->steer_open_turn(sid, person_steer, true, nullptr, 1505).is_ok());
    CHECK(mgr->submit_prompt(sid, next_prompt, nullptr, false, 1510).is_ok());
    CHECK(prompts.size() == 2 && prompts.back().find(in_flight) != std::string::npos);
    CHECK(prompts.back().find("nexus-steer-1") != std::string::npos);
    CHECK(mgr->session(sid)->in_flight_steers.size() == 1);
    CHECK(mgr->session(sid)->pending_steers.size() == 3);
    CHECK(mgr->session(sid)->pending_steers[0].text == first_waiting);
    CHECK(mgr->session(sid)->pending_steers[1].text == second_waiting);
    // An ordinary queued prompt is already scrubbed. The pending steer keeps its transport text while it is live.
    CHECK(mgr->session(sid)->queue.size() == 1 && mgr->session(sid)->queue.front().text == next_stored);

    std::uint64_t now = 1600;
    bool checked_park = false;
    mgr->end_drivers([&] {
        if (!checked_park) {
            // The first clock read follows parking and precedes even the first reap.
            // A server killed here recovers this record, not the final driver-end commit.
            st::Bytes raw;
            SessionSnapshot parked;
            CHECK(store->try_get_bytes(DriverSessionManager::kSessionKind, sid, raw));
            CHECK(decode_session_record(st::ByteSpan(raw), parked).is_ok());
            CHECK(parked.open_turn != 0 && parked.pending_steers.empty());
            CHECK(std::count_if(parked.queue.begin(), parked.queue.end(), [&](const auto& prompt) {
                return !prompt.is_peer && prompt.text == person_steer;
            }) == 1);
            checked_park = true;
        }
        return now;
    }, [&](int ms) {
        now += static_cast<std::uint64_t>(ms);
        host.exit_all(0);
    });
    CHECK(checked_park);
    mgr->shutdown();
    mgr.reset();
    CHECK(prompts.size() == 2);
    CHECK(open_test_mgr(*store, host, sid, tmp.path.string(), mgr, {}, ++now).is_ok());
    CHECK(mgr->session(sid)->open_turn == 0);
    const auto& queue = mgr->session(sid)->queue;
    CHECK(queue.size() == 5);
    CHECK(queue[0].is_wake && queue[0].text == go_on);
    CHECK(queue[1].is_peer && queue[1].text == first_stored);
    CHECK(queue[2].is_peer && queue[2].text == second_waiting);
    CHECK(!queue[3].is_peer && !queue[3].is_wake && queue[3].text == person_steer);
    CHECK(!queue[4].is_peer && !queue[4].is_wake && queue[4].text == next_stored);

    // Let the normal owed-work path load the saved vendor session. Finish each request using its actual wire ID.
    for (int tick = 0; tick < 5 && prompts.size() == 2; ++tick) CHECK(mgr->poll_session(sid, 0, ++now).is_ok());
    std::size_t expected_count = 3;
    for (const char* expected : {go_on, first_stored, second_waiting, person_steer, next_stored}) {
        CHECK(prompts.size() == expected_count);
        ++expected_count;
        CHECK(prompts.back().find(expected) != std::string::npos);
        CHECK(mgr->session(sid)->open_turn != 0);
        JsonValue request;
        CHECK(parse_json(prompts.back(), request).is_ok());
        const auto id = request.get_u64("id");
        CHECK(id.has_value());
        host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + std::to_string(*id) +
                                R"(,"result":{"stopReason":"end_turn"}})");
        CHECK(mgr->poll_session(sid, 0, ++now).is_ok());
    }
    CHECK(prompts.size() == 7 && mgr->session(sid)->queue.empty() && mgr->session(sid)->open_turn == 0);
    for (const char* body : {in_flight, first_stored, second_waiting, person_steer, next_stored}) {
        CHECK(std::count_if(prompts.begin(), prompts.end(), [body](const auto& line) {
            return line.find(body) != std::string::npos;
        }) == 1);
    }
    if (scrub) {
        // The only unmasked wire occurrence belongs to the live steer sent before shutdown.
        CHECK(std::count_if(prompts.begin(), prompts.end(), [](const auto& line) {
            return line.find("synthetic-mask") != std::string::npos;
        }) == 1);
    }
}

void test_r251_antigravity_agents_manage_subagents_kill_and_kill_all() {
    HarnessAdapter agy(Harness::Antigravity);
    std::vector<proto::DriverMessage> evs;

    CHECK(agy.feed_vendor_line(R"({"jsonrpc":"2.0","id":2,"result":{"sessionId":"root-sid"}})", 1, evs, 100).is_ok());
    CHECK(agy.vendor_session_id() == "root-sid");

    // 1. Spawn 3 workers with bareACP tool_call_update (only toolCallId + status); labels MUST be Role (never Prompt).
    CHECK(agy.feed_vendor_line(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root-sid","update":{"sessionUpdate":"tool_call","toolCallId":"inv-a","name":"invoke_subagent","status":"in_progress","rawInput":{"Role":"Card Worker A","Prompt":"DO NOT SHOW PROMPT"}}}})",
        1, evs, 110).is_ok());
    CHECK(agy.active_child_count() == 0);
    CHECK(agy.feed_vendor_line(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root-sid","update":{"sessionUpdate":"tool_call","toolCallId":"inv-b","name":"invoke_subagent","status":"in_progress","rawInput":{"Role":"Card Worker B","Prompt":"DO NOT SHOW PROMPT"}}}})",
        1, evs, 120).is_ok());
    CHECK(agy.feed_vendor_line(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root-sid","update":{"sessionUpdate":"tool_call","toolCallId":"inv-c","name":"invoke_subagent","status":"in_progress","rawInput":{"Role":"Card Worker C"}}}})",
        1, evs, 130).is_ok());
    CHECK(agy.feed_vendor_line(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root-sid","update":{"sessionUpdate":"tool_call_update","toolCallId":"inv-a","status":"completed"}}})",
        1, evs, 140).is_ok());
    CHECK(agy.feed_vendor_line(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root-sid","update":{"sessionUpdate":"tool_call_update","toolCallId":"inv-b","status":"completed"}}})",
        1, evs, 150).is_ok());
    // Refused invoke_subagent ("failed") MUST NOT increment running count!
    CHECK(agy.feed_vendor_line(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root-sid","update":{"sessionUpdate":"tool_call_update","toolCallId":"inv-refused","name":"invoke_subagent","status":"failed","rawInput":{"Role":"Bad"}}}})",
        1, evs, 155).is_ok());
    CHECK(agy.feed_vendor_line(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root-sid","update":{"sessionUpdate":"tool_call_update","toolCallId":"inv-c","status":"completed"}}})",
        1, evs, 160).is_ok());
    // Foreign sessionId MUST be ignored!
    CHECK(agy.feed_vendor_line(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"other-sid","update":{"sessionUpdate":"tool_call_update","toolCallId":"inv-z","name":"invoke_subagent","status":"completed","rawInput":{"Role":"Stranger"}}}})",
        1, evs, 165).is_ok());

    CHECK(agy.active_child_count() == 3);
    const std::vector<std::string> expected3{"Card Worker A", "Card Worker B", "Card Worker C"};
    CHECK(agy.active_child_labels() == expected3);

    // 2. Worker A makes a forwarded subagent tool call (`<conv_uuid>:<call_uuid>`), mapping its ConversationId.
    CHECK(agy.feed_vendor_line(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root-sid","update":{"sessionUpdate":"tool_call","toolCallId":"11111111-1111-1111-1111-111111111111:call-1","name":"project_shell","status":"in_progress"}}})",
        1, evs, 170).is_ok());

    // 3. `manage_subagents(Action="list")` and failed `manage_subagents(Action="kill")` MUST NOT change count!
    CHECK(agy.feed_vendor_line(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root-sid","update":{"sessionUpdate":"tool_call_update","toolCallId":"mg-list","name":"manage_subagents","status":"completed","rawInput":{"Action":"list"}}}})",
        1, evs, 180).is_ok());
    CHECK(agy.feed_vendor_line(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root-sid","update":{"sessionUpdate":"tool_call_update","toolCallId":"mg-fail","name":"manage_subagents","status":"failed","rawInput":{"Action":"kill","ConversationIds":["11111111-1111-1111-1111-111111111111"]}}}})",
        1, evs, 185).is_ok());
    CHECK(agy.active_child_count() == 3);

    // 4. `manage_subagents(Action="kill", ConversationIds=[...])` kills mapped Worker A AND unmapped 1-card Worker B!
    CHECK(agy.feed_vendor_line(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root-sid","update":{"sessionUpdate":"tool_call","toolCallId":"mg-k1","name":"manage_subagents","status":"in_progress","rawInput":{"Action":"kill","ConversationIds":["11111111-1111-1111-1111-111111111111","22222222-2222-2222-2222-222222222222"]}}}})",
        1, evs, 190).is_ok());
    CHECK(agy.active_child_count() == 3); // Still in_progress!
    CHECK(agy.feed_vendor_line(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root-sid","update":{"sessionUpdate":"tool_call_update","toolCallId":"mg-k1","status":"completed"}}})",
        1, evs, 195).is_ok());
    CHECK(agy.active_child_count() == 1);
    const std::vector<std::string> expected1{"Card Worker C"};
    CHECK(agy.active_child_labels() == expected1);

    // Duplicate kill of already-killed ConversationId MUST be idempotent (never underflow or kill Worker C!).
    CHECK(agy.feed_vendor_line(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root-sid","update":{"sessionUpdate":"tool_call_update","toolCallId":"mg-dup","name":"manage_subagents","status":"completed","rawInput":{"Action":"kill","ConversationIds":["11111111-1111-1111-1111-111111111111"]}}}})",
        1, evs, 200).is_ok());
    CHECK(agy.active_child_count() == 1);

    // 5. Simulate 272 1-card workers spawned and killed via `Action="kill"` -> count MUST stay bounded (0), NEVER +272!
    for (int i = 0; i < 272; ++i) {
        const std::string inv_id = "card-inv-" + std::to_string(i);
        const std::string kill_id = "card-kill-" + std::to_string(i);
        const std::string conv_id = "card-conv-uuid-" + std::to_string(i);
        CHECK(agy.feed_vendor_line(
            "{\"jsonrpc\":\"2.0\",\"method\":\"session/update\",\"params\":{\"sessionId\":\"root-sid\",\"update\":{\"sessionUpdate\":\"tool_call_update\",\"toolCallId\":\"" +
                inv_id + "\",\"name\":\"invoke_subagent\",\"status\":\"completed\",\"rawInput\":{\"Role\":\"Card " + std::to_string(i) + "\"}}}}",
            1, evs, 300 + static_cast<std::uint64_t>(i)).is_ok());
        CHECK(agy.active_child_count() == 2); // Worker C + current card worker
        CHECK(agy.feed_vendor_line(
            "{\"jsonrpc\":\"2.0\",\"method\":\"session/update\",\"params\":{\"sessionId\":\"root-sid\",\"update\":{\"sessionUpdate\":\"tool_call_update\",\"toolCallId\":\"" +
                kill_id + "\",\"name\":\"manage_subagents\",\"status\":\"completed\",\"rawInput\":{\"Action\":\"kill\",\"ConversationIds\":[\"" + conv_id + "\"]}}}}",
            1, evs, 600 + static_cast<std::uint64_t>(i)).is_ok());
        CHECK(agy.active_child_count() == 1); // Back to just Worker C!
    }

    // 6. `Action="list"` with live roster reconciles active vs idle subagents while preserving Roles,
    //    and `send_message(Recipient=...)` re-activates an idle worker with its saved Role!
    CHECK(agy.feed_vendor_line(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root-sid","update":{"sessionUpdate":"tool_call_update","toolCallId":"inv-json","name":"invoke_subagent","status":"completed","rawInput":{"Role":"Persistent Worker 1"},"rawOutput":{"conversationId":"conv-pw-1"}}}})",
        1, evs, 910).is_ok());
    CHECK(agy.active_child_count() == 2); // Worker C + Persistent Worker 1

    CHECK(agy.feed_vendor_line(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root-sid","update":{"sessionUpdate":"tool_call_update","toolCallId":"mg-list-roster","name":"manage_subagents","status":"completed","rawInput":{"Action":"list"},"rawOutput":{"subagents":[{"conversationId":"conv-pw-1","state":"idle"},{"conversationId":"conv-pw-2","role":"Persistent Worker 2","state":"running"}]}}}})",
        1, evs, 920).is_ok());
    CHECK(agy.active_child_count() == 1);
    CHECK(agy.active_child_labels() == std::vector<std::string>{"Persistent Worker 2"});

    // Re-wake idle conv-pw-1 via send_message(Recipient="conv-pw-1") -> count becomes 2 and Role "Persistent Worker 1" is preserved!
    CHECK(agy.feed_vendor_line(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root-sid","update":{"sessionUpdate":"tool_call","toolCallId":"sm-1","name":"send_message","status":"in_progress","rawInput":{"Recipient":"conv-pw-1","Message":"Next brief"}}}})",
        1, evs, 930).is_ok());
    CHECK(agy.feed_vendor_line(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root-sid","update":{"sessionUpdate":"tool_call_update","toolCallId":"sm-1","status":"completed"}}})",
        1, evs, 935).is_ok());
    CHECK(agy.active_child_count() == 2);
    const std::vector<std::string> expected_reconciled{"Persistent Worker 2", "Persistent Worker 1"};
    CHECK(agy.active_child_labels() == expected_reconciled);

    // Subagent forwarded MCP tool call (`conv-pw-1:mcp-9`) MUST NOT mark parent has_active_mcp_call()!
    CHECK(!agy.has_active_mcp_call());
    CHECK(agy.feed_vendor_line(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root-sid","update":{"sessionUpdate":"tool_call","toolCallId":"conv-pw-1:mcp-9","kind":"mcp","title":"nexus_ssh"}}})",
        1, evs, 940).is_ok());
    CHECK(!agy.has_active_mcp_call());

    // 7. `Action="kill_all"` clears all running workers to 0!
    CHECK(agy.feed_vendor_line(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root-sid","update":{"sessionUpdate":"tool_call_update","toolCallId":"mg-ka","name":"manage_subagents","status":"completed","rawInput":{"Action":"kill_all"}}}})",
        1, evs, 1000).is_ok());
    CHECK(agy.active_child_count() == 0);
    CHECK(agy.active_child_labels().empty());
    std::printf("  PASS test_r251_antigravity_agents_manage_subagents_kill_and_kill_all\n");
}

void test_zero_alloc_steady_state_line_scanner_and_adversarial() {
    proto::LineReader scanner(4096);

    // Warm up split-line buffer once (outside zero-alloc measurement) with one multi-chunk line.
    int warm_seen = 0;
    CHECK(scanner.scan(R"({"warm":)", [&](std::string_view) { ++warm_seen; return Status::ok(); }).is_ok());
    CHECK(scanner.scan("true}\r\n", [&](std::string_view sv) {
        CHECK(sv == R"({"warm":true})");
        ++warm_seen;
        return Status::ok();
    }).is_ok());
    CHECK(warm_seen == 1);

    // Steady state: 3,000 whole lines + 1,000 split lines with CRLF -> MUST incur ZERO heap allocations!
    const std::string single_batch =
        "{\"id\":1}\n{\"id\":2}\r\n{\"id\":3}\n";
    const std::string part_a = "{\"split\":";
    const std::string part_b = "123}\r\n";

    std::size_t count = 0;
    g_alloc_count = 0;
    g_count_allocs = true;
    for (int i = 0; i < 1000; ++i) {
        Status s1 = scanner.scan(single_batch, [&](std::string_view sv) {
            (void)sv.size();
            ++count;
            return Status::ok();
        });
        Status s2 = scanner.scan(part_a, [&](std::string_view) { return Status::ok(); });
        Status s3 = scanner.scan(part_b, [&](std::string_view sv) {
            if (sv.size() != 13) return Status::failed("unexpected split length");
            ++count;
            return Status::ok();
        });
        if (!s1.is_ok() || !s2.is_ok() || !s3.is_ok()) {
            g_count_allocs = false;
            CHECK(false);
        }
    }
    g_count_allocs = false;
    CHECK(count == 4000);
#if !NEXUS_DRIVERS_SANITIZER
    CHECK(g_alloc_count == 0);
#endif

    // Adversarial oversized frame exceeding max_line_bytes is recorded (no reader error; the driver manager decides
    // what it means), its bytes are not held, and the buffer is cleared.
    proto::LineReader tight(32);
    const std::string too_big(40, 'x');
    CHECK(tight.scan(too_big, [&](std::string_view) { return Status::ok(); }).is_ok());
    CHECK(tight.buffered_bytes() == 0 && tight.discarding());
    std::printf("  PASS test_zero_alloc_steady_state_line_scanner_and_adversarial\n");
}


void test_v1_0_38_to_42_ports_and_slice2_inline_fixes() {
    CHECK(!SessionConfig{}.native_bus_sender);
    // 1. Inline #1: missing native_bus_sender field in serialized JSON defaults to false.
    {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "legacy", st::OpenOptions{}, store).is_ok());
        const std::string raw = R"({"session_id":"s-legacy","ai_name":"emma","harness":"claude"})";
        CHECK(store->transact([&](st::Transaction& tx) {
            return tx.put("driver_session", "s-legacy",
                          st::Bytes(reinterpret_cast<const std::uint8_t*>(raw.data()),
                                    reinterpret_cast<const std::uint8_t*>(raw.data()) + raw.size()),
                          st::SchemaVersion{1, 0, 1});
        }).is_ok());
        MockProcessHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "g-leg", "/srv", mgr).is_ok());
        CHECK(mgr->session("s-legacy") != nullptr);
        CHECK(!mgr->session("s-legacy")->config.native_bus_sender);
        CHECK(!SessionConfig{}.native_bus_sender);

        // Fresh SessionConfig{} fails closed (no nexus_bus_send prompt), while explicit cfg.native_bus_sender = true enables it.
        TempDir nbs_tmp("nbs-cfg");
        const fs::path repo_dir = nbs_tmp.path / "ai-home";
        const fs::path room_default = nbs_tmp.path / "room-default";
        const fs::path room_enabled = nbs_tmp.path / "room-enabled";
        fs::create_directories(repo_dir);
        fs::create_directories(room_default);
        fs::create_directories(room_enabled);
#if !defined(_WIN32)
        ::chmod(room_default.c_str(), 0700);
        ::chmod(room_enabled.c_str(), 0700);
#endif
        auto run_git_cmd = [&](const std::vector<std::string>& args) {
            GitExecResult gres;
            CHECK(run_git_direct(repo_dir.string(), args, gres).is_ok());
            CHECK(gres.exit_status == 0);
        };
        run_git_cmd({"init"});
        run_git_cmd({"config", "user.name", "Test"});
        run_git_cmd({"config", "user.email", "test@example.com"});
        write_text_file(repo_dir / "README.md", "Committed README.\n");
        run_git_cmd({"add", "README.md"});
        run_git_cmd({"commit", "-m", "init"});

        CommittedInstructionsRequest ireq;
        ireq.ai_name = "emma";
        ireq.harness = "antigravity";
        ireq.model = "gemini";
        ireq.pronouns = "she/her";
        ireq.home_repo_dir = repo_dir.string();
        ireq.prefix = "Standing prefix.";
        ireq.files = {"README.md"};

        SessionConfig cfg_closed;
        cfg_closed.session_id = "s-closed";
        cfg_closed.ai_name = "emma";
        cfg_closed.harness = Harness::Antigravity;
        cfg_closed.binary = "/bin/agy";
        cfg_closed.account_home = room_default.string();
        cfg_closed.project_dir = nbs_tmp.path.string();
        CHECK(!cfg_closed.native_bus_sender);
        CHECK(mgr->create_or_update_session(cfg_closed).is_ok());
        CHECK(mgr->load_instructions_and_room("s-closed", ireq).is_ok());
        CHECK(mgr->start_driver("s-closed").is_ok());  // the start writes the room, from the text it composes
        const std::string worker_closed = read_text_file(room_default / "room/tab-s-closed/.agents/agents/nexus-worker/agent.md");
        CHECK(!worker_closed.empty());
        CHECK(worker_closed.find("Use nexus_bus_send") == std::string::npos);

        SessionConfig cfg_open;
        cfg_open.session_id = "s-open";
        cfg_open.ai_name = "emma";
        cfg_open.harness = Harness::Antigravity;
        cfg_open.binary = "/bin/agy";
        cfg_open.account_home = room_enabled.string();
        cfg_open.project_dir = nbs_tmp.path.string();
        cfg_open.native_bus_sender = true;
        CHECK(mgr->create_or_update_session(cfg_open).is_ok());
        CHECK(mgr->load_instructions_and_room("s-open", ireq).is_ok());
        CHECK(mgr->start_driver("s-open").is_ok());
        const std::string worker_open = read_text_file(room_enabled / "room/tab-s-open/.agents/agents/nexus-worker/agent.md");
        CHECK(!worker_open.empty());
        CHECK(worker_open.find("Use nexus_bus_send") != std::string::npos);
        // The committed definition and its home line reach the worker; the AI's own sub-agent line does not.
        CHECK(worker_open.find("Committed README.") != std::string::npos);
        CHECK(worker_open.find("invoke_subagent") == std::string::npos);

        // As the engine runs it: a stored session that never heard of the setting is told of the tools its endpoint serves,
        // and of the nova-* commands that they replace, and of no tool it does not have.
        mgr->set_served_tools([](const SessionConfig&) { return std::set<std::string>{"nexus_bus_send", "nexus_cairn"}; });
        const fs::path room_served = nbs_tmp.path / "room-served";
        fs::create_directories(room_served);
#if !defined(_WIN32)
        ::chmod(room_served.c_str(), 0700);
#endif
        SessionConfig cfg_served = cfg_closed;
        cfg_served.session_id = "s-served";
        cfg_served.account_home = room_served.string();
        CHECK(mgr->create_or_update_session(cfg_served).is_ok());
        CHECK(mgr->load_instructions_and_room("s-served", ireq).is_ok());
        CHECK(mgr->start_driver("s-served").is_ok());
        const std::string worker_served = read_text_file(room_served / "room/tab-s-served/.agents/agents/nexus-worker/agent.md");
        CHECK(worker_served.find("Use nexus_bus_send to send or reply as yourself.") != std::string::npos);
        CHECK(worker_served.find("\n\nInside nexus, use the nexus MCP tools, not the nova-* commands.") != std::string::npos);
        CHECK(worker_served.find("- `nova-cairn` -> nexus_cairn") != std::string::npos);
        CHECK(worker_served.find("nexus_sprint") == std::string::npos);
        mgr->set_served_tools(nullptr);
    }

    // 2. Inline #2 + #3 + v1.0.38 (5f22e58f): mid-turn progress clears OutOfCredits immediately,
    // seal_growing_text drops standalone whitespace when non-continuing, and ChildAgents 1->0
    // only arms wake_pending when wake_required == true!
    {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "v138", st::OpenOptions{}, store).is_ok());
        MockProcessHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "g1", "/srv", mgr).is_ok());

        SessionConfig cfg;
        cfg.session_id = "s1";
        cfg.ai_name = "emma";
        cfg.harness = Harness::Mock;
        cfg.account = "codex-main";
        cfg.binary = "/bin/mock";
        CHECK(mgr->create_or_update_session(cfg).is_ok());

        std::uint64_t t1 = 0;
        CHECK(mgr->submit_prompt("s1", "hello", &t1, false).is_ok());
        // Simulate mid-turn whitespace-only growing text before slash command: must be dropped!
        host.enqueue_stdout_all(proto::encode_driver_message(proto::Text{t1, "   \n\t  "}));
        CHECK(mgr->poll_session("s1", 0, 100).is_ok());
        CHECK(mgr->seal_growing_text("s1").is_ok());
        CHECK(mgr->session("s1")->growing_text.empty());
        CHECK(!mgr->session("s1")->growing_continuing);
        CHECK(mgr->session("s1")->transcript.size() == 1); // only UserPrompt, whitespace AiText dropped!

        // Hit UsageLimit on turn 1 -> credits.out() == true, driver_down == true.
        proto::Error lim;
        lim.turn = t1;
        lim.code = proto::ErrorCode::UsageLimit;
        lim.resets_at = 5;
        host.enqueue_stdout_all(proto::encode_driver_message(lim));
        CHECK(mgr->poll_session("s1", 0, 1000).is_ok());
        CHECK(mgr->session("s1")->credits.out());

        // Advance past resetAt (5000ms) -> check_reset_auto_wakes opens turn 2!
        const auto woke = mgr->check_reset_auto_wakes(6000);
        CHECK(woke.size() == 1 && woke[0] == "s1");
        const std::uint64_t t2 = mgr->session("s1")->open_turn;
        CHECK(t2 != 0);
        // Still out after the reset until a turn answers (v1 credits.h:91-94); a quota row at 100% changes nothing
        // (v1 supervisor.cpp:1299-1306); real Text progress from the open turn is the answer -> clears credits.out()!
        host.enqueue_stdout_all(proto::encode_driver_message(proto::Quota{300, 100, "gpt", 50, false}));
        CHECK(mgr->poll_session("s1", 0, 7000).is_ok());
        CHECK(mgr->session("s1")->credits.out());
        host.enqueue_stdout_all(proto::encode_driver_message(proto::Text{t2, "real progress"}));
        CHECK(mgr->poll_session("s1", 0, 7100).is_ok());
        CHECK(!mgr->session("s1")->credits.out());

        // Spawn child (count=1), close turn, then send ChildAgents{0, {}, false} (unrequired wake) -> wake_pending stays false!
        host.enqueue_stdout_all(proto::encode_driver_message(proto::ChildAgents{1, {"w1"}, false, {}, {}}));
        host.enqueue_stdout_all(proto::encode_driver_message(proto::Done{t2, proto::Outcome::Ok, {}, {}}));
        CHECK(mgr->poll_session("s1", 0, 7200).is_ok());
        CHECK(mgr->session("s1")->open_turn == 0 && mgr->session("s1")->child_count == 1);
        CHECK(!mgr->session("s1")->wake_pending);

        host.enqueue_stdout_all(proto::encode_driver_message(proto::ChildAgents{0, {}, false, {}, {}}));
        CHECK(mgr->poll_session("s1", 0, 7300).is_ok());
        CHECK(mgr->session("s1")->child_count == 0);
        CHECK(!mgr->session("s1")->wake_pending);

        // Now spawn child and finish with wake_required = true, no turn open and nothing holding the account: the
        // driver's wake opens a wake turn at once (v1 drivers write `wake` here; supervisor.cpp:1475-1498).
        host.enqueue_stdout_all(proto::encode_driver_message(proto::ChildAgents{1, {"w2"}, false, {}, {}}));
        CHECK(mgr->poll_session("s1", 0, 7400).is_ok());
        host.enqueue_stdout_all(proto::encode_driver_message(proto::ChildAgents{0, {}, true, {}, {}}));
        CHECK(mgr->poll_session("s1", 0, 7500).is_ok());
        CHECK(mgr->session("s1")->open_turn != 0 && mgr->session("s1")->open_turn_is_wake);
        CHECK(!mgr->session("s1")->wake_pending);
    }

    // 3. v1.0.39 (24b480cb): steered pasted images attached on Antigravity session/prompt!
    {
        TempDir tmp("steer-img");
        const std::string hex24 = "0123456789abcdef01234567";
        const fs::path img_dir = tmp.path / "incoming" / hex24;
        fs::create_directories(img_dir);
#if !defined(_WIN32)
        ::chmod((tmp.path / "incoming").c_str(), 0700);
        ::chmod(img_dir.c_str(), 0700);
#endif
        // Minimal valid 1x1 PNG header + IEND
        const std::uint8_t png1x1[] = {
            0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A,
            0x00, 0x00, 0x00, 0x0D, 'I', 'H', 'D', 'R',
            0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
            0x08, 0x02, 0x00, 0x00, 0x00, 0x90, 0x77, 0x53, 0xDE
        };
        {
            std::ofstream out(img_dir / "shot.png", std::ios::binary);
            out.write(reinterpret_cast<const char*>(png1x1), sizeof(png1x1));
        }
        HarnessAdapter agy(Harness::Antigravity);
        agy.set_image_scope(CodexImageScope{tmp.path.string(), "", {}});
        const std::string steer_json = agy.encode_steer(9, 1, 42, "sid-agy",
                                                        "check incoming/" + hex24 + "/shot.png please");
        CHECK(steer_json.find(R"("type":"image")") != std::string::npos);
        CHECK(steer_json.find(R"("mimeType":"image/png")") != std::string::npos);
        // Claude is given it too, after the words, in its own shape: with a new prompt and with one sent into a turn.
        const std::string named = "check incoming/" + hex24 + "/shot.png please";
        HarnessAdapter claude(Harness::Claude);
        claude.set_image_scope(CodexImageScope{tmp.path.string(), "", {}});
        for (const auto& line : {claude.encode_turn_start(1, 1, "sid", named, "", ""), claude.encode_steer(2, 1, 43, "sid", named)}) {
            const auto words = line.find("{\"text\":\"" + named + "\",\"type\":\"text\"}");
            const auto image = line.find(R"("source":{"data":"iVBORw0KGgo)");
            CHECK(words != std::string::npos && image != std::string::npos && words < image);
            CHECK(line.find(R"("media_type":"image/png","type":"base64"},"type":"image"}])") != std::string::npos);
        }
        // One past 2000 pixels a side that cannot be made smaller (it holds no pixels) goes as its path, which the text says; four
        // of 3.5 MB go together. What is made smaller: prompt_images_test.cpp.
        const auto place = [&](const std::string& name, std::uint32_t side, std::size_t bytes) {
            std::string file(reinterpret_cast<const char*>(png1x1), sizeof(png1x1));
            for (int i = 0; i < 4; ++i) file[16 + i] = file[20 + i] = static_cast<char>(side >> (24 - 8 * i));
            file.resize(std::max(file.size(), bytes), '\0');
            std::ofstream(img_dir / name, std::ios::binary) << file;
            return "incoming/" + hex24 + "/" + name + "\n";
        };
        const auto images = [](const std::string& line) {
            std::size_t n = 0;
            for (auto at = line.find(R"("type":"image")"); at != line.npos; at = line.find(R"("type":"image")", at + 1)) ++n;
            return n;
        };
        const auto wide = claude.encode_turn_start(4, 3, "sid", place("wide.png", 2001, 0) + place("fits.png", 2000, 0), "", "");
        CHECK(images(wide) == 1 && wide.find("wide.png could not be given as an image: no image tool on this machine could read this PNG") != std::string::npos);
        std::string four;
        for (int i = 0; i < 4; ++i) four += place("big" + std::to_string(i) + ".png", 100, 3500u * 1024u);
        const auto many = claude.encode_turn_start(5, 4, "sid", four + "which one?", "", "");
        CHECK(images(many) == 4 && many.find("(nexus:") == std::string::npos);
        CHECK(many.find("which one?") != std::string::npos && many.size() < max_write_line_bytes(Harness::Claude));
        for (const std::string& plain : {std::string("hello"), "see incoming/" + hex24 + "/gone.png"}) {
            CHECK(claude.encode_turn_start(3, 2, "sid", plain, "", "").find("\"content\":\"" + plain + "\"") != std::string::npos);
        }
    }

    // 4. v1.0.41 (63e052dd): Antigravity .gemini/config/config.json useAiCredits + dust credit filtering!
    {
        TempDir tmp("agy-g1");
        AntigravityRoomConfig rc;
        rc.home_dir = tmp.path.string();
        rc.project_dir = tmp.path.string();
        rc.include_project_tools = false;
        CHECK(write_antigravity_room(rc).is_ok());
        CHECK(antigravity_use_g1_credits_enabled(tmp.path.string()));
        std::string ctxt;
        {
            std::ifstream cf(tmp.path / ".gemini" / "config" / "config.json");
            ctxt.assign(std::istreambuf_iterator<char>(cf), std::istreambuf_iterator<char>());
        }
        CHECK(ctxt.find(R"("useAiCredits":true)") != std::string::npos);

        // Dust credit balance below minimumCreditAmountForUsage MUST NOT report has_fallback_credits!
        std::vector<proto::Quota> q_dust;
        CHECK(parse_antigravity_quota_json(
            R"({"availableCredits":[{"creditAmount":5,"minimumCreditAmountForUsage":25}],"buckets":[{"modelId":"gemini-3","usedPercent":100}]})",
            1000, q_dust).is_ok());
        CHECK(q_dust.size() == 1 && !q_dust[0].has_fallback_credits);

        std::vector<proto::Quota> q_ok;
        CHECK(parse_antigravity_quota_json(
            R"({"availableCredits":[{"creditAmount":50,"minimumCreditAmountForUsage":25}],"buckets":[{"modelId":"gemini-3","usedPercent":100}]})",
            1000, q_ok).is_ok());
        CHECK(q_ok.size() == 1 && q_ok[0].has_fallback_credits);
    }

    // 5. v1.0.42 (7d701c36 + d52bf581): Grok & ACP step boundary TextEnd (without subagent split) + Muse room agents!
    {
        HarnessAdapter agy(Harness::Antigravity);
        std::vector<proto::DriverMessage> evs;
        CHECK(agy.feed_vendor_line(
            R"({"jsonrpc":"2.0","method":"session/update","params":{"update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Step 1."}}}})",
            1, evs).is_ok());
        // Subagent tool call ('sub:c1') MUST NOT emit TextEnd mid-sentence!
        evs.clear();
        CHECK(agy.feed_vendor_line(
            R"({"jsonrpc":"2.0","method":"session/update","params":{"update":{"sessionUpdate":"tool_call","toolCallId":"sub1:call1","kind":"mcp","title":"project_shell"}}})",
            1, evs).is_ok());
        CHECK(std::none_of(evs.begin(), evs.end(), [](const auto& m) { return std::holds_alternative<proto::TextEnd>(m); }));

        // Parent tool call ('call2') MUST emit TextEnd before Tool!
        evs.clear();
        CHECK(agy.feed_vendor_line(
            R"({"jsonrpc":"2.0","method":"session/update","params":{"update":{"sessionUpdate":"tool_call","toolCallId":"call2","kind":"mcp","title":"project_shell"}}})",
            1, evs).is_ok());
        CHECK(!evs.empty() && std::holds_alternative<proto::TextEnd>(evs[0]));

        // Grok response_completed emits TextEnd!
        HarnessAdapter grok(Harness::Grok);
        evs.clear();
        CHECK(grok.feed_vendor_line(
            R"({"jsonrpc":"2.0","method":"session/update","params":{"update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Grok step."}}}})",
            1, evs).is_ok());
        evs.clear();
        CHECK(grok.feed_vendor_line(
            R"({"jsonrpc":"2.0","method":"_x.ai/session_notification","params":{"update":{"sessionUpdate":"response_completed"}}})",
            1, evs).is_ok());
        CHECK(!evs.empty() && std::holds_alternative<proto::TextEnd>(evs[0]));

        // Muse room staging (.agents/agents/{general-purpose,spark,wonder}.md -> muse-spark-1.3 @ medium)
        TempDir mtmp("muse-room");
        CHECK(write_muse_room(mtmp.path.string(), true).is_ok());
        std::string gptxt;
        {
            std::ifstream gpf(mtmp.path / "room" / ".agents" / "agents" / "general-purpose.md");
            gptxt.assign(std::istreambuf_iterator<char>(gpf), std::istreambuf_iterator<char>());
        }
        CHECK(gptxt.find("model: muse-spark-1.3") != std::string::npos);
        CHECK(gptxt.find("effort: medium") != std::string::npos);
        CHECK(muse_subagent_instructions().find("muse-spark-1.3, medium effort") != std::string::npos);
        // Chat-only mode removes staged agent files:
        CHECK(write_muse_room(mtmp.path.string(), false).is_ok());
        CHECK(write_grok_room((mtmp.path / "grok_home").string(), true).is_ok());
        CHECK(std::filesystem::exists(mtmp.path / "grok_home" / "room" / "nexus-bus-agent.md"));
        CHECK(std::filesystem::exists(mtmp.path / "grok_home" / ".grok" / "agents" / "nexus-worker.md"));
        CHECK(!fs::exists(mtmp.path / "room" / ".agents" / "agents" / "general-purpose.md"));
    }

    // 6. v1.0.43 (7bbd9d29 + b5fd88ea): sibling-session account-wide credit recovery + Muse recoveryPending settle!
    {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "v143-sib", st::OpenOptions{}, store).is_ok());
        MockProcessHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "g-sib", "/srv", mgr).is_ok());

        for (const char* sid : {"sib1", "sib2"}) {
            SessionConfig cfg;
            cfg.session_id = sid;
            cfg.ai_name = sid;
            cfg.harness = Harness::Mock;
            cfg.account = "shared-pro";
            cfg.binary = "/bin/mock";
            CHECK(mgr->create_or_update_session(cfg).is_ok());
        }
        // Exhaust sib2 on shared-pro with pending wake:
        std::uint64_t t_sib2 = 0;
        CHECK(mgr->submit_prompt("sib2", "work", &t_sib2, false).is_ok());
        { proto::Error le; le.turn = t_sib2; le.code = proto::ErrorCode::UsageLimit; le.resets_at = 9999; host.enqueue_stdout_all(proto::encode_driver_message(le)); }
        CHECK(mgr->poll_session("sib2", 0, 1000).is_ok());
        CHECK(mgr->session("sib2")->credits.out() && mgr->session("sib2")->driver_down &&
              mgr->session("sib2")->queue.size() == 1);

        // Now sib1 on the SAME account answers cleanly -> clears sib2's OutOfCredits + driver_down + wakes sib2!
        std::uint64_t t_sib1 = 0;
        CHECK(mgr->submit_prompt("sib1", "probe", &t_sib1, false).is_ok());
        host.enqueue_stdout_all(proto::encode_driver_message(proto::Text{t_sib1, "credits back!"}));
        CHECK(mgr->poll_session("sib1", 0, 2000).is_ok());
        CHECK(!mgr->session("sib2")->credits.out());
        CHECK(!mgr->session("sib2")->driver_down);
        for (std::uint64_t at = 2001; at < 2004; ++at) CHECK(mgr->poll_session("sib2", 0, at).is_ok());
        CHECK(mgr->session("sib2")->open_turn != 0);   // what the limit cut goes on at its next poll

        // Muse re-f1cfac82: settle crashed recoveryPending subagent before session/resume!
        TempDir mhome("muse-settle");
        const std::string msid = "01234567-89ab-4cde-8f01-23456789abcd";
        const fs::path sdir = mhome.path / ".local" / "share" / "muse" / "sessions" / "2026" / "12" / "07" / msid;
        fs::create_directories(sdir);
        {
            std::ofstream jf(sdir / "session.jsonl", std::ios::binary);
            jf << R"({"sequence":1,"recorded_at":100,"payload_type":"subagent.control.spawn_accepted","payload":{"record":{"subagent_id":"sub-done"}}})" << "\n";
            jf << R"({"sequence":2,"recorded_at":101,"payload_type":"subagent.control.result_ready","payload":{"record":{"subagent_id":"sub-done"}}})" << "\n";
            jf << R"({"sequence":3,"recorded_at":102,"payload_type":"subagent.control.recovery_available","payload":{"record":{"subagent_id":"sub-ghost"}}})" << "\n";
        }
        // Told to give up at any step (the tree and the log are the AI's to grow): nothing closed, nothing written.
        {
            const auto log_size = fs::file_size(sdir / "session.jsonl");
            unsigned steps = 0;
            (void)settle_muse_session_subagents(mhome.path.string(), "11111111-89ab-4cde-8f01-23456789abcd",
                                                [&steps] { ++steps; return false; });
            CHECK(steps > 3);  // asked while it walks, not once
            for (unsigned at = 0; at < 12; ++at) {
                unsigned asked = 0;
                const auto none = settle_muse_session_subagents(mhome.path.string(), msid,
                                                                [&asked, at] { return asked++ >= at; });
                CHECK(none.empty());
                CHECK(fs::file_size(sdir / "session.jsonl") == log_size);
            }
        }
        const auto settled = settle_muse_session_subagents(mhome.path.string(), msid);
        CHECK(settled.size() == 1 && settled[0] == "sub-ghost");
        // Idempotent on second call (already closed!):
        CHECK(settle_muse_session_subagents(mhome.path.string(), msid).empty());
    }
    std::printf("  PASS test_v1_0_38_to_42_ports_and_slice2_inline_fixes\n");
}

void test_muse_room_stages_per_model_and_effort_definitions_with_plain_at_medium() {
    // v1 muse_account.subagent_agents with worker_types (drivers/rpc/nexus_rpc/worker_types.py, as measured by
    // drivers/rpc/test_child_model_effort.py): a plain definition per model at its default effort (medium where the
    // model offers it, over the catalog default) and one per effort it offers (<slug>-<effort>).
    TempDir mtmp("muse-room-models");
    const std::vector<std::string> all = {"minimal", "low", "medium", "high", "xhigh", "max"};
    const std::vector<MuseChildModel> models = {
        {"muse-wonder-1.0", all, "max"},
        {"muse-wonder-full-1.0", all, ""},
        {"muse-ember-1.1", all, ""},
        {"muse-ember-1.0", all, ""},
        {"muse-spark-1.3", all, ""},
        {"muse-spark-1.2", {"minimal", "low", "medium", "high", "xhigh"}, "xhigh"},
        {"muse-solo-1.0", {}, ""},     // no levels: a plain definition with no effort line, as v1
        {"muse-spark-1.3", all, ""},   // second write loses: first wins, as v1
        {"spark", all, ""},            // a role's name: taken, as v1
        {"../evil", all, ""},          // unsafe: never written, as v1
        {"", all, ""}};
    CHECK(write_muse_room(mtmp.path.string(), true, models).is_ok());
    const fs::path agents = mtmp.path / "room" / ".agents" / "agents";
    // Every model with every effort v1 stages, and each plain definition at medium (over its catalog default: max
    // for wonder-1.0, xhigh for spark-1.2).
    const std::vector<std::pair<std::string, std::vector<std::string>>> rows = {
        {"muse-wonder-1.0", all},      {"muse-wonder-full-1.0", all}, {"muse-ember-1.1", all},
        {"muse-ember-1.0", all},       {"muse-spark-1.3", all},
        {"muse-spark-1.2", {"minimal", "low", "medium", "high", "xhigh"}},
    };
    size_t typed = 0;
    for (const auto& [id, efforts] : rows) {
        std::string base;
        for (char c : id) base += (c == '.' ? '-' : c);
        const std::string plain = read_text_file(agents / (base + ".md"));
        CHECK(plain.find("model: " + id) != std::string::npos);
        CHECK(plain.find("effort: medium") != std::string::npos);
        ++typed;
        for (const auto& e : efforts) {
            const std::string text = read_text_file(agents / (base + "-" + e + ".md"));
            CHECK(text.find("model: " + id) != std::string::npos);
            CHECK(text.find("effort: " + e) != std::string::npos);
            ++typed;
        }
    }
    CHECK(typed == 41u);
    CHECK(!fs::exists(agents / "muse-spark-1-2-max.md"));   // spark-1.2 offers no max, as v1
    // A model with no effort levels names none (v1 omits it); Muse then runs its default.
    const std::string solo = read_text_file(agents / "muse-solo-1-0.md");
    CHECK(solo.find("model: muse-solo-1.0") != std::string::npos);
    CHECK(solo.find("effort:") == std::string::npos);
    // Roles keep their pinned medium definitions beside the per-model ones (a model named like a role loses: the
    // role's file stands, at the role's model and medium effort).
    CHECK(read_text_file(agents / "general-purpose.md").find("effort: medium") != std::string::npos);
    CHECK(read_text_file(agents / "spark.md").find("model: muse-spark-1.3") != std::string::npos);
    CHECK(!fs::exists(agents / "evil.md"));
    CHECK(!fs::exists(agents / ".md"));
    // The room holds the three roles and 48 typed definitions: 41 from the catalog matrix, one no-level plain,
    // and the six effort variants of the model named "spark" (its plain name is the role's and loses, but
    // spark-<effort> are not the role's name, so v1 stages them).
    size_t md = 0;
    for (const auto& entry : fs::directory_iterator(agents)) {
        if (entry.path().extension() == ".md") ++md;
    }
    CHECK(md == 51u);
    // With the catalog read, a definition of a model or effort no longer offered is removed, as v1 does.
    write_text_file(agents / "muse-retired-9-9.md", "stale");
    write_text_file(agents / "someone-else.txt", "kept: no agent file suffix");
    const std::vector<MuseChildModel> one = {{"muse-ember-1.1", {"medium"}, ""}};
    CHECK(write_muse_room(mtmp.path.string(), true, one).is_ok());
    CHECK(!fs::exists(agents / "muse-retired-9-9.md"));
    CHECK(!fs::exists(agents / "muse-wonder-1-0.md"));
    CHECK(!fs::exists(agents / "muse-ember-1-1-low.md"));   // an effort no longer offered is removed too
    CHECK((read_text_file(agents / "muse-ember-1-1.md").find("effort: medium") != std::string::npos));
    CHECK(fs::exists(agents / "someone-else.txt"));
    CHECK(fs::exists(agents / "general-purpose.md"));
    // Chat-only mode removes the staged per-model and per-effort definitions too.
    CHECK(write_muse_room(mtmp.path.string(), false, one).is_ok());
    CHECK(!fs::exists(agents / "muse-ember-1-1.md"));
    CHECK(!fs::exists(agents / "general-purpose.md"));
    // With no catalog read yet, only the roles are written and what is there is kept, as v1 does.
    write_text_file(agents / "muse-kept-1-0.md", "typed one already there");
    CHECK(write_muse_room(mtmp.path.string(), true).is_ok());
    CHECK(fs::exists(agents / "muse-kept-1-0.md"));
    CHECK(fs::exists(agents / "general-purpose.md"));
    std::printf("  PASS test_muse_room_stages_per_model_and_effort_definitions_with_plain_at_medium\n");
}

void test_muse_typed_child_shows_its_own_model_and_effort() {
    // v1 test_agents_shows_a_typed_childs_model_and_effort (drivers/rpc/test_child_model_effort.py): a typed child
    // whose item names no model or effort shows the staged room definition's, not the parent's. The plain type
    // names the model's default (medium where offered, over the catalog's), as write_muse_room stages it.
    JsonValue muse_cat_doc;
    CHECK(parse_json(
        R"({"models":[{"modelId":"muse-wonder-1.0","isDefault":true,"defaultReasoningEffort":"max","variants":["minimal","low","medium","high","xhigh","max"]},{"modelId":"muse-ember-1.1","variants":["minimal","low","medium","high","xhigh","max"]},{"modelId":"muse-spark-1.2","defaultReasoningEffort":"xhigh","variants":["minimal","low","medium","high","xhigh"]}]})",
        muse_cat_doc).is_ok());
    HarnessCatalog mcat;
    CHECK(parse_muse_catalog(muse_cat_doc, 1000, mcat).is_ok());
    HarnessAdapter muse(Harness::Muse);
    muse.apply_catalog_for_agents(mcat);
    // A parent unlike every role, so a child that fell back to the parent shows it.
    muse.set_parent_model_effort("muse-parent-x", "low");
    std::vector<proto::DriverMessage> evs;
    CHECK(muse.feed_vendor_line(
        R"({"jsonrpc":"2.0","method":"item/started","params":{"sessionId":"s","item":{"kind":"subagent","itemId":"i1","agentPath":"main/muse-ember-1-1-high/1","status":"inProgress","controlStatus":"running"}}})",
        1, evs).is_ok());
    CHECK(muse.feed_vendor_line(
        R"({"jsonrpc":"2.0","method":"item/started","params":{"sessionId":"s","item":{"kind":"subagent","itemId":"i2","role":"muse-spark-1-2","agentPath":"main/muse-spark-1-2/2","status":"inProgress","controlStatus":"accepted"}}})",
        1, evs).is_ok());
    CHECK(muse.feed_vendor_line(
        R"({"jsonrpc":"2.0","method":"item/started","params":{"sessionId":"s","item":{"kind":"subagent","itemId":"i3","agentPath":"main/general-purpose/3","status":"inProgress","controlStatus":"accepted"}}})",
        1, evs).is_ok());
    CHECK((muse.active_child_runs() == std::vector<std::pair<std::string, std::string>>{
                                               {"muse-ember-1.1", "high"},
                                               {"muse-spark-1.2", "medium"},
                                               {"muse-spark-1.3", "medium"},
                                           }));
    std::printf("  PASS test_muse_typed_child_shows_its_own_model_and_effort\n");
}

void test_muse_instructions_name_the_staged_typed_models() {
    // v1 test_muse_is_told_the_types_its_account_offers (drivers/rpc/test_child_model_effort.py): with the catalog,
    // the instructions name every staged type and the non-medium efforts any of them offers, in v1's words, so the
    // names listed match the room's staged definitions; with none read, none of it.
    const std::vector<MuseChildModel> models = {
        {"muse-wonder-1.0", {"minimal", "low", "medium", "high", "xhigh", "max"}, "max"},
        {"muse-ember-1.1", {"minimal", "low", "medium", "high", "xhigh", "max"}, ""},
        {"muse-spark-1.2", {"minimal", "low", "medium", "high", "xhigh"}, "xhigh"},
    };
    const std::string said = muse_subagent_instructions(models);
    CHECK(said.find("Or name a model as the agent type, at medium: muse-wonder-1-0, muse-ember-1-1, muse-spark-1-2") !=
          std::string::npos);
    CHECK(said.find("add -<effort> (minimal, low, high, xhigh, max) for another effort the model offers.") !=
          std::string::npos);
    CHECK(muse_subagent_instructions().find("Or name a model") == std::string::npos);
    std::printf("  PASS test_muse_instructions_name_the_staged_typed_models\n");
}

void test_muse_startup_text_names_the_staged_typed_models() {
    // The sessions.cpp wiring: compose_startup_text passes the account's catalog to muse_subagent_instructions,
    // so a Muse session's startup text names the staged typed definitions, in v1's words. Red-by-construction:
    // without that argument the startup context carries no typed sentence, and no written turn/start line names
    // a typed model.
    const TempDir tmp("muse-startup-models");
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "muse-startup-models", st::OpenOptions{}, store).is_ok());
    JsonValue muse_cat_doc;
    CHECK(parse_json(
        R"({"models":[{"modelId":"muse-wonder-1.0","isDefault":true,"defaultReasoningEffort":"max","variants":["minimal","low","medium","high","xhigh","max"]},{"modelId":"muse-ember-1.1","variants":["minimal","low","medium","high","xhigh","max"]}]})",
        muse_cat_doc).is_ok());
    HarnessCatalog mcat;
    CHECK(parse_muse_catalog(muse_cat_doc, 1000, mcat).is_ok());
    mcat.account = "muse-acct";
    CHECK(ModelCatalogStore::save(*store, mcat).is_ok());

    std::vector<std::string> written;
    MockProcessHost host([&](std::string_view line) -> std::vector<std::string> {
        written.emplace_back(line);
        return {};
    });
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "muse-startup-models", tmp.path.string(), mgr).is_ok());
    SessionConfig cfg;
    cfg.session_id = "muse-startup-models";
    cfg.ai_name = "ada";
    cfg.harness = Harness::Muse;
    cfg.binary = "/bin/muse";
    cfg.account = "muse-acct";
    cfg.account_home = tmp.path.string();
    cfg.project_dir = tmp.path.string();
    cfg.include_project_tools = true;
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    open_vendor_session(*mgr, host, cfg.session_id, "muse-session", 1000);

    std::uint64_t turn = 0;
    CHECK(mgr->submit_prompt(cfg.session_id, "begin a turn", &turn, false, 1100).is_ok());
    CHECK(turn != 0);
    bool named = false;
    for (const auto& line : written) {
        if (line.find("Or name a model as the agent type") != std::string::npos &&
            line.find("muse-wonder-1-0") != std::string::npos &&
            line.find("muse-ember-1-1") != std::string::npos) {
            named = true;
        }
    }
    CHECK(named);
    // Without project tools the line is absent: v1's line stands inside the block that runs only when
    // nexus serves tools, and without them Muse starts --preset empty with the room's definitions away.
    {
        SessionConfig bare = cfg;
        bare.session_id = "muse-startup-bare";
        bare.include_project_tools = false;
        CHECK(mgr->create_or_update_session(bare).is_ok());
        written.clear();
        open_vendor_session(*mgr, host, bare.session_id, "muse-bare", 1100);
        std::uint64_t bturn = 0;
        CHECK(mgr->submit_prompt(bare.session_id, "begin a turn", &bturn, false, 1200).is_ok());
        bool bare_named = false;
        for (const auto& line : written) {
            if (line.find("Or name a model as the agent type") != std::string::npos) bare_named = true;
        }
        CHECK(!bare_named);
    }
    std::printf("  PASS test_muse_startup_text_names_the_staged_typed_models\n");
}

void test_empty_user_submit_never_opens_or_queues_a_turn() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "empty-submit", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::vector<proto::Send> sent;
    host.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
        proto::ServerMessage message;
        CHECK(proto::decode_server_message(line, message).is_ok());
        const auto* send = std::get_if<proto::Send>(&message);
        CHECK(send != nullptr);
        if (send) sent.push_back(*send);
        return {};
    });
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "g-empty", "/srv", mgr).is_ok());
    SessionConfig cfg;
    cfg.session_id = "s-empty";
    cfg.ai_name = "fixture";
    cfg.harness = Harness::Mock;
    cfg.binary = "/bin/mock";
    CHECK(mgr->create_or_update_session(cfg).is_ok());

    const std::string kind(DriverSessionManager::kSessionKind);
    const auto original = store->get(kind, cfg.session_id);
    CHECK(original.has_value());
    std::uint64_t turn = 99;
    CHECK(mgr->submit_prompt(cfg.session_id, "", &turn).code() == st::Status::Code::Refused);
    CHECK(turn == 99);
    CHECK(sent.empty());
    const auto* snap = mgr->session(cfg.session_id);
    CHECK(!snap->driver_alive && snap->open_turn == 0 && snap->next_turn == 1);
    CHECK(snap->queue.empty() && snap->transcript.empty());
    CHECK(store->get(kind, cfg.session_id)->value == original->value);

    CHECK(mgr->submit_prompt(cfg.session_id, "first", &turn).is_ok());
    CHECK(turn == 1 && sent.size() == 1);
    const auto active = store->get(kind, cfg.session_id);
    CHECK(mgr->submit_prompt(cfg.session_id, "", &turn).code() == st::Status::Code::Refused);
    CHECK(turn == 1 && sent.size() == 1 && snap->queue.empty());
    CHECK(store->get(kind, cfg.session_id)->value == active->value);

    // Attachment publication prepends a relative incoming path even when there is no typed text.
    const std::string attachment = "incoming/0123456789abcdef01234567/file.txt\n";
    CHECK(mgr->submit_prompt(cfg.session_id, attachment, &turn).is_ok());
    CHECK(turn == 0 && snap->queue.size() == 1);
    host.enqueue_stdout_all(proto::encode_driver_message(proto::Done{1, proto::Outcome::Ok, {}, {}}));
    CHECK(mgr->poll_session(cfg.session_id, 0, 1000).is_ok());
    CHECK(sent.size() == 2 && sent.back().prompt == attachment && snap->open_turn == 2);

    host.enqueue_stdout_all(proto::encode_driver_message(proto::Done{2, proto::Outcome::Ok, {}, {}}));
    CHECK(mgr->poll_session(cfg.session_id, 0, 1100).is_ok());
    CHECK(mgr->send_automated_wake(cfg.session_id, "", 1200, &turn).is_ok());
    CHECK(turn == 3 && sent.size() == 3 && sent.back().wake && sent.back().prompt.empty());
    CHECK(snap->transcript.size() == 2);

    host.enqueue_stdout_all(proto::encode_driver_message(proto::Done{3, proto::Outcome::Ok, {}, {}}));
    CHECK(mgr->poll_session(cfg.session_id, 0, 1300).is_ok());
    // The bus wake sink delivers through submit_prompt with peer origin.
    CHECK(mgr->submit_prompt(cfg.session_id, "", &turn, /*is_peer=*/true).is_ok());
    CHECK(turn == 4 && sent.size() == 4 && sent.back().peer && sent.back().prompt.empty());
}

void test_empty_user_queue_entry_is_removed_on_recovery() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "empty-submit-recovery", st::OpenOptions{}, store).is_ok());
    const std::string kind(DriverSessionManager::kSessionKind);
    const std::string raw = R"({"session_id":"saved","ai_name":"fixture","harness":"mock","binary":"/bin/mock",
        "queue":[{"text":"","is_peer":false,"is_wake":false},
                 {"text":"first real prompt","is_peer":false,"is_wake":false},
                 {"text":"","is_peer":true,"is_wake":true}]})";
    CHECK(store->transact([&](st::Transaction& tx) {
        return tx.put(kind, "saved", st::Bytes(raw.begin(), raw.end()), st::SchemaVersion{1, 0, 1});
    }).is_ok());
    MockProcessHost host;
    for (int reopen = 0; reopen < 2; ++reopen) {
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "g-empty", "/srv", mgr).is_ok());
        const auto* snap = mgr->session("saved");
        CHECK(snap != nullptr && snap->queue.size() == 2);
        CHECK(snap->queue.front().text == "first real prompt");
        CHECK(snap->queue.back().is_wake && snap->queue.back().text.empty());
        CHECK(snap->transcript.empty());
        const auto saved = store->get(kind, "saved");
        CHECK(saved.has_value());
        JsonValue record;
        CHECK(parse_json(std::string(saved->value.begin(), saved->value.end()), record).is_ok());
        CHECK(record.get("queue")->as_array()->size() == 2);
    }
}

void test_v1_0_44_max_subagents_child_models_and_swap_credits() {
    // 1. d25197c2: raise default per-session max_subagents from 32 to 1024, clamping Muse to 64 slots.
    {
        CHECK(kDefaultMaxSubagents == 1024);
        CHECK(kMostMaxSubagents == 1024);
        CHECK(kMuseMostCapacity == 64);
        CHECK(SessionConfig{}.max_subagents == 1024);
        CHECK(muse_execution_capacity(1024) == 64);
        CHECK(muse_execution_capacity(63) == 64);
        CHECK(muse_execution_capacity(32) == 33);
        CHECK(muse_execution_capacity(7) == 8);

        auto has_arg = [](const std::vector<std::string>& argv, std::string_view needle) {
            return std::find(argv.begin(), argv.end(), needle) != argv.end();
        };

        HarnessLaunchOptions claude_opts;
        claude_opts.harness = Harness::Claude;
        claude_opts.binary = "/usr/bin/claude";
        claude_opts.account_home = "/srv/claude";
        HarnessLaunchSpec claude_spec;
        CHECK(build_launch_spec(claude_opts, claude_spec).is_ok());
        CHECK(claude_spec.env.at("CLAUDE_CODE_MAX_CONCURRENT_SUBAGENTS") == "1024");
        claude_opts.max_subagents = 5;
        CHECK(build_launch_spec(claude_opts, claude_spec).is_ok());
        CHECK(claude_spec.env.at("CLAUDE_CODE_MAX_CONCURRENT_SUBAGENTS") == "5");

        HarnessLaunchOptions codex_opts;
        codex_opts.harness = Harness::Codex;
        codex_opts.binary = "/usr/bin/codex";
        codex_opts.account_home = "/srv/codex";
        HarnessLaunchSpec codex_spec;
        CHECK(build_launch_spec(codex_opts, codex_spec).is_ok());
        CHECK(has_arg(codex_spec.argv, "agents.max_concurrent_threads_per_session=1024"));
        codex_opts.max_subagents = 32;
        CHECK(build_launch_spec(codex_opts, codex_spec).is_ok());
        CHECK(has_arg(codex_spec.argv, "agents.max_concurrent_threads_per_session=32"));

        HarnessLaunchOptions grok_opts;
        grok_opts.harness = Harness::Grok;
        grok_opts.binary = "/usr/bin/grok";
        grok_opts.account_home = "/srv/grok";
        HarnessLaunchSpec grok_spec;
        CHECK(build_launch_spec(grok_opts, grok_spec).is_ok());
        CHECK(grok_spec.env.at("GROK_MAX_CONCURRENT_SUBAGENTS") == "1024");
        grok_opts.max_subagents = 1;
        CHECK(build_launch_spec(grok_opts, grok_spec).is_ok());
        CHECK(grok_spec.env.at("GROK_MAX_CONCURRENT_SUBAGENTS") == "1");

        HarnessLaunchOptions muse_opts;
        muse_opts.harness = Harness::Muse;
        muse_opts.binary = "/usr/bin/muse";
        muse_opts.account_home = "/srv/muse";
            HarnessLaunchSpec muse_spec;
        CHECK(build_launch_spec(muse_opts, muse_spec).is_ok());
        CHECK(has_arg(muse_spec.argv, "agents.execution_capacity=64"));
        muse_opts.max_subagents = 32;
        CHECK(build_launch_spec(muse_opts, muse_spec).is_ok());
        CHECK(has_arg(muse_spec.argv, "agents.execution_capacity=33"));
        muse_opts.max_subagents = 7;
        CHECK(build_launch_spec(muse_opts, muse_spec).is_ok());
        CHECK(has_arg(muse_spec.argv, "agents.execution_capacity=8"));

        HarnessLaunchOptions agy_opts;
        agy_opts.harness = Harness::Antigravity;
        agy_opts.binary = "/usr/bin/agy";
        agy_opts.account_home = "/srv/agy";
        HarnessLaunchSpec agy_spec;
        CHECK(build_launch_spec(agy_opts, agy_spec).is_ok());
        CHECK(agy_spec.env.find("CLAUDE_CODE_MAX_CONCURRENT_SUBAGENTS") == agy_spec.env.end());
        CHECK(agy_spec.env.find("GROK_MAX_CONCURRENT_SUBAGENTS") == agy_spec.env.end());
        CHECK(!has_arg(agy_spec.argv, "agents.execution_capacity=64"));
    }

    // 2. 78d29433 + 3255fe7d: Muse catalog default_effort, subagent/reminderChild runs(), and preserved parent model across turns.
    {
        JsonValue muse_cat_doc;
        CHECK(parse_json(
            R"({"models":[{"modelId":"muse-wonder-1.0","isDefault":true,"defaultReasoningEffort":"high","variants":["medium","high"]},{"modelId":"muse-spark-1.3","defaultReasoningEffort":"medium","variants":["low","medium","high"]}]})",
            muse_cat_doc).is_ok());
        HarnessCatalog mcat;
        CHECK(parse_muse_catalog(muse_cat_doc, 1000, mcat).is_ok());
        CHECK(mcat.models.size() == 2);
        CHECK(mcat.models[0].default_effort == "high");
        CHECK(mcat.models[1].default_effort == "medium");

        // Unknown role with no parent emits empty models/efforts vectors.
        {
            HarnessAdapter bare_muse(Harness::Muse);
            std::vector<proto::DriverMessage> evs;
            CHECK(bare_muse.feed_vendor_line(
                R"({"jsonrpc":"2.0","method":"item/started","params":{"item":{"kind":"subagent","itemId":"x1","agentPath":"main/custom/1","status":"inProgress"}}})",
                1, evs).is_ok());
            CHECK(evs.size() == 1);
            const auto& ca = std::get<proto::ChildAgents>(evs[0]);
            CHECK(ca.count == 1 && ca.models.empty() && ca.efforts.empty());
        }

        HarnessAdapter muse(Harness::Muse);
        std::vector<proto::DriverMessage> evs;
        CHECK(muse.feed_vendor_line(
            R"({"jsonrpc":"2.0","id":1,"result":{"session":{"id":"m-sid","modelId":"muse-wonder-1.0"}}})",
            0, evs).is_ok());
        muse.apply_catalog_for_agents(mcat);
        CHECK(muse.effective_parent_model() == "muse-wonder-1.0");
        CHECK(muse.effective_parent_effort() == "high");

        CHECK(muse.feed_vendor_line(
            R"({"jsonrpc":"2.0","method":"item/started","params":{"item":{"kind":"subagent","itemId":"s1","agentPath":"main/general-purpose/1","role":"general-purpose","status":"inProgress","controlStatus":"running"}}})",
            1, evs).is_ok());
        CHECK(muse.feed_vendor_line(
            R"({"jsonrpc":"2.0","method":"item/started","params":{"item":{"kind":"subagent","itemId":"s2","agentPath":"main/spark/2","status":"inProgress","controlStatus":"accepted"}}})",
            1, evs).is_ok());
        CHECK(muse.feed_vendor_line(
            R"({"jsonrpc":"2.0","method":"item/started","params":{"item":{"kind":"subagent","itemId":"s3","agentPath":"main/general-purpose/3","role":"general-purpose","modelId":"muse-ember-1.0","reasoningEffort":"low","status":"inProgress","controlStatus":"running"}}})",
            1, evs).is_ok());
        CHECK(muse.feed_vendor_line(
            R"({"jsonrpc":"2.0","method":"item/started","params":{"item":{"kind":"reminderChild","itemId":"r1","agentPath":"main/custom/4","status":"inProgress"}}})",
            1, evs).is_ok());
        CHECK(muse.feed_vendor_line(
            R"({"jsonrpc":"2.0","method":"item/updated","params":{"item":{"kind":"subagent","itemId":"s2","agentPath":"main/spark/2","status":"inProgress","controlStatus":"resultReady"}}})",
            1, evs).is_ok());
        CHECK(!evs.empty());
        const auto& ca = std::get<proto::ChildAgents>(evs.back());
        CHECK(ca.count == 3);
        CHECK((ca.labels == std::vector<std::string>{"main/general-purpose/1", "main/general-purpose/3", "main/custom/4"}));
        CHECK((ca.models == std::vector<std::string>{"muse-spark-1.3", "muse-ember-1.0", "muse-wonder-1.0"}));
        CHECK((ca.efforts == std::vector<std::string>{"medium", "low", "high"}));

        // 3255fe7d: next turn with unset turn model preserves session default parent model!
        muse.begin_turn_context(2, "next turn", false, false, 2000);
        CHECK(muse.effective_parent_model() == "muse-wonder-1.0");
        CHECK(muse.effective_parent_effort() == "high");
        CHECK(muse.feed_vendor_line(
            R"({"jsonrpc":"2.0","method":"item/started","params":{"item":{"kind":"reminderChild","itemId":"r2","agentPath":"main/custom/5","status":"inProgress"}}})",
            2, evs).is_ok());
        CHECK(muse.active_child_runs().back() == std::make_pair(std::string("muse-wonder-1.0"), std::string("high")));

        // 1050 active Muse children emit count=1050 with labels/models/efforts capped at 1024!
        HarnessAdapter muse_1024(Harness::Muse);
        muse_1024.set_parent_model_effort("muse-wonder-1.0", "high");
        for (int i = 0; i < 1050; ++i) {
            const std::string line =
                "{\"jsonrpc\":\"2.0\",\"method\":\"item/started\",\"params\":{\"item\":{\"kind\":\"subagent\",\"itemId\":\"s" +
                std::to_string(i) + "\",\"agentPath\":\"main/general-purpose/" + std::to_string(i) +
                "\",\"role\":\"general-purpose\",\"status\":\"inProgress\",\"controlStatus\":\"running\"}}}";
            CHECK(muse_1024.feed_vendor_line(line, 1, evs).is_ok());
        }
        CHECK(!evs.empty());
        const auto& ca_big = std::get<proto::ChildAgents>(evs.back());
        CHECK(ca_big.count == 1050);
        CHECK(ca_big.labels.size() == 1024 && ca_big.models.size() == 1024 && ca_big.efforts.size() == 1024);
        CHECK(ca_big.models[1023] == "muse-spark-1.3" && ca_big.efforts[1023] == "medium");
    }

    // 3. 78d29433 + 3255fe7d: ACP catalog default_effort, Antigravity tiers/transcript/list/send_message, and park().
    {
        JsonValue acp_doc;
        CHECK(parse_json(
            R"({"configOptions":[{"id":"model","category":"model","currentValue":"gemini-4-carbon","options":[{"value":"gemini-4-carbon"},{"value":"gemini-4-hydrogen"}]},{"id":"effort","category":"thought_level","currentValue":"high","options":[{"value":"low"},{"value":"medium"},{"value":"high"}]}]})",
            acp_doc).is_ok());
        HarnessCatalog acat;
        CHECK(parse_acp_catalog(Harness::Antigravity, acp_doc, 1000, acat).is_ok());
        CHECK(acat.models.size() == 2);
        CHECK(acat.models[0].id == "gemini-4-carbon" && acat.models[0].default_effort == "high");

        TempDir btmp("agy-runs");
        const fs::path brain_dir = btmp.path / "brain";
        fs::create_directories(brain_dir);

        HarnessAdapter agy(Harness::Antigravity);
        AgentParentContext ctx;
        ctx.model = "gemini-4-carbon";
        ctx.effort = "high";
        ctx.offered_models = {"gemini-4-neon", "gemini-4-carbon", "gemini-4-hydrogen", "gemini-pro-orchestrator"};
        ctx.model_efforts = {
            {"gemini-4-neon", {"low", "medium", "high", "xhigh"}},
            {"gemini-4-carbon", {"low", "medium", "high"}},
            {"gemini-4-hydrogen", {"low", "medium", "high", "xhigh"}},
            {"gemini-pro-orchestrator", {}},
        };
        ctx.default_efforts = {
            {"gemini-4-neon", "high"},
            {"gemini-4-carbon", "high"},
            {"gemini-4-hydrogen", "high"},
        };
        ctx.brain_dir = brain_dir.string();
        agy.set_agent_parent_context(std::move(ctx));

        std::vector<proto::DriverMessage> evs;
        CHECK(agy.feed_vendor_line(R"({"jsonrpc":"2.0","id":2,"result":{"sessionId":"root"}})", 1, evs).is_ok());

        auto spawn_agy = [&](const std::string& call_id, const std::string& cid, const std::string& role,
                             const std::string& model, const std::string& type_name) {
            JsonValue::Object raw;
            raw["Role"] = role;
            raw["TypeName"] = type_name;
            if (!model.empty()) raw["Model"] = model;
            JsonValue::Object upd1, p1, req1;
            upd1["sessionUpdate"] = "tool_call";
            upd1["toolCallId"] = call_id;
            upd1["name"] = "invoke_subagent";
            upd1["rawInput"] = JsonValue(raw);
            upd1["status"] = "in_progress";
            p1["sessionId"] = "root";
            p1["update"] = JsonValue(upd1);
            req1["jsonrpc"] = "2.0";
            req1["method"] = "session/update";
            req1["params"] = JsonValue(p1);
            CHECK(agy.feed_vendor_line(JsonValue(req1).dump(), 1, evs).is_ok());

            JsonValue::Object out_obj;
            out_obj["conversationId"] = cid;
            JsonValue::Object upd2, p2, req2;
            upd2["sessionUpdate"] = "tool_call_update";
            upd2["toolCallId"] = call_id;
            upd2["status"] = "completed";
            upd2["rawOutput"] = JsonValue(out_obj).dump();
            p2["sessionId"] = "root";
            p2["update"] = JsonValue(upd2);
            req2["jsonrpc"] = "2.0";
            req2["method"] = "session/update";
            req2["params"] = JsonValue(p2);
            CHECK(agy.feed_vendor_line(JsonValue(req2).dump(), 1, evs).is_ok());
        };

        spawn_agy("c1", "cid-inherit", "Coordinator", "", "nexus-worker");
        spawn_agy("c2", "cid-flash", "Solver", "flash", "nexus-worker");
        spawn_agy("c3", "cid-lite", "Fast", "flash_lite", "nexus-worker");
        spawn_agy("c4", "cid-pro", "Reviewer", "pro", "nexus-worker");
        spawn_agy("c5", "cid-browser", "Web", "", "browser");
        spawn_agy("c6", "cid-orch", "Planner", "gemini-pro-orchestrator", "nexus-worker");

        CHECK(!evs.empty());
        const auto& ca6 = std::get<proto::ChildAgents>(evs.back());
        CHECK(ca6.count == 6);
        CHECK((ca6.labels == std::vector<std::string>{"Coordinator", "Solver", "Fast", "Reviewer", "Web", "Planner"}));
        CHECK((ca6.models == std::vector<std::string>{
            "gemini-4-carbon", "gemini-4-hydrogen", "gemini-4-hydrogen",
            "gemini-4-hydrogen", "gemini-4-hydrogen", "gemini-pro-orchestrator"}));
        CHECK((ca6.efforts == std::vector<std::string>{"high", "high", "low", "xhigh", "high", ""}));

        // Transcript confirmation refines cid-lite from transcript.jsonl once step 1 writes model.
        const fs::path tdir = brain_dir / "cid-lite" / ".system_generated" / "logs";
        fs::create_directories(tdir);
        write_text_file(tdir / "transcript.jsonl",
                        R"({"stepIndex":1,"type":"model","model":"gemini-4-hydrogen-tiered-medium"})" "\n");
        CHECK(agy.feed_vendor_line(
            R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"usage_update","used":100,"size":1000}}})",
            1, evs).is_ok());
        CHECK(agy.active_child_runs()[2] == std::make_pair(std::string("gemini-4-hydrogen"), std::string("medium")));

#if !defined(_WIN32)
        // Intermediate symlink at <account_home>/.gemini/antigravity-cli (even when brain/ itself is a real directory)
        // must be refused by O_NOFOLLOW component walk!
        {
            const fs::path sym_home = btmp.path / "agy-acct-home";
            const fs::path outside_cli = btmp.path / "outside-cli";
            const fs::path outside_logs = outside_cli / "brain" / "cid-sym" / ".system_generated" / "logs";
            fs::create_directories(sym_home / ".gemini");
            fs::create_directories(outside_logs);
            write_text_file(outside_logs / "transcript.jsonl",
                            R"({"stepIndex":1,"type":"model","model":"gemini-4-neon-tiered-low"})" "\n");
            fs::create_symlink(outside_cli, sym_home / ".gemini" / "antigravity-cli");

            HarnessAdapter agy_sym(Harness::Antigravity);
            AgentParentContext sctx;
            sctx.model = "gemini-4-carbon";
            sctx.effort = "high";
            sctx.offered_models = {"gemini-4-neon", "gemini-4-carbon"};
            sctx.account_home = sym_home.string();
            sctx.brain_dir = (sym_home / ".gemini" / "antigravity-cli" / "brain").string();
            agy_sym.set_agent_parent_context(std::move(sctx));
            std::vector<proto::DriverMessage> sevs;
            CHECK(agy_sym.feed_vendor_line(R"({"jsonrpc":"2.0","id":2,"result":{"sessionId":"root"}})", 1, sevs).is_ok());

            JsonValue::Object raw_in;
            raw_in["Role"] = "SymProbe";
            raw_in["TypeName"] = "nexus-worker";
            JsonValue::Object u1, p1, r1;
            u1["sessionUpdate"] = "tool_call";
            u1["toolCallId"] = "sc1";
            u1["name"] = "invoke_subagent";
            u1["rawInput"] = JsonValue(raw_in);
            u1["status"] = "in_progress";
            p1["sessionId"] = "root";
            p1["update"] = JsonValue(u1);
            r1["jsonrpc"] = "2.0";
            r1["method"] = "session/update";
            r1["params"] = JsonValue(p1);
            CHECK(agy_sym.feed_vendor_line(JsonValue(r1).dump(), 1, sevs).is_ok());

            JsonValue::Object out_o;
            out_o["conversationId"] = "cid-sym";
            JsonValue::Object u2, p2, r2;
            u2["sessionUpdate"] = "tool_call_update";
            u2["toolCallId"] = "sc1";
            u2["status"] = "completed";
            u2["rawOutput"] = JsonValue(out_o).dump();
            p2["sessionId"] = "root";
            p2["update"] = JsonValue(u2);
            r2["jsonrpc"] = "2.0";
            r2["method"] = "session/update";
            r2["params"] = JsonValue(p2);
            CHECK(agy_sym.feed_vendor_line(JsonValue(r2).dump(), 1, sevs).is_ok());

            CHECK(agy_sym.feed_vendor_line(
                R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"usage_update","used":10,"size":100}}})",
                1, sevs).is_ok());
            // Transcript under symlinked antigravity-cli was NOT read; run keeps inherited carbon/high!
            CHECK(agy_sym.active_child_runs().size() == 1);
            CHECK(agy_sym.active_child_runs()[0] == std::make_pair(std::string("gemini-4-carbon"), std::string("high")));
        }
#endif

        // manage_subagents(list) marks cid-flash idle & adopts cid-adopted while preserving cid-flash's bound model/effort across parent switch.
        agy.set_parent_model_effort("gemini-4-neon", "low");
        CHECK(agy.feed_vendor_line(
            R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"tool_call","toolCallId":"m1","name":"manage_subagents","rawInput":{"Action":"list"},"status":"in_progress"}}})",
            1, evs).is_ok());
        CHECK(agy.feed_vendor_line(
            R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"tool_call_update","toolCallId":"m1","status":"completed","rawOutput":[{"conversationId":"cid-inherit","role":"Coordinator","state":"running"},{"conversationId":"cid-flash","role":"Solver","state":"idle"},{"conversationId":"cid-adopted","role":"Adopted","state":"running"}]}}})",
            1, evs).is_ok());
        CHECK(agy.feed_vendor_line(
            R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"tool_call","toolCallId":"s1","name":"send_message","rawInput":{"Recipient":"cid-flash","Message":"resume"},"status":"in_progress"}}})",
            1, evs).is_ok());
        CHECK(agy.feed_vendor_line(
            R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"tool_call_update","toolCallId":"s1","status":"completed"}}})",
            1, evs).is_ok());
        const auto& ca_res = std::get<proto::ChildAgents>(evs.back());
        CHECK(ca_res.count == 3);
        CHECK((ca_res.labels == std::vector<std::string>{"Coordinator", "Adopted", "Solver"}));
        CHECK((ca_res.models == std::vector<std::string>{"gemini-4-carbon", "gemini-4-neon", "gemini-4-hydrogen"}));
        CHECK((ca_res.efforts == std::vector<std::string>{"high", "low", "high"}));

        // 3255fe7d: park_antigravity_turn clears active count to 0 while retaining Role, model, effort for send_message on turn 2!
        agy.park_antigravity_turn(&evs);
        CHECK(agy.active_child_count() == 0);
        agy.begin_turn_context(3, "turn 2", false, false, 3000);
        CHECK(agy.feed_vendor_line(
            R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"tool_call","toolCallId":"s2","name":"send_message","rawInput":{"Recipient":"cid-flash","Message":"next turn"},"status":"in_progress"}}})",
            2, evs).is_ok());
        CHECK(agy.feed_vendor_line(
            R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"tool_call_update","toolCallId":"s2","status":"completed"}}})",
            2, evs).is_ok());
        const auto& ca_t2 = std::get<proto::ChildAgents>(evs.back());
        CHECK(ca_t2.count == 1);
        CHECK((ca_t2.labels == std::vector<std::string>{"Solver"}));
        CHECK((ca_t2.models == std::vector<std::string>{"gemini-4-hydrogen"}));
        CHECK((ca_t2.efforts == std::vector<std::string>{"high"}));
    }

    // 4. 3255fe7d + 453d6804: CreditsBook carried across open_for_swap / reattach_held_driver / post-/clear cold restarts,
    //    and passive wakes behind OutOfCredits never show Busy.
    {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "swap-cred", st::OpenOptions{}, store).is_ok());
        MockProcessHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "g-swap", "/srv", mgr).is_ok());

        SessionConfig cfg;
        cfg.session_id = "s-cred";
        cfg.ai_name = "emma";
        cfg.harness = Harness::Mock;
        cfg.account = "pro-acct";
        cfg.binary = "/bin/mock";
        cfg.max_subagents = 512;
        CHECK(mgr->create_or_update_session(cfg).is_ok());

        std::uint64_t t1 = 0;
        CHECK(mgr->submit_prompt("s-cred", "work", &t1, false).is_ok());
        {
            proto::Error lim;
            lim.turn = t1;
            lim.code = proto::ErrorCode::UsageLimit;
            lim.resets_at = 5000ULL;
            host.enqueue_stdout_all(proto::encode_driver_message(lim));
        }
        CHECK(mgr->poll_session("s-cred", 0, 1000000ULL).is_ok());
        CHECK(mgr->session("s-cred")->credits.out());
        CHECK(mgr->session("s-cred")->queue.size() == 1);     // the request, for the reset
        CHECK(CreditsBook::until(*store, "pro-acct", 1000ULL) == 5000ULL);
        // 453d6804: what waits behind credits.out() must NEVER report Busy or Working; shown_activity is Idle!
        CHECK(mgr->session_activity("s-cred", 1000000ULL) == SessionActivity::Down);
        CHECK(mgr->shown_activity("s-cred", 1000000ULL) == SessionActivity::Idle);

        // 4a. Unseeded snapshot in store (credits_out cleared, as from a sibling write or /clear) + empty handover map:
        // open_for_swap carries CreditsBook entry across swap adopt!
        const auto rec_opt = store->get(std::string(DriverSessionManager::kSessionKind), "s-cred");
        CHECK(rec_opt.has_value());
        JsonValue sdoc;
        CHECK(parse_json(std::string(reinterpret_cast<const char*>(rec_opt->value.data()), rec_opt->value.size()), sdoc).is_ok());
        auto* obj = const_cast<JsonValue::Object*>(sdoc.as_object());
        CHECK(obj != nullptr);
        (*obj)["credits_out"] = false;
        (*obj)["credits_reset_at"] = JsonValue(std::uint64_t{0});
        (*obj)["credits_account"] = "";
        (*obj)["durable_live"] = false;
        (*obj)["driver_down"] = false;
        const std::string unseeded_dump = sdoc.dump();
        CHECK(store->transact([&](st::Transaction& tx) {
            return tx.put(std::string(DriverSessionManager::kSessionKind), "s-cred",
                          st::Bytes(reinterpret_cast<const std::uint8_t*>(unseeded_dump.data()),
                                    reinterpret_cast<const std::uint8_t*>(unseeded_dump.data()) + unseeded_dump.size()),
                          st::SchemaVersion{1, 0, 1});
        }).is_ok());

        std::unique_ptr<DriverSessionManager> swapped;
        CHECK(open_swap_test_mgr(*store, host, "g-swap", "/srv", {}, swapped, {}, 1000000ULL).is_ok());
        CHECK(swapped->session("s-cred")->credits.out());
        CHECK(swapped->session("s-cred")->credits.reset_at() == 5000ULL);
        CHECK(swapped->session("s-cred")->credits.out_account() == "pro-acct");
        CHECK(swapped->session("s-cred")->config.max_subagents == 512);
        CHECK(swapped->session_activity("s-cred", 1000000ULL) == SessionActivity::Down);
        CHECK(swapped->shown_activity("s-cred", 1000000ULL) == SessionActivity::Idle);
        CHECK(swapped->send_automated_wake("s-cred", "blocked-early", 1500000ULL).code() == st::Status::Code::Refused);

        // 4b. Post-/clear cold restart via open() also restores CreditsBook entry!
        CHECK(store->transact([&](st::Transaction& tx) {
            return tx.put(std::string(DriverSessionManager::kSessionKind), "s-cred",
                          st::Bytes(reinterpret_cast<const std::uint8_t*>(unseeded_dump.data()),
                                    reinterpret_cast<const std::uint8_t*>(unseeded_dump.data()) + unseeded_dump.size()),
                          st::SchemaVersion{1, 0, 1});
        }).is_ok());
        std::unique_ptr<DriverSessionManager> cold;
        CHECK(open_test_mgr(*store, host, "g-swap", "/srv", cold, {}, 1000000ULL).is_ok());
        CHECK(cold->session("s-cred")->credits.out());
        CHECK(cold->session("s-cred")->credits.reset_at() == 5000ULL);

        // 4c. reattach_held_driver on an unseeded idle session restores CreditsBook entry as well!
        CHECK(store->transact([&](st::Transaction& tx) {
            return tx.put(std::string(DriverSessionManager::kSessionKind), "s-cred",
                          st::Bytes(reinterpret_cast<const std::uint8_t*>(unseeded_dump.data()),
                                    reinterpret_cast<const std::uint8_t*>(unseeded_dump.data()) + unseeded_dump.size()),
                          st::SchemaVersion{1, 0, 1});
        }).is_ok());
        // Simulate reattach after opening with expired clock cleared or manual reattach:
        std::unique_ptr<DriverSessionManager> reatt;
        CHECK(open_test_mgr(*store, host, "g-swap", "/srv", reatt, {}, 5001000ULL).is_ok());
        CHECK(!reatt->session("s-cred")->credits.out()); // expired at 5001s
        // A held driver is reattached only with the launch decision it was started under (#1334), so the state comes
        // from a real start and detach rather than being built by hand.
        CHECK(reatt->start_driver("s-cred").is_ok());
        HandoverProcessState held_state;
        CHECK(reatt->detach_session_for_handover("s-cred", held_state).is_ok());
        CHECK(reatt->reattach_held_driver("s-cred", held_state, 1000000ULL).is_ok());
        CHECK(reatt->session("s-cred")->credits.out());
        CHECK(reatt->session("s-cred")->credits.reset_at() == 5000ULL);
    }

    std::printf("  PASS test_v1_0_44_max_subagents_child_models_and_swap_credits\n");
}


void test_h2_person_prompt_wakes_down_driver_and_respects_holds() {
    // 1. Server restart (its driver is merely not running): person prompt wakes driver cleanly.
    {
        st::MemFs mem;
        {
            std::unique_ptr<st::Store> store;
            CHECK(st::Store::open(mem, "h2-restart", st::OpenOptions{}, store).is_ok());
            MockProcessHost host;
            std::unique_ptr<DriverSessionManager> mgr;
            CHECK(open_test_mgr(*store, host, "g-h2", "/srv", mgr).is_ok());
            SessionConfig cfg;
            cfg.session_id = "s-restart";
            cfg.ai_name = "emma";
            cfg.harness = Harness::Mock;
            cfg.binary = "/bin/mock";
            CHECK(mgr->create_or_update_session(cfg).is_ok());
            CHECK(mgr->submit_prompt("s-restart", "before-restart", nullptr, false).is_ok());
            store->abandon_lock_for_test();
        }
        mem.clean_reboot();
        std::unique_ptr<st::Store> store2;
        CHECK(st::Store::open(mem, "h2-restart", st::OpenOptions{}, store2).is_ok());
        MockProcessHost host2;
        std::vector<std::string> sent;
        host2.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
            sent.emplace_back(line);
            return {};
        });
        std::unique_ptr<DriverSessionManager> mgr2;
        CHECK(open_test_mgr(*store2, host2, "g-h2", "/srv", mgr2).is_ok());
        CHECK(!mgr2->session("s-restart")->driver_down);  // merely not running

        // Person prompt MUST wake the driver and clear driver_down. The turn the restart cut is told to go on first, as
        // v1's constructor has it (supervisor.cpp:171-192); the person's prompt is the next.
        CHECK(mgr2->submit_prompt("s-restart", "person-after-restart", nullptr, /*is_peer=*/false).is_ok());
        CHECK(!mgr2->session("s-restart")->driver_down);
        CHECK(mgr2->session("s-restart")->driver_alive);
        CHECK(mgr2->session("s-restart")->open_turn_is_wake && mgr2->session("s-restart")->queue.size() == 1);
        CHECK(sent.size() == 1 && sent.back().find("Please continue") != std::string::npos);
        proto::Done done;
        done.turn = mgr2->session("s-restart")->open_turn;
        host2.enqueue_stdout_all(proto::encode_driver_message(done));
        CHECK(mgr2->poll_session("s-restart", 0, 2000).is_ok());
        CHECK(mgr2->session("s-restart")->open_turn == done.turn + 1 && mgr2->session("s-restart")->queue.empty());
        CHECK(!sent.empty() && sent.back().find("person-after-restart") != std::string::npos);
    }
    // 1b. The same restart, then another AI's message first (row 2.6; v1.0.80 Supervisor::startDriver,
    // src/server/supervisor.cpp:2173): a driver down only because the server restarted under its open turn is merely
    // not running, so the message starts it and opens its turn. Only a hold (app/drivers/peer_start.h: stopped, signed
    // out, out of credits until a time ahead) keeps it down.
    {
        st::MemFs mem;
        {
            std::unique_ptr<st::Store> store;
            CHECK(st::Store::open(mem, "h2-restart-peer", st::OpenOptions{}, store).is_ok());
            MockProcessHost host;
            std::unique_ptr<DriverSessionManager> mgr;
            CHECK(open_test_mgr(*store, host, "g-h2", "/srv", mgr).is_ok());
            SessionConfig cfg;
            cfg.session_id = "s-restart";
            cfg.ai_name = "emma";
            cfg.harness = Harness::Mock;
            cfg.binary = "/bin/mock";
            CHECK(mgr->create_or_update_session(cfg).is_ok());
            CHECK(mgr->submit_prompt("s-restart", "before-restart", nullptr, false).is_ok());
            store->abandon_lock_for_test();
        }
        mem.clean_reboot();
        std::unique_ptr<st::Store> store2;
        CHECK(st::Store::open(mem, "h2-restart-peer", st::OpenOptions{}, store2).is_ok());
        MockProcessHost host2;
        std::vector<std::string> sent;
        host2.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
            sent.emplace_back(line);
            return {};
        });
        std::unique_ptr<DriverSessionManager> mgr2;
        CHECK(open_test_mgr(*store2, host2, "g-h2", "/srv", mgr2).is_ok());
        CHECK(!mgr2->session("s-restart")->driver_down);  // merely not running
        CHECK(mgr2->submit_prompt("s-restart", "peer-ping", nullptr, /*is_peer=*/true).is_ok());
        CHECK(!mgr2->session("s-restart")->driver_down);
        CHECK(mgr2->session("s-restart")->driver_alive);
        CHECK(mgr2->session("s-restart")->open_turn_is_wake && mgr2->session("s-restart")->queue.size() == 1);
        proto::Done done;
        done.turn = mgr2->session("s-restart")->open_turn;
        host2.enqueue_stdout_all(proto::encode_driver_message(done));
        CHECK(mgr2->poll_session("s-restart", 0, 2000).is_ok());
        CHECK(mgr2->session("s-restart")->open_turn == done.turn + 1 && mgr2->session("s-restart")->open_turn_is_peer);
        CHECK(!sent.empty() && sent.back().find("peer-ping") != std::string::npos);
    }

    // 2. UsageLimit with NO resets_at (reset_at == 0): out, nothing held, and the person's prompt goes as the check
    //    (v1 src/server/credits.h:15-18; supervisor_test testCreditsHeld). Only an admin start is refused while out.
    {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "h2-limit-noreset", st::OpenOptions{}, store).is_ok());
        MockProcessHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "g-h2", "/srv", mgr).is_ok());
        SessionConfig cfg;
        cfg.session_id = "s-ul0";
        cfg.ai_name = "emma";
        cfg.harness = Harness::Mock;
        cfg.binary = "/bin/mock";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        CHECK(mgr->submit_prompt("s-ul0", "first", nullptr, false).is_ok());

        proto::Error ue;
        ue.cause = "usage limit (no reset time)";
        ue.turn = 1;
        ue.code = proto::ErrorCode::UsageLimit; // resets_at == std::nullopt
        host.enqueue_stdout_all(proto::encode_driver_message(ue));
        CHECK(mgr->poll_session("s-ul0", 0, 1000ULL).is_ok());
        CHECK(!mgr->session("s-ul0")->driver_down);
        CHECK(mgr->session("s-ul0")->credits.out());
        CHECK(mgr->session("s-ul0")->credits.reset_at() == 0);
        CHECK(!mgr->admin_start("s-ul0", true, 1000ULL).is_ok());

        std::uint64_t t2 = 0;
        CHECK(mgr->submit_prompt("s-ul0", "person-probe", &t2, /*is_peer=*/false).is_ok());
        // What the limit cut is the check, and the prompt goes behind it (28 December 2026).
        CHECK(t2 == 0 && mgr->session("s-ul0")->open_turn == 2 && mgr->session("s-ul0")->queue.size() == 1);
        CHECK(mgr->session("s-ul0")->credits.out());   // sent, not answered: still out
    }

    // 2b. Zero quota window (100% used, no fallback) while driver_down: the admin start is refused, the person's own
    //     prompt starts the driver (v1 hub.cpp:5494-5506 zeroQuotaWindow is read by the admin start alone).
    {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "h2-zero-quota", st::OpenOptions{}, store).is_ok());
        MockProcessHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "g-h2", "/srv", mgr).is_ok());
        SessionConfig cfg;
        cfg.session_id = "s-qz";
        cfg.ai_name = "emma";
        cfg.harness = Harness::Mock;
        cfg.binary = "/bin/mock";
        cfg.account_has_fallback = false;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        CHECK(mgr->submit_prompt("s-qz", "first", nullptr, false).is_ok());

        proto::MeterUpdate mu;
        mu.quota.push_back(proto::Quota{300, 100, "", std::nullopt});
        host.enqueue_stdout_all(proto::encode_driver_message(mu));
        CHECK(mgr->poll_session("s-qz", 0, 1000ULL).is_ok());
        CHECK(mgr->handle_driver_crash("s-qz", "crash-at-zero-quota").is_ok());
        CHECK(mgr->session("s-qz")->driver_down);

        CHECK(!mgr->admin_start("s-qz", true, 1000ULL).is_ok());
        CHECK(mgr->session("s-qz")->driver_down);

        std::uint64_t t2 = 0;
        CHECK(mgr->submit_prompt("s-qz", "person-zero-quota", &t2, /*is_peer=*/false).is_ok());
        CHECK(t2 != 0 && !mgr->session("s-qz")->driver_down && mgr->session("s-qz")->open_turn == t2);
    }

    // 3. Done{outcome = Error}: driver process is still alive; person MUST NOT be locked out.
    {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "h2-done-err", st::OpenOptions{}, store).is_ok());
        MockProcessHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "g-h2", "/srv", mgr).is_ok());
        SessionConfig cfg;
        cfg.session_id = "s-derr";
        cfg.ai_name = "emma";
        cfg.harness = Harness::Mock;
        cfg.binary = "/bin/mock";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        CHECK(mgr->submit_prompt("s-derr", "first", nullptr, false).is_ok());

        proto::Done dn;
        dn.turn = 1;
        dn.outcome = proto::Outcome::Error;
        host.enqueue_stdout_all(proto::encode_driver_message(dn));
        CHECK(mgr->poll_session("s-derr", 0, 1000ULL).is_ok());
        CHECK(!mgr->session("s-derr")->driver_down);

        std::uint64_t t2 = 0;
        CHECK(mgr->submit_prompt("s-derr", "after-done-error", &t2, false).is_ok());
        CHECK(t2 == 2 && mgr->session("s-derr")->open_turn == 2);
    }

    // 4. A hold for a login does not refuse the person's prompt: it tries it again (sign_in.cpp). A usage limit with its
    //    reset ahead holds the start (driver_down) and everything but the person: their prompt goes (v1
    //    supervisor.cpp:867 and 927-932; testCreditsAtStart).
    {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "h2-holds", st::OpenOptions{}, store).is_ok());
        MockProcessHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "g-h2", "/srv", mgr).is_ok());

        for (int kind = 0; kind < 2; ++kind) {
            SessionConfig cfg;
            cfg.session_id = kind == 0 ? "s-signin" : "s-ul-held";
            cfg.ai_name = "emma";
            cfg.harness = Harness::Mock;
            cfg.binary = "/bin/mock";
            cfg.account = kind == 0 ? "acct-si" : "acct-ul";
            CHECK(mgr->create_or_update_session(cfg).is_ok());
            CHECK(mgr->submit_prompt(cfg.session_id, "first", nullptr, false).is_ok());

            proto::Error er;
            er.turn = 1;
            er.cause = kind == 0 ? "no credential" : "usage limit";
            er.code = kind == 0 ? proto::ErrorCode::NoCredential : proto::ErrorCode::UsageLimit;
            if (kind == 1) er.resets_at = 5000ULL;
            host.enqueue_stdout_all(proto::encode_driver_message(er));
            CHECK(mgr->poll_session(cfg.session_id, 0, 1000ULL).is_ok());

            if (kind == 0) {
                CHECK(mgr->session(cfg.session_id)->sign_in_held && mgr->session(cfg.session_id)->driver_down);
                CHECK(mgr->submit_prompt(cfg.session_id, "try again", nullptr, false).is_ok());
                CHECK(mgr->session(cfg.session_id)->open_turn == 2 && !mgr->session(cfg.session_id)->driver_down);
                continue;
            }
            CHECK(mgr->session(cfg.session_id)->driver_down);
            {
                std::uint64_t turn = 0;
                CHECK(mgr->submit_prompt(cfg.session_id, "person-goes", &turn, false, 1000ULL).is_ok());
                // What the limit cut opens first, and this waits behind it (28 December 2026).
                CHECK(turn == 0 && mgr->session(cfg.session_id)->open_turn == 2);
                CHECK(mgr->session(cfg.session_id)->credits.out());
                CHECK(!mgr->session(cfg.session_id)->credits.can_auto_send(1000ULL, Harness::Mock, false));
            }
        }
    }

    std::printf("  PASS test_h2_person_prompt_wakes_down_driver_and_respects_holds\n");
}


void test_adapter_exception_closes_only_its_turn() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "driver-exception", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::vector<std::string> sent;
    host.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
        sent.emplace_back(line);
        return {};
    });
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "driver-exception", "/srv", mgr).is_ok());

    SessionConfig cfg;
    cfg.session_id = "driver-exception";
    cfg.ai_name = "fixture";
    cfg.harness = Harness::Grok;
    cfg.binary = "/bin/mock";
    // A real directory: a Grok start writes its profiles there (row 1.16, rooms.h).
    TempDir fixture_home("driver-exception-home");
    cfg.account_home = (fixture_home.path / "account").string();
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    open_vendor_session(*mgr, host, cfg.session_id, "grok-root");
    CHECK(mgr->submit_prompt(cfg.session_id, "first prompt").is_ok());
    const auto after_first_send = sent.size();
    JsonValue first_request;
    CHECK(parse_json(sent.back(), first_request).is_ok());
    const auto request_id = first_request.get_u64("id");
    CHECK(request_id.has_value());

    const std::string reason = "The driver failed the turn: RuntimeError: quota parser broke (at adapter.py:42)";
    const std::string response = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(*request_id) +
                                 ",\"error\":{\"code\":-32603,\"message\":\"" + reason + "\"}}";
    host.enqueue_stdout_all(response);
    CHECK(mgr->poll_session(cfg.session_id, 0, 1000).is_ok());
    const auto* snap = mgr->session(cfg.session_id);
    CHECK(snap != nullptr);
    CHECK(snap->open_turn == 0);
    CHECK(snap->transcript.back().kind == SessionSnapshot::TranscriptItem::Kind::Notice);
    CHECK(snap->transcript.back().turn == 1);
    CHECK(snap->transcript.back().text == reason);
    CHECK(snap->driver_alive && !snap->credits.out());
    CHECK(mgr->submit_prompt(cfg.session_id, "second prompt").is_ok());
    CHECK(sent.size() == after_first_send + 1);
    CHECK(mgr->session(cfg.session_id)->open_turn == 2);

    // A duplicate terminal reply to the first request must leave the second turn alone.
    host.enqueue_stdout_all(response);
    CHECK(mgr->poll_session(cfg.session_id, 0, 2000).is_ok());
    CHECK(mgr->session(cfg.session_id)->open_turn == 2);
    host.enqueue_stdout_all(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"status":"completed"}})");
    CHECK(mgr->poll_session(cfg.session_id, 0, 3000).is_ok());
    CHECK(mgr->session(cfg.session_id)->open_turn == 0);
    CHECK(sent.size() == after_first_send + 1);
    std::puts("  PASS test_adapter_exception_closes_only_its_turn");
}

void test_throwing_queued_write_consumes_the_turn() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "uncertain-write", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::size_t writes = 0;
    host.set_reply_handler([&](std::string_view) -> std::vector<std::string> {
        if (++writes == 2) throw std::runtime_error("failed after taking the frame");
        return {};
    });
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "uncertain-write", "/srv", mgr).is_ok());
    SessionConfig cfg;
    cfg.session_id = "uncertain-write";
    cfg.ai_name = "fixture";
    cfg.harness = Harness::Mock;
    cfg.binary = "/bin/mock";
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    CHECK(mgr->submit_prompt(cfg.session_id, "first").is_ok());
    CHECK(mgr->submit_prompt(cfg.session_id, "could have reached the driver").is_ok());
    proto::Done done;
    done.turn = 1;
    host.enqueue_stdout_all(proto::encode_driver_message(done));
    CHECK(mgr->poll_session(cfg.session_id, 0, 1000).is_ok());
    CHECK(writes == 2);
    CHECK(mgr->session(cfg.session_id)->open_turn == 0);
    CHECK(mgr->session(cfg.session_id)->queue.empty());
    CHECK(mgr->session(cfg.session_id)->transcript.back().text.find("Delivery could not be confirmed") != std::string::npos);
    mgr.reset();

    CHECK(open_test_mgr(*store, host, "uncertain-write", "/srv", mgr).is_ok());
    CHECK(mgr->session(cfg.session_id)->open_turn == 0);
    // The turn was cut at work, so the AI is told to go on; the prompt that may have reached the driver is not sent again.
    CHECK(mgr->session(cfg.session_id)->queue.size() == 1 && mgr->session(cfg.session_id)->queue.front().is_wake);
    CHECK(mgr->session(cfg.session_id)->transcript.back().text.find("failed after taking the frame") != std::string::npos);
    CHECK(mgr->submit_prompt(cfg.session_id, "next").is_ok());
    CHECK(mgr->session(cfg.session_id)->open_turn == 3 && mgr->session(cfg.session_id)->open_turn_is_wake && writes == 3);
    CHECK(mgr->session(cfg.session_id)->queue.size() == 1 && mgr->session(cfg.session_id)->queue.front().text == "next");
    std::puts("  PASS test_throwing_queued_write_consumes_the_turn");
}

void test_clear_retires_busy_driver_and_leaves_nothing_waiting() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "clear-context", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "g-clear", "/srv", mgr).is_ok());

    SessionConfig cfg;
    cfg.session_id = "s-clear";
    cfg.ai_name = "emma";
    cfg.harness = Harness::Mock;
    cfg.binary = "/bin/mock";
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    CHECK(mgr->submit_prompt(cfg.session_id, "Open turn").is_ok());
    CHECK(mgr->submit_prompt(cfg.session_id, "Waiting person prompt").is_ok());
    CHECK(mgr->submit_prompt(cfg.session_id, "Waiting peer prompt", nullptr, true).is_ok());
    CHECK(mgr->session(cfg.session_id)->open_turn == 1);
    CHECK(mgr->session(cfg.session_id)->queue.size() == 2);
    CHECK(mgr->steer_open_turn(cfg.session_id, "Another AI's steer", false).is_ok());
    CHECK(mgr->driver_pid(cfg.session_id) > 0);

    CHECK(mgr->clear_session_context(cfg.session_id).is_ok());
    CHECK(mgr->driver_pid(cfg.session_id) == -1);
    mgr.reset();
    CHECK(open_test_mgr(*store, host, "g-clear", "/srv", mgr).is_ok());

    const auto* fresh = mgr->session(cfg.session_id);
    CHECK(fresh != nullptr);
    CHECK(fresh->transcript.empty() && fresh->vendor_session_id.empty());
    CHECK(fresh->open_turn == 0 && fresh->next_turn == 2 && fresh->return_owed == 0);
    CHECK(!fresh->driver_alive && !fresh->durable_live);
    CHECK(fresh->queue.empty());  // neither the person's nor another AI's (v1 supervisor.cpp:597-611)
    CHECK(mgr->blank_slate(cfg.session_id).is_ok());
    CHECK(mgr->clear_session_context(cfg.session_id).is_ok());
    CHECK(mgr->session(cfg.session_id)->stopped_by_person);
    CHECK(mgr->session(cfg.session_id)->queue.empty());
    std::printf("  PASS test_clear_retires_busy_driver_and_leaves_nothing_waiting\n");
}

void test_h10_queue_drains_on_error_and_fifo_no_overtake() {
    // 1. Starvation on normal proto::Error: queued prompt B MUST drain immediately as turn 2.
    {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "h10-drain", st::OpenOptions{}, store).is_ok());
        MockProcessHost host;
        std::vector<std::string> sent;
        host.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
            sent.emplace_back(line);
            return {};
        });
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "g-h10", "/srv", mgr).is_ok());

        SessionConfig cfg;
        cfg.session_id = "s-drain";
        cfg.ai_name = "emma";
        cfg.harness = Harness::Mock;
        cfg.binary = "/bin/mock";
        CHECK(mgr->create_or_update_session(cfg).is_ok());

        std::uint64_t t1 = 0, t2 = 99;
        CHECK(mgr->submit_prompt("s-drain", "prompt-A", &t1).is_ok());
        CHECK(t1 == 1 && mgr->session("s-drain")->open_turn == 1);
        CHECK(mgr->submit_prompt("s-drain", "prompt-B", &t2).is_ok());
        CHECK(t2 == 0 && mgr->session("s-drain")->queue.size() == 1);

        proto::Error er;
        er.cause = "transient tool failure";
        er.turn = 1;
        er.code = proto::ErrorCode::Other;
        host.enqueue_stdout_all(proto::encode_driver_message(er));
        CHECK(mgr->poll_session("s-drain", 0, 1000ULL).is_ok());

        // Turn 1 ended in a non-blocking error: prompt-B must have drained as turn 2!
        const auto* snap = mgr->session("s-drain");
        CHECK(snap != nullptr);
        CHECK(snap->open_turn == 2);
        CHECK(snap->queue.empty());
        CHECK(sent.size() == 2);
        CHECK(sent[1].find("prompt-B") != std::string::npos);
    }

    // 2. FIFO no overtaking: with prompt-B queued and open_turn == 0, submitting prompt-C must run B before C.
    {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "h10-fifo", st::OpenOptions{}, store).is_ok());
        MockProcessHost host;
        std::vector<std::string> sent;
        host.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
            sent.emplace_back(line);
            return {};
        });
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "g-h10", "/srv", mgr).is_ok());

        SessionConfig cfg;
        cfg.session_id = "s-fifo";
        cfg.ai_name = "emma";
        cfg.harness = Harness::Mock;
        cfg.binary = "/bin/mock";
        CHECK(mgr->create_or_update_session(cfg).is_ok());

        std::uint64_t t1 = 0;
        CHECK(mgr->submit_prompt("s-fifo", "prompt-A", &t1).is_ok());
        CHECK(mgr->submit_prompt("s-fifo", "prompt-B", nullptr, /*is_peer=*/true).is_ok());
        CHECK(mgr->session("s-fifo")->queue.size() == 1);

        // End turn 1 with RateLimit (no resets_at) so open_turn == 0, driver_down == false, queue == ["prompt-B"].
        proto::Error rl;
        rl.cause = "rate limited";
        rl.turn = 1;
        rl.code = proto::ErrorCode::RateLimit;
        rl.resets_at = 2ULL; // 2000ms
        host.enqueue_stdout_all(proto::encode_driver_message(rl));
        CHECK(mgr->poll_session("s-fifo", 0, 1000ULL).is_ok());
        CHECK(mgr->session("s-fifo")->open_turn == 0);
        CHECK(!mgr->session("s-fifo")->driver_down);
        CHECK(mgr->session("s-fifo")->queue.size() == 1);

        // Submit prompt-C after throttle clears (3000ms): MUST NOT overtake prompt-B! prompt-B opens turn 2, prompt-C waits in queue.
        std::uint64_t tc = 99;
        CHECK(mgr->submit_prompt("s-fifo", "prompt-C", &tc, false, 3000ULL).is_ok());
        CHECK(tc == 0);
        CHECK(mgr->session("s-fifo")->open_turn == 2);
        CHECK(mgr->session("s-fifo")->queue.size() == 1);
        CHECK(mgr->session("s-fifo")->queue.front().text == "prompt-C");
        CHECK(sent.size() == 2);
        CHECK(sent[1].find("prompt-B") != std::string::npos);

        // Finish turn 2 cleanly: prompt-C now drains as turn 3.
        proto::Done d2;
        d2.turn = 2;
        d2.outcome = proto::Outcome::Ok;
        host.enqueue_stdout_all(proto::encode_driver_message(d2));
        CHECK(mgr->poll_session("s-fifo", 0, 4000ULL).is_ok());
        CHECK(mgr->session("s-fifo")->open_turn == 3);
        CHECK(mgr->session("s-fifo")->queue.empty());
        CHECK(sent.size() == 3);
        CHECK(sent[2].find("prompt-C") != std::string::npos);
    }

    // 3. Blocking errors (NoCredential and UsageLimit without fallback) MUST still hold the queue.
    {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "h10-hold", st::OpenOptions{}, store).is_ok());
        MockProcessHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "g-h10", "/srv", mgr).is_ok());

        for (int kind = 0; kind < 2; ++kind) {
            SessionConfig cfg;
            cfg.session_id = kind == 0 ? "s-nocred" : "s-limit";
            cfg.ai_name = "emma";
            cfg.harness = Harness::Mock;
            cfg.binary = "/bin/mock";
            cfg.account = kind == 0 ? "acct-nc" : "acct-ul";
            CHECK(mgr->create_or_update_session(cfg).is_ok());

            CHECK(mgr->submit_prompt(cfg.session_id, "prompt-A").is_ok());
            CHECK(mgr->submit_prompt(cfg.session_id, "prompt-B").is_ok());

            proto::Error er;
            er.turn = 1;
            er.cause = kind == 0 ? "no credential" : "usage limit";
            er.code = kind == 0 ? proto::ErrorCode::NoCredential : proto::ErrorCode::UsageLimit;
            if (kind == 1) er.resets_at = 5000ULL;
            host.enqueue_stdout_all(proto::encode_driver_message(er));
            CHECK(mgr->poll_session(cfg.session_id, 0, 1000ULL).is_ok());

            const auto* snap = mgr->session(cfg.session_id);
            CHECK(snap != nullptr);
            CHECK(snap->open_turn == 0);
            CHECK(snap->driver_down);
            if (kind == 0) CHECK(snap->sign_in_held);
            if (kind == 1) CHECK(snap->credits.out());
            CHECK(snap->queue.size() == (kind == 0 ? 1u : 2u));    // what the limit cut waits before it
            CHECK(snap->queue.back().text == "prompt-B");
        }
    }

    std::printf("  PASS test_h10_queue_drains_on_error_and_fifo_no_overtake\n");
}


void test_h10_ratelimit_drain_wake_preserve_and_peer_flag() {
    // 1. RateLimit with resets_at: queued peer prompt drains once clock advances past resets_at.
    {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "h10-rl-expire", st::OpenOptions{}, store).is_ok());
        MockProcessHost host;
        std::vector<std::string> sent;
        host.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
            sent.emplace_back(line);
            return {};
        });
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "g-h10", "/srv", mgr).is_ok());

        SessionConfig cfg;
        cfg.session_id = "s-rl";
        cfg.ai_name = "emma";
        cfg.harness = Harness::Mock;
        cfg.binary = "/bin/mock";
        CHECK(mgr->create_or_update_session(cfg).is_ok());

        CHECK(mgr->submit_prompt("s-rl", "prompt-A").is_ok());
        CHECK(mgr->submit_prompt("s-rl", "peer-B", nullptr, /*is_peer=*/true).is_ok());

        proto::Error rl;
        rl.cause = "rate limited";
        rl.turn = 1;
        rl.code = proto::ErrorCode::RateLimit;
        rl.resets_at = 5ULL; // 5s = 5000ms
        host.enqueue_stdout_all(proto::encode_driver_message(rl));
        CHECK(mgr->poll_session("s-rl", 0, 1000ULL).is_ok());
        CHECK(mgr->session("s-rl")->open_turn == 0);
        CHECK(mgr->session("s-rl")->queue.size() == 1);

        // Before resets_at: peer prompt stays queued.
        (void)mgr->check_reset_auto_wakes(4000ULL);
        CHECK(mgr->session("s-rl")->open_turn == 0);
        CHECK(mgr->session("s-rl")->queue.size() == 1);

        // After resets_at (6000ms > 5000ms): queued peer prompt MUST drain!
        (void)mgr->check_reset_auto_wakes(6000ULL);
        CHECK(mgr->session("s-rl")->open_turn == 2);
        CHECK(mgr->session("s-rl")->open_turn_is_peer);
        CHECK(mgr->session("s-rl")->queue.empty());
        CHECK(sent.size() == 2 && sent[1].find("peer-B") != std::string::npos);
    }

    // 2. proto::Wake that crosses a send (a turn open, prompts queued) is dropped, as v1 drops it: the driver gives
    // that turn what it held (src/server/supervisor.cpp:1476-1478; tests/server/supervisor_test.cpp:756-760).
    {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "h10-wake-q", st::OpenOptions{}, store).is_ok());
        MockProcessHost host;
        std::vector<std::string> sent;
        host.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
            sent.emplace_back(line);
            return {};
        });
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "g-h10", "/srv", mgr).is_ok());

        SessionConfig cfg;
        cfg.session_id = "s-wk";
        cfg.ai_name = "emma";
        cfg.harness = Harness::Mock;
        cfg.binary = "/bin/mock";
        CHECK(mgr->create_or_update_session(cfg).is_ok());

        CHECK(mgr->submit_prompt("s-wk", "prompt-A").is_ok());
        CHECK(mgr->submit_prompt("s-wk", "prompt-B").is_ok());

        proto::Wake wk;
        wk.prompt = "wake-payload-42";
        host.enqueue_stdout_all(proto::encode_driver_message(wk));
        CHECK(mgr->poll_session("s-wk", 0, 1000ULL).is_ok());

        // Finish turn 1 -> prompt-B drains as turn 2; the wake was dropped, never queued.
        proto::Done d1; d1.turn = 1; d1.outcome = proto::Outcome::Ok;
        host.enqueue_stdout_all(proto::encode_driver_message(d1));
        CHECK(mgr->poll_session("s-wk", 0, 2000ULL).is_ok());
        CHECK(mgr->session("s-wk")->open_turn == 2);
        CHECK(sent.size() == 2 && sent[1].find("prompt-B") != std::string::npos);

        // Finish turn 2 -> nothing more opens: no turn for the dropped wake.
        proto::Done d2; d2.turn = 2; d2.outcome = proto::Outcome::Ok;
        host.enqueue_stdout_all(proto::encode_driver_message(d2));
        CHECK(mgr->poll_session("s-wk", 0, 3000ULL).is_ok());
        CHECK(mgr->session("s-wk")->open_turn == 0);
        CHECK(mgr->session("s-wk")->queue.empty() && !mgr->session("s-wk")->wake_pending);
        CHECK(sent.size() == 2);
    }


    // 3. Person prompt is NOT blocked by can_auto_send during RateLimit; peer prompt IS blocked.
    {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "h10-person-rl", st::OpenOptions{}, store).is_ok());
        MockProcessHost host;
        std::vector<std::string> sent;
        host.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
            sent.emplace_back(line);
            return {};
        });
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "g-h10", "/srv", mgr).is_ok());

        SessionConfig cfg;
        cfg.session_id = "s-prl";
        cfg.ai_name = "emma";
        cfg.harness = Harness::Mock;
        cfg.binary = "/bin/mock";
        CHECK(mgr->create_or_update_session(cfg).is_ok());

        CHECK(mgr->submit_prompt("s-prl", "prompt-A", nullptr, false, 1000ULL).is_ok());
        CHECK(mgr->submit_prompt("s-prl", "person-B", nullptr, false, 1000ULL).is_ok());

        // RateLimit with future resets_at=50s holds automated sends at now=1000ms.
        proto::Error rl;
        rl.cause = "rate limited"; rl.turn = 1;
        rl.code = proto::ErrorCode::RateLimit; rl.resets_at = 50ULL;
        host.enqueue_stdout_all(proto::encode_driver_message(rl));
        CHECK(mgr->poll_session("s-prl", 0, 1000ULL).is_ok());

        // Person prompt-B is NOT gated by can_auto_send, so poll_session drains it immediately!
        CHECK(mgr->session("s-prl")->open_turn == 2);
        CHECK(!mgr->session("s-prl")->open_turn_is_peer);
        CHECK(mgr->session("s-prl")->queue.empty());
        CHECK(sent.size() == 2 && sent[1].find("person-B") != std::string::npos);
    }

    // 4. Atomic pop-before-open (zero duplicate-send crash window) AND is_peer preserved across persist/reload.
    {
        st::MemFs mem;
        {
            std::unique_ptr<st::Store> store;
            CHECK(st::Store::open(mem, "h10-atomic", st::OpenOptions{}, store).is_ok());
            MockProcessHost host;
            std::unique_ptr<DriverSessionManager> mgr;
            CHECK(open_test_mgr(*store, host, "g-h10", "/srv", mgr).is_ok());

            SessionConfig cfg;
            cfg.session_id = "s-atom";
            cfg.ai_name = "emma";
            cfg.harness = Harness::Mock;
            cfg.binary = "/bin/mock";
            CHECK(mgr->create_or_update_session(cfg).is_ok());

            CHECK(mgr->submit_prompt("s-atom", "prompt-A", nullptr, false).is_ok());
            CHECK(mgr->submit_prompt("s-atom", "peer-B", nullptr, true).is_ok());
            CHECK(mgr->submit_prompt("s-atom", "person-C", nullptr, false).is_ok());
            CHECK(mgr->session("s-atom")->queue.size() == 2);
            CHECK(mgr->session("s-atom")->queue[0].is_peer);
            CHECK(!mgr->session("s-atom")->queue[1].is_peer);

            // End turn 1 -> peer-B pops atomically into turn 2; person-C remains at queue[0].
            proto::Done d1; d1.turn = 1; d1.outcome = proto::Outcome::Ok;
            host.enqueue_stdout_all(proto::encode_driver_message(d1));
            CHECK(mgr->poll_session("s-atom", 0, 1000ULL).is_ok());
            CHECK(mgr->session("s-atom")->open_turn == 2);
            CHECK(mgr->session("s-atom")->open_turn_is_peer);
            CHECK(mgr->session("s-atom")->queue.size() == 1);

            // Simulate crash right after turn 2 persisted: on reload, peer-B must NOT be in queue!
            store->abandon_lock_for_test();
        }
        mem.clean_reboot();
        std::unique_ptr<st::Store> store2;
        CHECK(st::Store::open(mem, "h10-atomic", st::OpenOptions{}, store2).is_ok());
        MockProcessHost host2;
        std::unique_ptr<DriverSessionManager> mgr2;
        CHECK(open_test_mgr(*store2, host2, "g-h10", "/srv", mgr2).is_ok());
        const auto* snap = mgr2->session("s-atom");
        CHECK(snap != nullptr);
        // The turn the crash cut is told to go on, ahead of what waits; peer-B itself never comes back.
        CHECK(snap->queue.size() == 2);
        CHECK(snap->queue[0].is_wake && snap->queue[0].text == "The session was interrupted. Please continue");
        CHECK(snap->queue[1].text == "person-C");
        CHECK(!snap->queue[1].is_peer);
    }

    std::printf("  PASS test_h10_ratelimit_drain_wake_preserve_and_peer_flag\n");
}

} // namespace


void test_h3_large_prompt_and_write_failure_rollback() {
    // 1. Real PosixProcessHost: a 1.5 MiB prompt (e.g. >780 KB pasted image in base64) MUST succeed
    //    instead of failing at 1 MiB and wedging open_turn forever.
#if !defined(_WIN32)
    {
        TempDir sink_tmp("h3_sink");
        const fs::path sink_sh = sink_tmp.path / "sink.sh";
        {
            std::ofstream f(sink_sh);
            // Row 2.3: the sink answers the session open (initialize is 1, session/new 2), then reads everything.
            f << "#!/bin/sh\nread -r a\nread -r b\necho '{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"sessionId\":\"sink-1\"}}'\n"
                 "cat >/dev/null\n";
        }
        ::chmod(sink_sh.c_str(), 0755);

        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "/h3-large", st::OpenOptions{}, store).is_ok());
        auto host = make_posix_process_host();
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, *host, "srv-h3", "/state", mgr).is_ok());

        SessionConfig cfg;
        cfg.session_id = "h3-large";
        cfg.ai_name = "emma";
        cfg.harness = Harness::Antigravity;
        cfg.binary = sink_sh.string();
        cfg.account_home = sink_tmp.path.string();
        cfg.project_dir = sink_tmp.path.string();
        cfg.include_project_tools = false;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        wait_posix_session_open(*mgr, "h3-large");

        const std::string big_prompt(1536u * 1024u, 'A');
        std::uint64_t turn = 0;
        const Status sr = mgr->submit_prompt("h3-large", big_prompt, &turn);
        CHECK(sr.is_ok());
        CHECK(turn == 1);
        const auto snap = mgr->session("h3-large");
        CHECK(snap != nullptr && snap->open_turn == 1);
    }

    // 2a. Over-cap (>16 MiB) prompt over PosixProcessHost MUST fail cleanly AND leave open_turn == 0
    //     so the very next normal prompt succeeds immediately!
    {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "/h3-overcap", st::OpenOptions{}, store).is_ok());
        auto host = make_posix_process_host();
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, *host, "srv-h3", "/state", mgr).is_ok());

        SessionConfig cfg;
        cfg.session_id = "h3-overcap";
        cfg.ai_name = "emma";
        cfg.harness = Harness::Antigravity;
        TempDir oc_tmp("h3_oc");
        const fs::path oc_sink = oc_tmp.path / "sink.sh";
        {
            std::ofstream f(oc_sink);
            // Row 2.3: the sink answers the session open (initialize is 1, session/new 2), then reads everything.
            f << "#!/bin/sh\nread -r a\nread -r b\necho '{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"sessionId\":\"sink-1\"}}'\n"
                 "cat >/dev/null\n";
        }
        ::chmod(oc_sink.c_str(), 0755);
        cfg.binary = oc_sink.string();
        cfg.account_home = oc_tmp.path.string();
        cfg.project_dir = oc_tmp.path.string();
        cfg.include_project_tools = false;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        wait_posix_session_open(*mgr, "h3-overcap");

        const std::string huge_prompt(max_write_line_bytes(Harness::Claude) + 1024u * 1024u, 'B');
        std::uint64_t turn = 99;
        const Status bad = mgr->submit_prompt("h3-overcap", huge_prompt, &turn);
        CHECK(!bad.is_ok());
        const auto snap_after_bad = mgr->session("h3-overcap");
        CHECK(snap_after_bad != nullptr && snap_after_bad->open_turn == 0);
        CHECK(snap_after_bad->transcript.empty());

        std::uint64_t ok_turn = 0;
        const Status ok = mgr->submit_prompt("h3-overcap", "hello after oversize", &ok_turn);
        CHECK(ok.is_ok());
        CHECK(ok_turn == 1);
        const auto snap_after_ok = mgr->session("h3-overcap");
        CHECK(snap_after_ok != nullptr && snap_after_ok->open_turn == 1);
    }
#endif

    // 2b. A write rejected before any bytes are accepted rolls back open_turn to 0.
    {
        class FailingWriteHandle final : public ProcessHandle {
        public:
            bool fail_write = true;
            Status write_line(std::string_view line) override {
                return write_line_with_evidence(line).status;
            }
            ProcessWriteResult write_line_with_evidence(std::string_view) override {
                if (fail_write) return {Status::failed("simulated EPIPE"), true};
                return {Status::ok()};
            }
            Status close_stdin() override { return Status::ok(); }
            Status read_lines(int, std::vector<std::string>& lines_out, bool& eof_out) override {
                lines_out.clear();
                eof_out = false;
                return Status::ok();
            }
            ProcessExit poll_exit() override { return {}; }
            Status terminate(bool) override { return Status::ok(); }
            std::int64_t pid() const override { return 4242; }
        };
        class FailingWriteHost final : public ProcessHost {
        public:
            FailingWriteHandle* last = nullptr;
            Status spawn(const HarnessLaunchSpec&, const std::vector<int>&,
                         std::unique_ptr<ProcessHandle>& out) override {
                auto h = std::make_unique<FailingWriteHandle>();
                last = h.get();
                out = std::move(h);
                return Status::ok();
            }
        };

        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "/h3-write-fail", st::OpenOptions{}, store).is_ok());
        FailingWriteHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "srv-h3", "/state", mgr).is_ok());

        SessionConfig cfg;
        cfg.session_id = "h3-wf";
        cfg.ai_name = "emma";
        cfg.harness = Harness::Mock;
        cfg.binary = "/bin/mock";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        CHECK(mgr->start_driver("h3-wf").is_ok());

        std::uint64_t turn = 99;
        const Status kept = mgr->submit_prompt("h3-wf", "prompt into dead pipe", &turn);
        CHECK(kept.is_ok() && turn == 0);   // none of it was written: it waits, and goes first
        const auto snap = mgr->session("h3-wf");
        CHECK(snap != nullptr && snap->open_turn == 0);
        CHECK(snap->transcript.size() == 1 && snap->transcript.back().text == "prompt into dead pipe");
        CHECK(snap->queue.size() == 1 && snap->queue.front().text == "prompt into dead pipe");

        host.last->fail_write = false;
        std::uint64_t ok_turn = 99;
        CHECK(mgr->submit_prompt("h3-wf", "recovered prompt", &ok_turn).is_ok());
        CHECK(ok_turn == 0);
        CHECK(mgr->session("h3-wf")->open_turn == 1);
        CHECK(mgr->session("h3-wf")->transcript.back().text == "prompt into dead pipe");
        CHECK(mgr->session("h3-wf")->queue.size() == 1 && mgr->session("h3-wf")->queue.front().text == "recovered prompt");
    }

    // 3. [RED-FIRST Item 1] Per-harness cap: Mock (nexus protocol) MUST refuse >1 MiB (docs/driver-protocol.md)!
    {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "/h3-mock-1mib", st::OpenOptions{}, store).is_ok());
        MockProcessHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "srv-h3", "/state", mgr).is_ok());

        SessionConfig cfg;
        cfg.session_id = "h3-mock-cap";
        cfg.ai_name = "emma";
        cfg.harness = Harness::Mock;
        cfg.binary = "/bin/mock";
        CHECK(mgr->create_or_update_session(cfg).is_ok());

        CHECK(mgr->start_driver("h3-mock-cap").is_ok());
        const std::uint64_t seq_before = store->seq();
        const std::string over_1mib(1100u * 1024u, 'M');
        const Status sr = mgr->submit_prompt("h3-mock-cap", over_1mib);
        CHECK(!sr.is_ok());
        CHECK(mgr->session("h3-mock-cap")->open_turn == 0);
        // Mutation-verification: pre-mutation size check must refuse with ZERO store writes!
        CHECK(store->seq() == seq_before);
    }

    // 4. [RED-FIRST Item 4] Steer size-check & delivery mark: failed write_line on steer MUST NOT mark delivered!
    {
        class FailSteerHandle final : public ProcessHandle {
        public:
            int writes = 0;
            bool fail_next = false;
            Status write_line(std::string_view) override {
                ++writes;
                return fail_next ? Status::failed("simulated steer EPIPE") : Status::ok();
            }
            ProcessWriteResult write_line_with_evidence(std::string_view line) override {
                // This fixture rejects the frame before accepting any bytes, so the same host can take the next steer.
                return {write_line(line), fail_next};
            }
            Status close_stdin() override { return Status::ok(); }
            Status read_lines(int, std::vector<std::string>& lines_out, bool& eof_out) override {
                lines_out.clear(); eof_out = false; return Status::ok();
            }
            ProcessExit poll_exit() override { return {}; }
            Status terminate(bool) override { return Status::ok(); }
            std::int64_t pid() const override { return 4343; }
        };
        class FailSteerHost final : public ProcessHost {
        public:
            FailSteerHandle* last = nullptr;
            Status spawn(const HarnessLaunchSpec&, const std::vector<int>&,
                         std::unique_ptr<ProcessHandle>& out) override {
                auto h = std::make_unique<FailSteerHandle>();
                last = h.get();
                out = std::move(h);
                return Status::ok();
            }
        };

        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "/h3-steer", st::OpenOptions{}, store).is_ok());
        FailSteerHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "srv-h3", "/state", mgr).is_ok());

        SessionConfig cfg;
        cfg.session_id = "h3-st";
        cfg.ai_name = "emma";
        cfg.harness = Harness::Mock;
        cfg.binary = "/bin/mock";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        CHECK(mgr->submit_prompt("h3-st", "open turn").is_ok());

        // Oversized steer on Mock (>1 MiB) MUST be refused and NOT delivered!
        const std::string big_steer(1100u * 1024u, 'S');
        CHECK(!mgr->steer_open_turn("h3-st", big_steer, true).is_ok());
        CHECK(mgr->session("h3-st")->in_flight_steers.empty());
        CHECK(mgr->session("h3-st")->delivered_steers.empty());

        // Normal steer with failing write_line MUST fail and NOT be marked in-flight/delivered, in the session
        // or in the adapter, and must not stay pending for a later push to deliver. (Reversed witness: the code
        // before the #1280 review marked it delivered in the adapter first, so the adapter check, and the count
        // after the next steer, failed there.)
        host.last->fail_next = true;
        CHECK(!mgr->steer_open_turn("h3-st", "normal steer", true).is_ok());
        CHECK(mgr->session("h3-st")->in_flight_steers.empty());
        CHECK(mgr->session("h3-st")->delivered_steers.empty());
        CHECK(mgr->session("h3-st")->pending_steers.empty());
        CHECK(mgr->adapter("h3-st")->delivered_steers().empty());
        CHECK(mgr->adapter("h3-st")->in_flight_steers().empty());
        host.last->fail_next = false;
        CHECK(mgr->steer_open_turn("h3-st", "next steer", true).is_ok());
        CHECK(mgr->session("h3-st")->delivered_steers.size() == 1);
    }

    // 5. [Items 2, 5, 6] Full rollback on write_line failure (Antigravity): verifies persisted store reload,
    //    next_req_id restoration, AND adapter state (turn_active, p0_req_id, prompt_generating) all rolled back!
    {
        class RecordingFailHandle final : public ProcessHandle {
        public:
            bool fail_turn = true;
            std::vector<std::string> written;
            std::vector<std::string> stdout_lines;  // what the harness says next (the session open's answer)
            Status write_line(std::string_view line) override {
                return write_line_with_evidence(line).status;
            }
            ProcessWriteResult write_line_with_evidence(std::string_view line) override {
                if (fail_turn && line.find("session/prompt") != std::string_view::npos) {
                    return {Status::failed("simulated turn EPIPE"), true};
                }
                written.emplace_back(line);
                return {Status::ok()};
            }
            Status close_stdin() override { return Status::ok(); }
            Status read_lines(int, std::vector<std::string>& lines_out, bool& eof_out) override {
                lines_out = std::move(stdout_lines);
                stdout_lines.clear();
                eof_out = false;
                return Status::ok();
            }
            ProcessExit poll_exit() override { return {}; }
            Status terminate(bool) override { return Status::ok(); }
            std::int64_t pid() const override { return 4444; }
        };
        class RecordingFailHost final : public ProcessHost {
        public:
            RecordingFailHandle* last = nullptr;
            Status spawn(const HarnessLaunchSpec&, const std::vector<int>&,
                         std::unique_ptr<ProcessHandle>& out) override {
                auto h = std::make_unique<RecordingFailHandle>();
                last = h.get();
                out = std::move(h);
                return Status::ok();
            }
        };

        TempDir agy_tmp("h3_agy_rb");
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "/h3-agy-rb", st::OpenOptions{}, store).is_ok());
        RecordingFailHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "srv-h3", "/state", mgr).is_ok());

        SessionConfig cfg;
        cfg.session_id = "h3-agy";
        cfg.ai_name = "emma";
        cfg.harness = Harness::Antigravity;
        cfg.binary = "/bin/mock";
        cfg.account_home = agy_tmp.path.string();
        cfg.project_dir = agy_tmp.path.string();
        cfg.include_project_tools = false;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        CHECK(mgr->start_driver("h3-agy").is_ok());
        // The session opens before any turn is written (row 2.3).
        host.last->stdout_lines.push_back(R"({"jsonrpc":"2.0","id":2,"result":{"sessionId":"h3-agy-root"}})");
        CHECK(mgr->poll_session("h3-agy", 0, 1).is_ok());
        CHECK(mgr->session("h3-agy")->vendor_session_id == "h3-agy-root");

        CHECK(mgr->submit_prompt("h3-agy", "will fail write").is_ok());
        // In-memory snapshot rolled back, and the prompt waits:
        CHECK(mgr->session("h3-agy")->queue.size() == 1);
        CHECK(mgr->session("h3-agy")->open_turn == 0);
        CHECK(mgr->session("h3-agy")->next_turn == 1);
        CHECK(mgr->session("h3-agy")->transcript.size() == 1);
        // Adapter turn context rolled back (Item 2):
        const HarnessAdapter* ad = mgr->adapter("h3-agy");
        CHECK(ad != nullptr);
        CHECK(!ad->turn_active());
        CHECK(ad->p0_req_id() == 0);
        CHECK(!ad->prompt_generating());
        // Persisted store rolled back (reload fresh manager on same store!):
        {
            MockProcessHost reload_host;
            std::unique_ptr<DriverSessionManager> reloaded;
            CHECK(open_test_mgr(*store, reload_host, "srv-h3", "/state", reloaded).is_ok());
            CHECK(reloaded->session("h3-agy") != nullptr);
            CHECK(reloaded->session("h3-agy")->open_turn == 0);
            CHECK(reloaded->session("h3-agy")->next_turn == 1);
        }
        // next_req_id restored: succeeding turn gets req_id 3 (after initialize=1, session/new=2)!
        host.last->fail_turn = false;
        CHECK(mgr->submit_prompt("h3-agy", "recovered turn").is_ok());
        CHECK(mgr->adapter("h3-agy")->p0_req_id() == 3);
    }

    // 6. [Item 3] An open whose commit fails. Row 3.8 (DRV-1) changed this block: the open turn is now stored BEFORE its
    //    line is written, so (b) no longer writes then quarantines the driver; it writes nothing and the driver runs.
    //    (a) is a write that fails while the store breaks at the same moment: the record put back after the failed
    //    write cannot be stored, so the store keeps the open turn it committed first and recovery owes a RETURNED for
    //    it (the prompt in the transcript), where before nothing of it was stored. The common case, a failed write on
    //    a healthy store, still leaves the store as it was (block 5 above: reload has next_turn 1).
    {
        class AlwaysFailWriteHandle final : public ProcessHandle {
        public:
            Status write_line(std::string_view) override { return Status::failed("simulated EPIPE"); }
            Status close_stdin() override { return Status::ok(); }
            Status read_lines(int, std::vector<std::string>& lines_out, bool& eof_out) override {
                lines_out.clear(); eof_out = false; return Status::ok();
            }
            ProcessExit poll_exit() override { return {}; }
            Status terminate(bool) override { return Status::ok(); }
            std::int64_t pid() const override { return 4545; }
        };
        class AlwaysFailWriteHost final : public ProcessHost {
        public:
            st::MemFs* mem_to_fail = nullptr;
            Status spawn(const HarnessLaunchSpec&, const std::vector<int>&,
                         std::unique_ptr<ProcessHandle>& out) override {
                out = std::make_unique<AlwaysFailWriteHandle>();
                return Status::ok();
            }
        };

        class FailAfterOpenHandle final : public ProcessHandle {
        public:
            st::MemFs* mem_fs = nullptr;
            Status write_line(std::string_view line) override {
                return write_line_with_evidence(line).status;
            }
            ProcessWriteResult write_line_with_evidence(std::string_view) override {
                // Arms MemFs write failures as write_line fails: the open's own commit has already landed, and the
                // put-back of the record before it is the write these armed failures refuse.
                if (mem_fs) mem_fs->fail_next_write(4);
                return {Status::failed("simulated EPIPE"), true};
            }
            Status close_stdin() override { return Status::ok(); }
            Status read_lines(int, std::vector<std::string>& lines_out, bool& eof_out) override {
                lines_out.clear(); eof_out = false; return Status::ok();
            }
            ProcessExit poll_exit() override { return {}; }
            Status terminate(bool) override { return Status::ok(); }
            std::int64_t pid() const override { return 4646; }
        };
        class FailAfterOpenHost final : public ProcessHost {
        public:
            st::MemFs* mem_fs = nullptr;
            Status spawn(const HarnessLaunchSpec&, const std::vector<int>&,
                         std::unique_ptr<ProcessHandle>& out) override {
                auto h = std::make_unique<FailAfterOpenHandle>();
                h->mem_fs = mem_fs;
                out = std::move(h);
                return Status::ok();
            }
        };

        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "/h3-rb-quarantine", st::OpenOptions{}, store).is_ok());
        FailAfterOpenHost host;
        host.mem_fs = &mem;
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "srv-h3", "/state", mgr).is_ok());

        SessionConfig cfg;
        cfg.session_id = "h3-q";
        cfg.ai_name = "emma";
        cfg.harness = Harness::Mock;
        cfg.binary = "/bin/mock";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        CHECK(mgr->start_driver("h3-q").is_ok());

        // (a) Failed write_line while the store also starts failing: memory is rolled back; the store keeps the open turn
        //     it committed before the write, and recovery turns it into a RETURNED owed with the prompt in the transcript.
        const Status wst = mgr->submit_prompt("h3-q", "trigger failed write while store failing");
        CHECK(!wst.is_ok());
        CHECK(mgr->session("h3-q")->open_turn == 0);
        CHECK(mgr->session("h3-q")->next_turn == 1);
        CHECK(mgr->session("h3-q")->transcript.empty());

        mem.fail_next_write(0);
        (void)store->close();
        std::unique_ptr<st::Store> store2;
        CHECK(st::Store::open(mem, "/h3-rb-quarantine", st::OpenOptions{}, store2).is_ok());
        MockProcessHost reload_host;
        std::unique_ptr<DriverSessionManager> mgr_reloaded;
        CHECK(open_test_mgr(*store2, reload_host, "srv-h3", "/state", mgr_reloaded).is_ok());
        CHECK(mgr_reloaded->session("h3-q")->open_turn == 0);
        CHECK(mgr_reloaded->session("h3-q")->next_turn == 2);
        // The failed rollback left the first write unconfirmed. Show the original once and warn once.
        const auto& transcript = mgr_reloaded->session("h3-q")->transcript;
        using EntryKind = SessionSnapshot::TranscriptItem::Kind;
        CHECK(transcript.size() == 2);
        CHECK(transcript[0].kind == EntryKind::UserPrompt && transcript[0].turn == 1);
        CHECK(transcript[0].text == "trigger failed write while store failing");
        CHECK(transcript[1].kind == EntryKind::Notice && transcript[1].turn == 1);
        CHECK(transcript[1].text.find("could not confirm delivery") != std::string::npos);
        CHECK(mgr_reloaded->session("h3-q")->return_owed == 1);
        // Neither a restart nor a quarantine leaves it down.
        CHECK(!mgr_reloaded->session("h3-q")->driver_down);

        // (b) The open's commit fails: nothing is written to the driver, which keeps running with no turn open, and
        //     reload from store has no phantom open turn (driver_down=true there from durable_live, EndedWork).
        st::MemFs mem_p;
        std::unique_ptr<st::Store> store_p;
        CHECK(st::Store::open(mem_p, "/h3-persist-quarantine", st::OpenOptions{}, store_p).is_ok());
        std::vector<std::string> writes_p;
        MockProcessHost host_p([&](std::string_view line) {
            writes_p.emplace_back(line);
            return std::vector<std::string>{};
        });
        std::unique_ptr<DriverSessionManager> mgr_p;
        CHECK(open_test_mgr(*store_p, host_p, "srv-h3", "/state", mgr_p).is_ok());
        CHECK(mgr_p->create_or_update_session(cfg).is_ok());
        CHECK(mgr_p->start_driver("h3-q").is_ok());
        mem_p.fail_next_write(4);
        const Status pst = mgr_p->submit_prompt("h3-q", "write ok then persist fail");
        CHECK(!pst.is_ok());
        CHECK(writes_p.empty());
        CHECK(!mgr_p->session("h3-q")->driver_down);
        CHECK(mgr_p->session("h3-q")->driver_alive);
        CHECK(mgr_p->session("h3-q")->open_turn == 0);
        CHECK(mgr_p->session("h3-q")->next_turn == 1);
        CHECK(mgr_p->session("h3-q")->transcript.empty());

        mem_p.fail_next_write(0);
        (void)store_p->close();
        std::unique_ptr<st::Store> store_p2;
        CHECK(st::Store::open(mem_p, "/h3-persist-quarantine", st::OpenOptions{}, store_p2).is_ok());
        std::unique_ptr<DriverSessionManager> mgr_p2;
        CHECK(open_test_mgr(*store_p2, host_p, "srv-h3", "/state", mgr_p2).is_ok());
        CHECK(mgr_p2->session("h3-q")->open_turn == 0);
        CHECK(mgr_p2->session("h3-q")->next_turn == 1);
        CHECK(mgr_p2->session("h3-q")->transcript.empty());
        // The driver was up and no server saw it end: said to the AI, and the session is merely not running.
        CHECK(!mgr_p2->session("h3-q")->driver_down && mgr_p2->session("h3-q")->return_owed == 1);
    }
    std::printf("  [PASS] test_h3_large_prompt_and_write_failure_rollback\n");
}

// #1280 review: a turn that fails to open (refused for size, or its write fails) must lose nothing: the queued
// prompt it was for, the previous turn's steer lists, or (for Claude) a steer that never reached the driver.
// Each block is a reversed witness: it fails on 8e8641ec, the head the review read. No real time, sockets or
// processes: a scripted ProcessHost whose writes fail on demand, a MemFs store, and lines fed by hand.
namespace pr1280 {

class ScriptedHandle final : public ProcessHandle {
public:
    ScriptedHandle(const bool* fail, int* attempts, const bool* definitely_unwritten)
        : fail_(fail), attempts_(attempts), definitely_unwritten_(definitely_unwritten) {}
    Status write_line(std::string_view line) override {
        return write_line_with_evidence(line).status;
    }
    ProcessWriteResult write_line_with_evidence(std::string_view line) override {
        ++*attempts_;
        if (*fail_) return {Status::failed("simulated EPIPE"), *definitely_unwritten_};
        written.emplace_back(line);
        if (all != nullptr) all->emplace_back(line);
        return {Status::ok()};
    }
    Status close_stdin() override { return Status::ok(); }
    Status read_lines(int, std::vector<std::string>& lines_out, bool& eof_out) override {
        lines_out.clear();
        eof_out = ended;
        return Status::ok();
    }
    ProcessExit poll_exit() override {
        ProcessExit ex;
        ex.exited = ended;
        if (ended) ex.status = 1;
        return ex;
    }
    Status terminate(bool) override { return Status::ok(); }
    std::int64_t pid() const override { return 4747; }
    std::vector<std::string> written;
    std::vector<std::string>* all = nullptr;    // the host's, over every driver it started
    bool ended = false;     // the process has gone; the server learns it at its next poll

private:
    const bool* fail_;
    int* attempts_;
    const bool* definitely_unwritten_;
};

class ScriptedHost final : public ProcessHost {
public:
    bool fail_writes = false;
    bool writes_definitely_unwritten = true;
    int write_attempts = 0;  // every write_line, failed or not: one try per event, never a hot loop
    ScriptedHandle* last = nullptr;
    std::vector<std::string> written;
    Status spawn(const HarnessLaunchSpec&, const std::vector<int>&, std::unique_ptr<ProcessHandle>& out) override {
        auto h = std::make_unique<ScriptedHandle>(&fail_writes, &write_attempts, &writes_definitely_unwritten);
        h->all = &written;
        last = h.get();
        out = std::move(h);
        return Status::ok();
    }
};

std::string mock_done(std::uint64_t turn) {
    proto::Done d;
    d.turn = turn;
    d.outcome = proto::Outcome::Ok;
    return proto::encode_driver_message(d) + "\n";
}

std::string mock_hello() {
    proto::Hello h;
    h.harness = "mock";
    return proto::encode_driver_message(h) + "\n";
}

bool has_notice(const SessionSnapshot& snap, std::string_view needle) {
    for (const auto& t : snap.transcript) {
        if (t.kind == SessionSnapshot::TranscriptItem::Kind::Notice && t.text.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

const std::string kClaudeResult = "{\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false,\"result\":\"r\"}\n";

struct Rig {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    ScriptedHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    proto::LineReader lr{proto::kMaxLineBytes};
    Rig(const std::string& dir, Harness h) {
        CHECK(st::Store::open(mem, dir, st::OpenOptions{}, store).is_ok());
        CHECK(open_test_mgr(*store, host, "srv-1280", "/state", mgr).is_ok());
        SessionConfig cfg;
        cfg.session_id = "s";
        cfg.ai_name = "emma";
        cfg.harness = h;
        cfg.binary = "/bin/mock";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
    }
    const SessionSnapshot& snap() const { return *mgr->session("s"); }
    Status feed(const std::string& chunk, std::uint64_t now_ms = 1000) {
        return mgr->feed_raw_chunk("s", lr, chunk, now_ms);
    }
    // The queue as a fresh manager reads it back from the store.
    std::deque<std::string> stored_queue() {
        MockProcessHost reload_host;
        std::unique_ptr<DriverSessionManager> reloaded;
        CHECK(open_test_mgr(*store, reload_host, "srv-1280", "/state", reloaded).is_ok());
        CHECK(reloaded->session("s") != nullptr);
        std::deque<std::string> texts;
        // Less the reopened manager's own word to go on, for a turn the store has open.
        for (const auto& q : reloaded->session("s")->queue)
            if (!texts.empty() || !q.is_wake || q.text != "The session was interrupted. Please continue") texts.push_back(q.text);
        return texts;
    }
};

} // namespace pr1280

// Cold read of c386af5b: a turn whose session record could never be stored is refused before its write (never
// sent, then quarantined and sent again); a steer whose escaped line is over the cap is refused before it is
// queued; a wake whose open fails waits in the queue, never lost.
void test_terminal_projection_persists_until_next_turn() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "terminal", st::OpenOptions{}, store).is_ok());
    const std::string kind(DriverSessionManager::kSessionKind);
    auto put = [&](const char* id, std::string_view json, st::SchemaVersion version) {
        CHECK(store->transact([&](st::Transaction& tx) {
            return tx.put(kind, id, st::Bytes(json.begin(), json.end()), version);
        }).is_ok());
    };
    put("old", R"({"session_id":"old","ai_name":"test","harness":"mock"})", {1, 0, 1});
    put("malformed", R"({"session_id":"malformed","ai_name":"test","harness":"mock",
         "last_turn_errored":"yes","last_error_code":"stale","last_error_message":"stale",
         "last_exit_status":9223372036854775807})", {1, 1, 1});
    put("terminal", R"({"session_id":"terminal","ai_name":"test","harness":"mock","binary":"/bin/mock",
         "next_turn":2,"durable_live":true,"last_turn_errored":true,"last_error_code":"driver_turn_failed",
         "last_error_message":"Synthetic failure","last_exit_status":-9})", {1, 1, 1});
    put("zero", R"({"session_id":"zero","ai_name":"test","harness":"mock",
         "durable_live":true,"last_exit_status":0})", {1, 1, 1});

    pr1280::ScriptedHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    auto reopen = [&] {
        mgr.reset();
        store.reset();
        CHECK(st::Store::open(mem, "terminal", st::OpenOptions{}, store).is_ok());
        CHECK(open_test_mgr(*store, host, "terminal-server", "/terminal", mgr).is_ok());
    };
    auto check_failure = [&](const SessionSnapshot& snap) {
        CHECK(snap.last_turn_errored);
        CHECK(snap.last_error_code == "driver_turn_failed");
        CHECK(snap.last_error_message == "Synthetic failure");
        CHECK(snap.last_exit_status == -9);
    };
    auto check_empty = [&](const char* id) {
        const auto* snap = mgr->session(id);
        CHECK(!snap->last_turn_errored);
        CHECK(snap->last_error_code.empty());
        CHECK(snap->last_error_message.empty());
        CHECK(!snap->last_exit_status);
    };
    // The record itself holds the failure, and gives back what the writer put.
    const auto stored = [&](const char* id) {
        const auto rec = store->get(kind, id);
        CHECK(rec.has_value());
        SessionSnapshot s;
        CHECK(decode_session_record(st::ByteSpan(rec->value), s).is_ok());
        return s;
    };
    check_failure(stored("terminal"));
    {
        SessionSnapshot again;
        const st::Bytes raw = encode_session_record(stored("terminal"));
        CHECK(decode_session_record(st::ByteSpan(raw), again).is_ok());
        check_failure(again);
    }
    CHECK(stored("zero").last_exit_status == 0);
    // A new server shows nothing failed now (v1 keeps the marks in memory), and stores that.
    for (int i = 0; i < 2; ++i) {
        reopen();
        for (const char* id : {"old", "malformed", "terminal", "zero"}) check_empty(id);
        CHECK(!stored("terminal").last_turn_errored && !stored("terminal").last_exit_status);
        CHECK(mgr->session("old")->global_id == "terminal-server.old");
        CHECK(mgr->corrupt_sessions().empty());
    }

    // This server's own failure stays shown through an open that fails, and goes when a turn opens.
    CHECK(mgr->submit_prompt("terminal", "fails").is_ok());
    CHECK(mgr->session("terminal")->open_turn == 2);
    proto::Error failure;
    failure.turn = 2;
    failure.code = proto::ErrorCode::Harness;
    failure.cause = "Synthetic failure";
    proto::LineReader lr;
    CHECK(mgr->feed_raw_chunk("terminal", lr, proto::encode_driver_message(failure) + "\n", 1000).is_ok());
    const auto shown = [&] {
        const auto* snap = mgr->session("terminal");
        CHECK(snap->open_turn == 0 && snap->last_turn_errored);
        CHECK(snap->last_error_code == "driver_turn_failed" && snap->last_error_message == "Synthetic failure");
    };
    shown();
    host.fail_writes = true;
    CHECK(mgr->submit_prompt("terminal", "fails before delivery").is_ok());   // kept for the next event
    shown();
    host.fail_writes = false;
    CHECK(mgr->submit_prompt("terminal", "next turn").is_ok());
    CHECK(mgr->session("terminal")->open_turn == 3);
    check_empty("terminal");
}

void test_pr1280_record_cap_steer_escape_and_wake() {
    using pr1280::Rig;

    // A conversation of any length is kept: the store's 64 MiB is for one record, and each entry is one
    // (session_record.h). Eight prompts of 15 MiB, each opened and stored.
    {
        Rig r("/1280-record-cap", Harness::Claude);
        const std::string big(15u << 20, 'x');
        for (int i = 0; i < 8; ++i) {
            CHECK(r.mgr->submit_prompt("s", big).is_ok());
            CHECK(r.feed(pr1280::kClaudeResult, 2000 + static_cast<std::uint64_t>(i)).is_ok());
            CHECK(r.snap().open_turn == 0);
        }
        CHECK(r.mgr->submit_prompt("s", "small").is_ok());
        CHECK(r.host.last->written.back().find("small") != std::string::npos);

        // Queued behind the open turn the prompts are in the session's own record: the one it could not be stored with
        // is refused and taken back out, in memory and in the store, so nothing is left to be sent later.
        int queued = 0;
        Status st = Status::ok();
        while (queued < 8 && (st = r.mgr->submit_prompt("s", big)).is_ok()) ++queued;
        std::fprintf(stderr, "  %d prompts of 15 MiB queued; then: %.200s\n", queued, st.message().c_str());
        CHECK(queued >= 3 && queued < 5 && st.message().find("kMaxValueBytes") != std::string::npos);
        CHECK(r.snap().queue.size() == static_cast<std::size_t>(queued));
        CHECK(r.stored_queue().size() == static_cast<std::size_t>(queued));
        CHECK(r.mgr->submit_prompt("s", "after").is_ok());
        CHECK(r.snap().queue.back().text == "after");
    }

    // Steer escaping: under the cap as text, over it as a line (every quote escaped): refused before it is
    // queued, with nothing written and nothing left pending; a small steer still goes.
    {
        Rig r("/1280-steer-escape", Harness::Mock);
        CHECK(r.mgr->submit_prompt("s", "first").is_ok());
        const std::size_t writes = r.host.last->written.size();
        const std::string quotes((proto::kMaxLineBytes / 2) + 1024, '"');
        using Failure = DriverSessionManager::SteerFailure;
        Failure failure = Failure::Other;
        Status st = r.mgr->steer_bus_turn("s", quotes, BusGive{1, 1, true}, std::nullopt, &failure);
        CHECK(!st.is_ok() && st.code() == st::Status::Code::Refused && failure == Failure::TooLarge);
        CHECK(r.snap().pending_steers.empty());
        CHECK(r.host.last->written.size() == writes);
        CHECK(r.mgr->steer_open_turn("s", "small steer", true, nullptr, 1600).is_ok());
        CHECK(r.host.last->written.size() == writes + 1);

        r.host.fail_writes = true;
        st = r.mgr->steer_bus_turn("s", "a write can fail for another reason", BusGive{1, 2, true}, std::nullopt,
                                   &failure);
        CHECK(!st.is_ok() && failure != Failure::TooLarge);
    }

    // Wake whose write fails: one try this event, then it is kept as the held wake; the next poll sends it.
    {
        Rig r("/1280-wake-fail", Harness::Mock);
        CHECK(r.mgr->submit_prompt("s", "first").is_ok());
        CHECK(r.feed(pr1280::mock_done(1), 1000).is_ok());
        CHECK(r.snap().open_turn == 0);
        r.host.fail_writes = true;
        const int tries = r.host.write_attempts;
        CHECK(!r.feed(proto::encode_driver_message(proto::Wake{"wake-x"}) + "\n", 2000).is_ok());
        CHECK(r.host.write_attempts == tries + 1);
        CHECK(r.snap().open_turn == 0);
        CHECK(r.snap().queue.empty() && r.snap().held_wake == "wake-x" && r.snap().wake_pending);
        r.host.fail_writes = false;
        CHECK(r.feed(pr1280::mock_hello(), 3000).is_ok());
        CHECK(r.snap().open_turn == 2 && r.snap().open_turn_is_wake);
        CHECK(r.snap().queue.empty());
        CHECK(r.host.last->written.back().find("wake-x") != std::string::npos);
    }
    std::printf("  PASS test_pr1280_record_cap_steer_escape_and_wake\n");
}

void test_pr1280_failed_open_keeps_queue_steers_and_no_phantom() {
    using pr1280::Rig;

    // Finding 1, Done path, write fails: the queued prompt Done pops stays queued, in memory and in the store.
    {
        Rig r("/1280-done-write", Harness::Mock);
        CHECK(r.mgr->submit_prompt("s", "first").is_ok());
        CHECK(r.mgr->submit_prompt("s", "queued one").is_ok());
        CHECK(r.snap().queue.size() == 1);
        r.host.fail_writes = true;
        CHECK(!r.feed(pr1280::mock_done(1)).is_ok());
        CHECK(r.snap().open_turn == 0);
        CHECK(r.snap().queue.size() == 1 && r.snap().queue.front().text == "queued one");
        const auto stored = r.stored_queue();
        CHECK(stored.size() == 1 && stored.front() == "queued one");

        // Gap (b): a new prompt goes behind it, never past it. The submit is accepted (queued); its event's one
        // try at the queue's oldest fails, once: no loop on a write that fails every time.
        const int tries = r.host.write_attempts;
        std::uint64_t t = 99;
        CHECK(r.mgr->submit_prompt("s", "another", &t).is_ok());
        CHECK(t == 0);
        CHECK(r.host.write_attempts == tries + 1);
        CHECK(r.snap().open_turn == 0);
        CHECK(r.snap().queue.size() == 2 && r.snap().queue.front().text == "queued one" && r.snap().queue.back().text == "another");
        CHECK(r.stored_queue().size() == 2);

        // Writes work again: the next event, here a driver's hello, opens the oldest; the rest wait for its end.
        r.host.fail_writes = false;
        CHECK(r.feed(pr1280::mock_hello(), 3000).is_ok());
        CHECK(r.snap().open_turn == 2);
        CHECK(r.snap().queue.size() == 1 && r.snap().queue.front().text == "another");
        CHECK(r.host.last->written.back().find("queued one") != std::string::npos);
        CHECK(r.feed(pr1280::mock_done(2), 4000).is_ok());
        CHECK(r.snap().open_turn == 3);
        CHECK(r.snap().queue.empty());
    }

    // Gap (b), admin start: with prompts stalled in the queue the driver is not down, yet an admin start is the
    // event that tries again (8e8641ec refused it: "Driver is not down; nothing to start").
    {
        Rig r("/1280-admin-stalled", Harness::Mock);
        CHECK(r.mgr->submit_prompt("s", "first").is_ok());
        CHECK(r.mgr->submit_prompt("s", "stalled").is_ok());
        r.host.fail_writes = true;
        CHECK(!r.feed(pr1280::mock_done(1)).is_ok());
        CHECK(!r.snap().driver_down && r.snap().open_turn == 0 && r.snap().queue.size() == 1);
        r.host.fail_writes = false;
        CHECK(r.mgr->admin_start("s", true, 2000).is_ok());
        CHECK(r.snap().open_turn == 2);
        CHECK(r.snap().queue.empty());
    }

    // Gap (a), submit time: a prompt under the cap whose encoded line is over it (every quote escaped) is
    // refused before it is queued (8e8641ec queued it, then refused it at every turn's end, blocking the queue).
    {
        Rig r("/1280-queue-encoded", Harness::Mock);
        CHECK(r.mgr->submit_prompt("s", "first").is_ok());
        const std::string quotes(600u * 1024u, '"');
        CHECK(quotes.size() <= max_write_line_bytes(Harness::Mock));
        CHECK(!r.mgr->submit_prompt("s", quotes).is_ok());
        CHECK(r.snap().queue.empty());
        CHECK(r.mgr->submit_prompt("s", "behind it").is_ok());
        CHECK(r.feed(pr1280::mock_done(1)).is_ok());
        CHECK(r.snap().open_turn == 2);
    }

    // A recovery notice owed since a prompt was queued can push it over the cap. Send the prompt and keep
    // the notice owed through that turn's completion, then send it with the next prompt that has room.
    {
        Rig r("/1280-open-too-large", Harness::Mock);
        CHECK(r.mgr->submit_prompt("s", "first").is_ok());
        const std::string near_cap(max_write_line_bytes(Harness::Mock) - 1024u, 'A');
        CHECK(r.mgr->submit_prompt("s", near_cap).is_ok());
        CHECK(r.mgr->submit_prompt("s", "behind it").is_ok());
        CHECK(r.mgr->handle_driver_crash("s", std::string(2048u, 'r')).is_ok());
        CHECK(r.snap().return_owed > 0 && r.snap().queue.size() == 2);
        const int tries = r.host.write_attempts;
        CHECK(r.mgr->admin_start("s", true, 2000).is_ok());
        CHECK(r.snap().open_turn == 2);
        CHECK(r.snap().queue.size() == 1 && r.stored_queue().size() == 1);
        CHECK(r.host.write_attempts == tries + 1);
        CHECK(r.host.last->written.back().find(near_cap) != std::string::npos);
        CHECK(r.host.last->written.back().find("RETURNED:") == std::string::npos);
        CHECK(r.snap().return_owed > 0 && !r.snap().return_carried && r.snap().return_sent_count == 0);

        CHECK(r.feed(pr1280::mock_done(2), 2001).is_ok());
        CHECK(r.snap().open_turn == 3);
        CHECK(r.snap().queue.empty());
        CHECK(!pr1280::has_notice(r.snap(), "was not sent"));
        CHECK(r.host.write_attempts == tries + 2);
        CHECK(r.host.last->written.back().find("behind it") != std::string::npos);
        CHECK(r.host.last->written.back().find("RETURNED:") != std::string::npos);
        CHECK(r.snap().return_owed > 0 && r.snap().return_carried && r.snap().return_sent_count == 1);
        CHECK(r.stored_queue().empty());
        CHECK(r.feed(pr1280::mock_done(3), 2002).is_ok());
        CHECK(r.snap().return_owed == 0);
    }

    // Finding 1, queue time: a prompt over the cap is refused as it would be with no turn open, never queued.
    {
        Rig r("/1280-queue-size", Harness::Mock);
        CHECK(r.mgr->submit_prompt("s", "first").is_ok());
        const std::string over(max_write_line_bytes(Harness::Mock) + 1, 'Q');
        CHECK(!r.mgr->submit_prompt("s", over).is_ok());
        CHECK(r.snap().queue.empty());
        CHECK(r.snap().open_turn == 1);
    }

    // Finding 1, admin start path: the driver is cut with a prompt queued; the admin start's open fails.
    {
        Rig r("/1280-admin", Harness::Mock);
        CHECK(r.mgr->submit_prompt("s", "first").is_ok());
        CHECK(r.mgr->submit_prompt("s", "queued two").is_ok());
        CHECK(r.mgr->handle_driver_crash("s", "test cut").is_ok());
        CHECK(r.snap().driver_down && r.snap().open_turn == 0);
        r.host.fail_writes = true;
        CHECK(!r.mgr->admin_start("s", true, 2000).is_ok());
        CHECK(r.snap().open_turn == 0);
        CHECK(r.snap().queue.size() == 1 && r.snap().queue.front().text == "queued two");
        const auto stored = r.stored_queue();
        CHECK(stored.size() == 1 && stored.front() == "queued two");
    }

    // Finding 2: the previous turn's delivered steer survives a failed open, in the session and the adapter.
    // (The steer lists are not in the stored snapshot; the copy that matters is the adapter's, which
    // feed_raw_chunk copies over the session's after every line: see the Claude block below.)
    {
        Rig r("/1280-lists", Harness::Mock);
        CHECK(r.mgr->submit_prompt("s", "first").is_ok());
        CHECK(r.mgr->steer_open_turn("s", "a steer", true).is_ok());
        CHECK(r.feed(pr1280::mock_done(1)).is_ok());
        CHECK(r.snap().open_turn == 0);
        CHECK(r.snap().delivered_steers.size() == 1);
        const std::uint64_t delivered = r.snap().delivered_steers.front();
        r.host.fail_writes = true;
        CHECK(r.mgr->submit_prompt("s", "second").is_ok());
        CHECK(r.snap().open_turn == 0 && r.snap().queue.size() == 1);
        CHECK(r.snap().delivered_steers.size() == 1 && r.snap().delivered_steers.front() == delivered);
        CHECK(r.mgr->adapter("s")->delivered_steers().size() == 1);
    }

    // Findings 1 and 2 together on Claude: a second result with a steer never acked closes the turn, refuses the
    // steer and requeues its text; the open of that requeued prompt fails. The text stays queued and the refused
    // steer stays recorded.
    {
        Rig r("/1280-claude-requeue", Harness::Claude);
        CHECK(r.mgr->submit_prompt("s", "first").is_ok());
        CHECK(r.mgr->steer_open_turn("s", "never acked", true, nullptr, 1500).is_ok());
        CHECK(r.feed(pr1280::kClaudeResult, 2000).is_ok());
        CHECK(r.snap().open_turn == 1);
        r.host.fail_writes = true;
        CHECK(!r.feed(pr1280::kClaudeResult, 2500).is_ok());
        CHECK(r.snap().open_turn == 0);
        CHECK(r.snap().queue.size() == 1 && r.snap().queue.front().text == "never acked");
        CHECK(r.snap().refused_steers.size() == 1);
        CHECK(r.mgr->adapter("s")->refused_steers().size() == 1);
        // A later line, here an ack for no steer, copies the adapter's lists over the session's: still there.
        CHECK(r.feed("{\"type\":\"command_lifecycle\",\"state\":\"started\",\"command_uuid\":\"none\"}\n", 3000)
                  .is_ok());
        CHECK(r.snap().refused_steers.size() == 1);
    }

    // Finding 3, write fails: no phantom steer. The caller is told it failed, so it is not pending, and the
    // adapter awaits no ack: the turn's result closes it at once (8e8641ec held Done for the ack timeout).
    {
        Rig r("/1280-phantom-write", Harness::Claude);
        CHECK(r.mgr->submit_prompt("s", "first").is_ok());
        r.host.fail_writes = true;
        CHECK(!r.mgr->steer_open_turn("s", "lost steer", true, nullptr, 1500).is_ok());
        CHECK(r.snap().pending_steers.empty());
        CHECK(r.snap().in_flight_steers.empty());
        CHECK(r.mgr->adapter("s")->in_flight_steers().empty());
        r.host.fail_writes = false;
        CHECK(r.feed(pr1280::kClaudeResult, 2000).is_ok());
        CHECK(r.snap().open_turn == 0);
        CHECK(r.snap().queue.empty());
    }

    // Finding 3, refused for size: text under the cap whose encoded line is over it (every quote escaped).
    {
        Rig r("/1280-phantom-size", Harness::Claude);
        CHECK(r.mgr->submit_prompt("s", "first").is_ok());
        const std::string quotes(max_write_line_bytes(Harness::Claude) / 2 + 1024u * 1024u, '"');
        CHECK(quotes.size() <= max_write_line_bytes(Harness::Claude));
        CHECK(!r.mgr->steer_open_turn("s", quotes, true, nullptr, 1500).is_ok());
        CHECK(r.snap().pending_steers.empty());
        CHECK(r.mgr->adapter("s")->in_flight_steers().empty());
        CHECK(r.feed(pr1280::kClaudeResult, 2000).is_ok());
        CHECK(r.snap().open_turn == 0);
        CHECK(r.snap().queue.empty());
    }

    std::printf("  PASS test_pr1280_failed_open_keeps_queue_steers_and_no_phantom\n");
}

void test_direct_queued_write_requires_evidence_to_retry() {
    constexpr const char* first = "first waiting prompt";
    constexpr const char* later = "second waiting prompt";
    for (const bool definitely_unwritten : {true, false}) {
        pr1280::Rig r("/direct-queued-write", Harness::Mock);
        CHECK(r.mgr->submit_prompt("s", "open a turn").is_ok());
        CHECK(r.mgr->submit_prompt("s", first).is_ok());
        CHECK(r.mgr->submit_prompt("s", later).is_ok());
        CHECK(r.snap().open_turn == 1 && r.snap().queue.size() == 2);
        const auto pid = r.mgr->driver_pid("s");
        CHECK(pid > 0);
        const int attempts = r.host.write_attempts;

        r.host.fail_writes = true;
        r.host.writes_definitely_unwritten = definitely_unwritten;
        const Status result = r.feed(pr1280::mock_done(1), 2000);
        CHECK(r.host.write_attempts == attempts + 1);
        CHECK(r.snap().open_turn == 0);
        const auto check_queue = [&](const SessionSnapshot& snap) {
            CHECK(snap.queue.size() == (definitely_unwritten ? 2u : 1u));
            CHECK(!snap.queue.empty() && snap.queue.front().text == (definitely_unwritten ? first : later));
            CHECK(!snap.queue.empty() && snap.queue.back().text == later);
        };
        check_queue(r.snap());
        st::Bytes raw;
        SessionSnapshot saved;
        CHECK(r.store->try_get_bytes(DriverSessionManager::kSessionKind, "s", raw));
        CHECK(decode_session_record(st::ByteSpan(raw), saved).is_ok());
        CHECK(saved.open_turn == 0);
        check_queue(saved);

        constexpr const char* uncertain = "Delivery could not be confirmed.";
        if (definitely_unwritten) {
            CHECK(!result.is_ok());
            CHECK(r.mgr->driver_pid("s") == pid && r.snap().driver_alive);
            CHECK(r.snap().last_error_message.find(uncertain) == std::string::npos);
        } else {
            CHECK(r.mgr->driver_pid("s") == -1 && !r.snap().driver_alive);
            CHECK(r.snap().last_error_message.find(uncertain) != std::string::npos);
            CHECK(saved.last_error_message.find(uncertain) != std::string::npos);
        }

        r.host.fail_writes = false;
        CHECK(r.mgr->admin_start("s", true, 2100).is_ok());
        CHECK(r.snap().open_turn != 0 && r.host.write_attempts == attempts + 2);
        CHECK(r.host.last->written.back().find(definitely_unwritten ? first : later) != std::string::npos);
        CHECK(r.host.last->written.back().find(definitely_unwritten ? later : first) == std::string::npos);
        if (definitely_unwritten) {
            CHECK(r.feed(pr1280::mock_done(r.snap().open_turn), 2200).is_ok());
            CHECK(r.host.write_attempts == attempts + 3);
            CHECK(r.host.last->written.back().find(later) != std::string::npos);
        }
        CHECK(r.snap().queue.empty());
    }
}

// The person writes to an idle AI whose driver has just died, before the server has looked. When none of it was written, the
// next driver takes it, once; when some of it may have been, it stands in the transcript with that said, and never goes again.
void test_a_prompt_to_a_driver_just_dead_is_kept() {
    constexpr const char* words = "written to a driver that is gone";
    for (const bool definitely_unwritten : {true, false}) {
        pr1280::Rig r("/just-dead", Harness::Mock);
        CHECK(r.mgr->submit_prompt("s", "open a turn").is_ok());
        CHECK(r.feed(pr1280::mock_done(1), 1000).is_ok());
        CHECK(r.snap().open_turn == 0 && r.snap().queue.empty());
        const auto shown = [&] {
            return std::count_if(r.snap().transcript.begin(), r.snap().transcript.end(),
                                 [&](const auto& entry) { return entry.text == words; });
        };
        const int attempts = r.host.write_attempts;
        r.host.last->ended = true;
        r.host.fail_writes = true;
        r.host.writes_definitely_unwritten = definitely_unwritten;
        std::uint64_t turn = 77;
        bool uncertain = false;
        const Status said = r.mgr->submit_prompt("s", words, &turn, false, 2000, std::nullopt, &uncertain);
        CHECK(r.host.write_attempts == attempts + 1 && r.snap().open_turn == 0);
        CHECK(said.is_ok() && uncertain == !definitely_unwritten);
        const std::deque<std::string> waits = definitely_unwritten ? std::deque<std::string>{words} : std::deque<std::string>{};
        CHECK(r.stored_queue() == waits);
        CHECK(pr1280::has_notice(r.snap(), "simulated EPIPE") == !definitely_unwritten);
        CHECK(shown() == 1);

        r.host.fail_writes = false;
        std::size_t given = 0;
        for (std::uint64_t now = 3000; now < 60000; now += 1000) {
            CHECK(r.mgr->poll_session("s", 0, now).is_ok());
            if (r.snap().open_turn != 0) CHECK(r.feed(pr1280::mock_done(r.snap().open_turn), now).is_ok());
        }
        for (const auto& line : r.host.written) given += line.find(words) != std::string::npos ? 1u : 0u;
        CHECK(given == (definitely_unwritten ? 1u : 0u));
        CHECK(shown() == 1 && r.snap().queue.empty());
    }
}

// Only the person's own prompt is kept so. Another AI's message, and an AI's own timer, stay their sender's when the driver
// takes none of it: no queue, no line, no turn, now or later; the bus gives them again.
void test_a_refused_message_is_not_kept() {
    enum class What { Mail, Timer, News };
    for (const What what : {What::Mail, What::Timer, What::News}) {
        for (const bool behind_a_setting : {false, true}) {
            pr1280::Rig r("/refused-message", behind_a_setting ? Harness::Claude : Harness::Mock);
            CHECK(r.mgr->submit_prompt("s", "open a turn").is_ok());
            CHECK(r.feed(behind_a_setting ? pr1280::kClaudeResult : pr1280::mock_done(1), 1000).is_ok());
            CHECK(r.snap().open_turn == 0);
            if (behind_a_setting) CHECK(r.mgr->set_model_or_effort("s", true, "opus").is_ok());
            const auto entries = r.snap().transcript.size();
            const auto written = r.host.written.size();
            r.host.fail_writes = true;
            std::uint64_t turn = 0;
            const Status said = what == What::News
                ? r.mgr->submit_prompt("s", "words", &turn, true, 2000)
                : r.mgr->submit_bus_prompt("s", "words", BusGive{7, 42, what == What::Mail}, &turn);
            CHECK(!said.is_ok() && turn == 0);
            const auto untouched = [&] {
                return r.snap().open_turn == 0 && r.snap().queue.empty() && r.snap().transcript.size() == entries &&
                       !r.snap().wake_pending && r.snap().held_wake.empty();
            };
            CHECK(untouched() && r.stored_queue().empty() && r.mgr->bus_given(7).attempt == 0);
            r.host.fail_writes = false;
            for (std::uint64_t now = 3000; now < 20000; now += 1000) CHECK(r.mgr->poll_session("s", 0, now).is_ok());
            CHECK(untouched() && r.host.written.size() == written);
        }
    }
}

void test_muse_waiting_steer_requires_a_recoverable_prompt_frame() {
    const TempDir tmp("muse-steer-frame");
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(fs, "muse-steer-frame", st::OpenOptions{}, store).is_ok());

    std::size_t steer_writes = 0;
    MockProcessHost host([&](std::string_view line) -> std::vector<std::string> {
        if (line.find("turn/steer") != std::string_view::npos) ++steer_writes;
        return {};
    });
    constexpr const char* sid = "muse-steer-frame";
    constexpr const char* vendor_sid = "muse-session";
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, sid, tmp.path.string(), mgr).is_ok());
    SessionConfig cfg;
    cfg.session_id = sid;
    cfg.ai_name = "ada";
    cfg.harness = Harness::Muse;
    cfg.binary = "/bin/muse";
    cfg.account_home = tmp.path.string();
    cfg.project_dir = tmp.path.string();
    cfg.include_project_tools = false;
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    open_vendor_session(*mgr, host, sid, vendor_sid, 1000);

    std::uint64_t turn = 0;
    CHECK(mgr->submit_prompt(sid, "begin a turn", &turn, false, 1100).is_ok());
    CHECK(turn != 0 && mgr->session(sid)->open_turn == turn);
    // Muse has not yet supplied a turn ID for steering. A short peer steer is accepted and still unwritten.
    CHECK(mgr->steer_bus_turn(sid, "small pending steer", BusGive{41, 1}).is_ok());
    CHECK(steer_writes == 0 && mgr->session(sid)->pending_steers.size() == 1);

    const std::size_t cap = max_write_line_bytes(Harness::Muse);
    // Six JSON bytes per control byte, twice in turn/start because Muse also sends displayText.
    const std::string text(cap / 12, '\x01');
    {
        HarnessAdapter wire(Harness::Muse);
        CHECK(wire.encode_steer(proto::kMaxInteger, turn, 2, vendor_sid, text).size() <= cap);
        CHECK(wire.encode_turn_start(proto::kMaxInteger, turn, vendor_sid, text).size() > cap);
    }

    // Acceptance would leave a steer the server could not recover as a queued prompt.
    CHECK(!mgr->steer_bus_turn(sid, text, BusGive{41, 2}).is_ok());
    CHECK(mgr->bus_given(41).attempt == 1);
    CHECK(steer_writes == 0 && mgr->session(sid)->pending_steers.size() == 1);
    CHECK(mgr->session(sid)->pending_steers.front().text == "small pending steer");
}

void test_sigpipe_on_exited_driver_does_not_kill_server_c3() {
#if !defined(_WIN32)
    auto host = make_posix_process_host();
    HarnessLaunchSpec spec;
    spec.argv = {"/usr/bin/true"};
    if (::access("/usr/bin/true", X_OK) != 0) {
        spec.argv = {"/bin/true"};
    }
    std::unique_ptr<ProcessHandle> proc;
    CHECK(host->spawn(spec, {}, proc).is_ok());
    // stdout EOF is not the stdin read end closing. Exit is. WNOHANG so a
    // child that never exits cannot sit here; si_pid == 0 means not yet.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    siginfo_t info{};
    int observed = -1;
    while (std::chrono::steady_clock::now() < deadline) {
        info = {};
        observed = ::waitid(P_PID, static_cast<id_t>(proc->pid()), &info, WEXITED | WNOHANG | WNOWAIT);
        if (observed < 0 && errno == EINTR) continue;
        if (observed == 0 && info.si_pid != 0) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(observed == 0);
    CHECK(info.si_pid != 0);
    CHECK(proc->poll_exit().exited);
    // The first write to the dead child's stdin fails before a byte can cross the pipe.
    // The failed write also closes the parent descriptor, so a second line is known unwritten too.
    const ProcessWriteResult broken = proc->write_line_with_evidence(R"({"kind":"prompt","text":"after-exit"})");
    CHECK(broken.status.code() == Status::Code::Failed && broken.definitely_unwritten);
    CHECK(broken.status.message().find("EPIPE") != std::string::npos);
    const ProcessWriteResult closed = proc->write_line_with_evidence(R"({"kind":"prompt","text":"after-close"})");
    CHECK(closed.status.code() == Status::Code::Failed && closed.definitely_unwritten);
    std::printf("  PASS test_sigpipe_on_exited_driver_does_not_kill_server_c3\n");
#endif
}


void test_dead_pipe_start_and_preempt_propagate_failed() {
    const TempDir tmp("deadpipe");
    class DeadPipeHandle final : public ProcessHandle {
    public:
        explicit DeadPipeHandle(int fail_after) : fail_after_(fail_after) {}
        Status write_line(std::string_view) override {
            if (writes_++ >= fail_after_) return Status::failed("simulated EPIPE");
            return Status::ok();
        }
        Status close_stdin() override { return Status::ok(); }
        Status read_lines(int, std::vector<std::string>& lines, bool& eof) override {
            lines = std::move(stdout_lines);
            stdout_lines.clear();
            eof = false;
            return Status::ok();
        }
        ProcessExit poll_exit() override { return ProcessExit{}; }
        Status terminate(bool) override { return Status::ok(); }
        std::int64_t pid() const override { return 4242; }
        std::vector<std::string> stdout_lines;  // what the harness says next (the session open's answer)
    private:
        int fail_after_ = 0;
        int writes_ = 0;
    };
    class DeadPipeHost final : public ProcessHost {
    public:
        explicit DeadPipeHost(int fail_after) : fail_after_(fail_after) {}
        DeadPipeHandle* last = nullptr;
        Status spawn(const HarnessLaunchSpec&, const std::vector<int>&,
                     std::unique_ptr<ProcessHandle>& out) override {
            auto h = std::make_unique<DeadPipeHandle>(fail_after_);
            last = h.get();
            out = std::move(h);
            return Status::ok();
        }
    private:
        int fail_after_ = 0;
    };

    // (a) encode_initialize write fails -> start_driver MUST return Failed (not ok).
    {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "dp1", st::OpenOptions{}, store).is_ok());
        DeadPipeHost host(0);
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "srv1", "/srv", mgr).is_ok());
        SessionConfig cfg;
        cfg.session_id = "dp-init";
        cfg.ai_name = "emma";
        cfg.harness = Harness::Antigravity;
        cfg.binary = "/bin/mock-agy";
        cfg.account_home = tmp.path.string();
        cfg.project_dir = tmp.path.string();
        cfg.include_project_tools = false;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        const Status ss = mgr->start_driver("dp-init");
        CHECK(ss.code() == st::Status::Code::Failed && ss.message().find("simulated EPIPE") != std::string::npos);
    }

    // (b) encode_session_open write fails (2nd write) -> start_driver MUST return Failed.
    {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "dp2", st::OpenOptions{}, store).is_ok());
        DeadPipeHost host(1);
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "srv1", "/srv", mgr).is_ok());
        SessionConfig cfg;
        cfg.session_id = "dp-open";
        cfg.ai_name = "emma";
        cfg.harness = Harness::Antigravity;
        cfg.binary = "/bin/mock-agy";
        cfg.account_home = tmp.path.string();
        cfg.project_dir = tmp.path.string();
        cfg.include_project_tools = false;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        const Status ss = mgr->start_driver("dp-open");
        CHECK(ss.code() == st::Status::Code::Failed && ss.message().find("simulated EPIPE") != std::string::npos);
    }

    // (c) person-preempt stop_line write fails -> steer MUST return Failed.
    {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "dp3", st::OpenOptions{}, store).is_ok());
        DeadPipeHost host(3); // 0: init, 1: session_open, 2: turn_start, 3: stop_line fails!
        DriverFaultToggles faults;
        faults.send_cancel_on_person_preempt = true;
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "srv1", "/srv", mgr, faults).is_ok());
        SessionConfig cfg;
        cfg.session_id = "dp-preempt";
        cfg.ai_name = "emma";
        cfg.harness = Harness::Antigravity;
        cfg.binary = "/bin/mock-agy";
        cfg.account_home = tmp.path.string();
        cfg.project_dir = tmp.path.string();
        cfg.include_project_tools = false;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        // The session opens before any turn is written (row 2.3).
        CHECK(mgr->start_driver("dp-preempt").is_ok());
        host.last->stdout_lines.push_back(R"({"jsonrpc":"2.0","id":2,"result":{"sessionId":"dp-root"}})");
        CHECK(mgr->poll_session("dp-preempt", 0, 1).is_ok());
        CHECK(mgr->submit_prompt("dp-preempt", "start work", nullptr, false).is_ok());
        CHECK(mgr->begin_mcp_wait("dp-preempt", "", "nexus_bus_status").is_ok());
        const Status st_steer = mgr->steer_open_turn("dp-preempt", "stop now", /*person=*/true);
        CHECK(st_steer.code() == st::Status::Code::Failed && st_steer.message().find("simulated EPIPE") != std::string::npos);
    }
    std::printf("  [ok] dead_pipe_start_and_preempt_propagate_failed\n");
}

void test_stdout_framing_oversized_and_unparseable_preserves_done() {
    std::printf("  [drivers] test_stdout_framing_oversized_and_unparseable_preserves_done\n");
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(fs, "/mem/drivers-h6", st::OpenOptions{}, store).is_ok());

    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "guid-h6", "/mem/home", mgr).is_ok());

    // 1. An over-limit line followed by Done in the same chunk: the lines after it in that chunk are read first, so
    //    the Done closes the turn and the over-limit line, with no turn open by then, is only logged.
    SessionConfig mcfg;
    mcfg.session_id = "s-h6-mock";
    mcfg.ai_name = "emma";
    mcfg.harness = Harness::Mock;
    mcfg.binary = "/bin/mock";
    CHECK(mgr->create_or_update_session(mcfg).is_ok());
    CHECK(mgr->submit_prompt("s-h6-mock", "turn 1", nullptr, false).is_ok());
    CHECK(mgr->session("s-h6-mock")->open_turn == 1);

    proto::LineReader reader(128);
    proto::Done d1;
    d1.turn = 1;
    d1.outcome = proto::Outcome::Ok;
    const std::string chunk1 = std::string(256, 'A') + "\n" + proto::encode_driver_message(d1) + "\n";
    CHECK(mgr->feed_raw_chunk("s-h6-mock", reader, chunk1, 1000ULL).is_ok());
    CHECK(mgr->session("s-h6-mock")->open_turn == 0);
    CHECK(reader.buffered_bytes() == 0);

    // Split-chunk over-limit line with turn 2 open (row 1.15, as v1): chunk A passes the limit with no newline, so
    // the turn is ended with v1's sentence and the driver stopped then and there; chunk B's rest of the line is
    // dropped unread, and the poll that reaps the stopped driver closes the turn. Never a turn left open.
    CHECK(mgr->submit_prompt("s-h6-mock", "turn 2", nullptr, false).is_ok());
    CHECK(mgr->session("s-h6-mock")->open_turn == 2);
    CHECK(mgr->feed_raw_chunk("s-h6-mock", reader, std::string(200, 'B'), 1100ULL).is_ok());
    CHECK(reader.discarding() && reader.buffered_bytes() == 0);
    CHECK(mgr->feed_raw_chunk("s-h6-mock", reader, std::string(100, 'C') + "\n", 1200ULL).is_ok());
    CHECK(mgr->poll_session("s-h6-mock", 0, 1250ULL).is_ok());
    {
        const auto* snap = mgr->session("s-h6-mock");
        CHECK(snap != nullptr && snap->open_turn == 0 && !snap->driver_alive);
        CHECK(snap != nullptr && snap->last_error_code == "driver_turn_failed");
        CHECK(snap != nullptr &&
              snap->last_error_message == "The harness sent an RPC line longer than the 128 bytes nexus reads.");
    }

    // 2a. Unparseable line followed by Done in poll_session (Mock / nexus protocol).
    CHECK(mgr->submit_prompt("s-h6-mock", "turn 3", nullptr, false).is_ok());
    CHECK(mgr->session("s-h6-mock")->open_turn == 3);
    proto::Done d3;
    d3.turn = 3;
    d3.outcome = proto::Outcome::Ok;
    host.enqueue_stdout_all("{not valid json!!!");
    host.enqueue_stdout_all(proto::encode_driver_message(d3));
    CHECK(mgr->poll_session("s-h6-mock", 0, 1300ULL).is_ok());
    CHECK(mgr->session("s-h6-mock")->open_turn == 0);

    // 2b. Unparseable garbage followed by Claude result (Done) in the same chunk. Row 2.18, as v1's Rpc.read: the line
    //     that is not JSON ends the turn with v1's sentence and stops the driver, and the result after it is not
    //     applied; the poll that reaps the driver closes the turn.
    SessionConfig ccfg;
    ccfg.session_id = "s-h6-claude";
    ccfg.ai_name = "rowan";
    ccfg.harness = Harness::Claude;
    ccfg.binary = "/bin/claude";
    CHECK(mgr->create_or_update_session(ccfg).is_ok());
    CHECK(mgr->submit_prompt("s-h6-claude", "claude turn 1", nullptr, false).is_ok());
    CHECK(mgr->session("s-h6-claude")->open_turn == 1);

    proto::LineReader claude_reader(4096);
    const std::string claude_chunk =
        "{unparseable vendor garbage\n"
        "{\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false,\"result\":\"done\"}\n";
    CHECK(mgr->feed_raw_chunk("s-h6-claude", claude_reader, claude_chunk, 2000ULL).is_ok());
    {
        const auto* snap = mgr->session("s-h6-claude");
        CHECK(snap->open_turn == 1);  // not closed by the result: it came after the line that ended the turn
        CHECK(snap->last_error_code == "driver_turn_failed");
        CHECK(snap->last_error_message == "The harness sent an RPC line that is not JSON.");
    }
    CHECK(mgr->poll_session("s-h6-claude", 0, 2050ULL).is_ok());
    CHECK(mgr->session("s-h6-claude")->open_turn == 0);
    CHECK(mgr->session("s-h6-claude")->return_owed == 1);

    // 3. Row 1.15: a Claude `result` line over 1 MiB is no longer cut: the vendor reader takes 64 MiB, so the
    //    1.1 MiB result is read whole and ends the turn as any result does, with no error notice.
    CHECK(mgr->submit_prompt("s-h6-claude", "claude turn 2 (huge result)", nullptr, false).is_ok());
    CHECK(mgr->session("s-h6-claude")->open_turn == 2);
    {
        proto::LineReader big_reader(proto::kMaxVendorLineBytes);
        const std::string huge_result =
            std::string("{\"type\":\"result\",\"subtype\":\"success\",\"result\":\"") +
            std::string(1100u * 1024u, 'R') + "\"}\n";
        CHECK(mgr->feed_raw_chunk("s-h6-claude", big_reader, huge_result, 2100ULL).is_ok());
        const auto* snap = mgr->session("s-h6-claude");
        CHECK(snap != nullptr && snap->open_turn == 0);
        CHECK(big_reader.dropped_oversized_lines() == 0);
        for (const auto& item : snap->transcript) {
            CHECK(!(item.kind == SessionSnapshot::TranscriptItem::Kind::Notice &&
                    item.text.find("nexus reads") != std::string::npos));
        }
    }

    // 4. Never wedge open_turn forever (the base's rule, at the new limit): a Claude `result` line over 64 MiB with
    //    no line after it ends the turn with v1's sentence and stops the driver; the poll that reaps it closes the
    //    turn. Its 1 MiB pieces come through the reader seam; the reader never holds more than the limit.
    CHECK(mgr->submit_prompt("s-h6-claude", "claude turn 3 (result over 64 MiB)", nullptr, false).is_ok());
    CHECK(mgr->session("s-h6-claude")->open_turn == 3);
    {
        proto::LineReader big_reader(proto::kMaxVendorLineBytes);
        const std::string piece(std::size_t{1} << 20, 'R');
        CHECK(mgr->feed_raw_chunk("s-h6-claude", big_reader,
                                  "{\"type\":\"result\",\"subtype\":\"success\",\"result\":\"", 2200ULL).is_ok());
        std::uint64_t now = 2200;
        for (std::size_t i = 0; i < (proto::kMaxVendorLineBytes >> 20) + 1; ++i) {
            CHECK(mgr->feed_raw_chunk("s-h6-claude", big_reader, piece, ++now).is_ok());
            CHECK(big_reader.buffered_bytes() <= proto::kMaxVendorLineBytes);
        }
        CHECK(big_reader.dropped_oversized_lines() == 1);
        bool noticed = false;
        for (const auto& item : mgr->session("s-h6-claude")->transcript) {
            if (item.kind == SessionSnapshot::TranscriptItem::Kind::Notice && item.turn == 3 &&
                item.text == "The harness sent an RPC line longer than the 67108864 bytes nexus reads.")
                noticed = true;
        }
        CHECK(noticed);
        CHECK(mgr->poll_session("s-h6-claude", 0, ++now).is_ok());
        const auto* snap = mgr->session("s-h6-claude");
        CHECK(snap != nullptr && snap->open_turn == 0);
        CHECK(snap != nullptr && !snap->driver_alive);
        CHECK(snap != nullptr && snap->last_error_code == "driver_turn_failed");
        CHECK(snap != nullptr && snap->last_error_message == "The harness sent an RPC line longer than the 67108864 bytes nexus reads.");
    }
}


// Row 1.15: the vendor reader's limit is v1's RPC_LINE_LIMIT (64 MiB, drivers/rpc/nexus_rpc/driver.py:109). A line
// just under it, and one at it, is delivered whole although it came in 4,096 reads; a line one byte past it is
// recorded the moment it passes (before its newline), with the bytes read and its first bytes, is not held, and the
// next line is delivered. Nothing near the limit is allocated up front, growth stops at the limit, and a long line's
// buffer is given back after it.
void test_vendor_line_cap_64mib_reader() {
    std::printf("  [drivers] test_vendor_line_cap_64mib_reader\n");
    constexpr std::size_t kMax = proto::kMaxVendorLineBytes;
    static_assert(kMax == (std::size_t{64} << 20), "v1 RPC_LINE_LIMIT is 64 MiB");
    const std::string chunk(16384, 'a');
    const std::size_t full_chunks = kMax / chunk.size();
    CHECK(full_chunks * chunk.size() == kMax);

    proto::LineReader r(kMax);
    CHECK(r.max_line_bytes() == kMax);
    // Capacities are checked with a little slack: a standard library may round an allocation up.
    constexpr std::size_t kSlack = 64;
    CHECK(r.buffer_capacity() <= proto::LineReader::kInitialBytes + kSlack);

    std::vector<std::size_t> sizes;
    std::vector<std::string> small;
    bool long_lines_all_a = true;
    auto on_line = [&](std::string_view line) {
        sizes.push_back(line.size());
        if (line.size() < 1024) small.emplace_back(line);
        else if (line.find_first_not_of('a') != std::string_view::npos) long_lines_all_a = false;
        return Status::ok();
    };

    // 1. Just under the limit (64 MiB - 1 bytes), in 4,096 reads, then its newline.
    for (std::size_t i = 0; i + 1 < full_chunks; ++i) CHECK(r.scan(chunk, on_line).is_ok());
    CHECK(r.scan(std::string_view(chunk).substr(1), on_line).is_ok());
    CHECK(sizes.empty());
    CHECK(r.buffered_bytes() == kMax - 1);
    CHECK(r.buffer_capacity() <= kMax + kSlack);
    CHECK(r.scan("\n", on_line).is_ok());
    CHECK(sizes.size() == 1 && sizes[0] == kMax - 1);
    CHECK(long_lines_all_a);
    CHECK(r.buffered_bytes() == 0);
    CHECK(r.buffer_capacity() <= proto::LineReader::kKeepBytes);

    // 2. Exactly at the limit: still delivered whole.
    for (std::size_t i = 0; i < full_chunks; ++i) CHECK(r.scan(chunk, on_line).is_ok());
    CHECK(r.buffered_bytes() == kMax && !r.discarding());
    CHECK(r.buffer_capacity() <= kMax + kSlack);
    CHECK(r.scan("\n", on_line).is_ok());
    CHECK(sizes.size() == 2 && sizes[1] == kMax);
    CHECK(long_lines_all_a);
    CHECK(r.dropped_oversized_lines() == 0);

    // 3. One byte past it: recorded at once, with no newline yet; no longer held; the rest of it dropped unread and
    //    recorded no second time; the next line delivered.
    for (std::size_t i = 0; i < full_chunks; ++i) CHECK(r.scan(chunk, on_line).is_ok());
    std::vector<proto::OversizedLine> over;
    r.take_oversized(over);
    CHECK(over.empty());
    CHECK(r.scan("b", on_line).is_ok());
    CHECK(r.discarding());
    CHECK(r.buffered_bytes() == 0);
    CHECK(r.buffer_capacity() <= proto::LineReader::kKeepBytes);
    r.take_oversized(over);
    CHECK(over.size() == 1);
    CHECK(!over.empty() && over[0].bytes == kMax + 1);
    CHECK(!over.empty() && over[0].head == std::string(proto::kOversizedRedactBytes, 'a'));
    for (int i = 0; i < 64; ++i) CHECK(r.scan(chunk, on_line).is_ok());
    CHECK(r.buffered_bytes() == 0);
    CHECK(r.buffer_capacity() <= proto::LineReader::kKeepBytes);
    CHECK(sizes.size() == 2);
    CHECK(r.scan("\n{\"next\":1}\n", on_line).is_ok());
    CHECK(!r.discarding());
    CHECK(sizes.size() == 3 && small.size() == 1 && small[0] == "{\"next\":1}");
    CHECK(r.dropped_oversized_lines() == 1);
    over.clear();
    r.take_oversized(over);
    CHECK(over.empty());
    std::printf("  PASS test_vendor_line_cap_64mib_reader\n");
}

// Row 1.15, the reader's rule at a small limit: a line split across one-byte reads, a line at the limit, and an
// over-limit line that ends in the chunk it started in, in a later one, or never (recorded when it passes the limit,
// newline or not), each followed by a line that is delivered.
void test_vendor_line_cap_split_reads_and_skips() {
    std::printf("  [drivers] test_vendor_line_cap_split_reads_and_skips\n");
    proto::LineReader r(16);
    std::vector<std::string> got;
    auto on_line = [&](std::string_view line) {
        got.emplace_back(line);
        return Status::ok();
    };
    const std::string split = "{\"split\":12345}";
    for (char c : split) CHECK(r.scan(std::string_view(&c, 1), on_line).is_ok());
    CHECK(got.empty() && r.buffered_bytes() == split.size());
    CHECK(r.scan("\r", on_line).is_ok() && r.scan("\n", on_line).is_ok());
    CHECK(got.size() == 1 && got[0] == split);

    CHECK(r.scan("0123456789ABCDEF\n", on_line).is_ok());
    CHECK(got.size() == 2 && got[1] == "0123456789ABCDEF");

    // Over the limit and ended inside one chunk.
    CHECK(r.scan("0123456789ABCDEFG\nok\n", on_line).is_ok());
    CHECK(got.size() == 3 && got[2] == "ok");
    // Over the limit across chunks: the head is the held part then the chunk's.
    CHECK(r.scan("0123456789", on_line).is_ok());
    CHECK(r.scan("ABCDEFG\nok2\n", on_line).is_ok());
    CHECK(got.size() == 4 && got[3] == "ok2");
    // Over the limit with no newline in the chunk that passes it: recorded then, before any newline.
    CHECK(r.scan("0123456789ABCDEFGHIJ", on_line).is_ok());
    CHECK(r.discarding() && r.buffered_bytes() == 0);
    std::vector<proto::OversizedLine> skipped;
    r.take_oversized(skipped);
    CHECK(skipped.size() == 3);
    if (skipped.size() == 3) {
        CHECK(skipped[0].bytes == 17 && skipped[0].head == "0123456789ABCDEFG");
        CHECK(skipped[1].bytes == 17 && skipped[1].head == "0123456789ABCDEFG");
        CHECK(skipped[2].bytes == 20 && skipped[2].head == "0123456789ABCDEFGHIJ");
    }
    // Its rest, many reads of it, is dropped and not recorded again; the line after its newline is delivered.
    for (int i = 0; i < 100; ++i) CHECK(r.scan("zzzz", on_line).is_ok());
    CHECK(r.buffered_bytes() == 0);
    CHECK(r.scan("\nok3\n", on_line).is_ok());
    CHECK(got.size() == 5 && got[4] == "ok3");
    skipped.clear();
    r.take_oversized(skipped);
    CHECK(skipped.empty());

    // Records kept between takes are bounded; the count is not.
    for (std::size_t i = 0; i < proto::LineReader::kMaxOversizedRecords + 6; ++i)
        CHECK(r.scan(std::string(20, 'x') + "\n", on_line).is_ok());
    CHECK(r.dropped_oversized_lines() == 3 + proto::LineReader::kMaxOversizedRecords + 6);
    skipped.clear();
    r.take_oversized(skipped);
    CHECK(skipped.size() == proto::LineReader::kMaxOversizedRecords);
    CHECK(got.size() == 5);
    std::printf("  PASS test_vendor_line_cap_split_reads_and_skips\n");
}

// Row 1.15 through the mock process seam (poll_session, the path a real driver takes), as v1 (Rpc.read in driver.py): a
// Claude stdout line that passes 64 MiB, written in 1 MiB pieces with no newline ever, is logged on the poll whose
// read passes the limit, with the harness, the bytes read of it and its first bytes; the open turn gets v1's
// sentence and the driver is stopped; the next poll reaps it and closes the turn as for a driver that dies mid-turn
// (return owed, driver down), and no new driver is started by itself. Through the reader seam (feed_raw_chunk), with
// no turn open, the same line is only logged (redacted, control bytes shown as '.') and the driver goes on.
void test_vendor_line_over_cap_ends_turn_and_stops_driver() {
    std::printf("  [drivers] test_vendor_line_over_cap_ends_turn_and_stops_driver\n");
    const std::string v1_sentence = "The harness sent an RPC line longer than the 67108864 bytes nexus reads.";
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(fs, "/mem/line-cap", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "guid-line-cap", "/mem/home", mgr).is_ok());
    std::vector<std::string> log;
    mgr->set_driver_log([&](std::string_view line) { log.emplace_back(line); });

    SessionConfig cfg;
    cfg.session_id = "s-cap";
    cfg.ai_name = "rowan";
    cfg.harness = Harness::Claude;
    cfg.binary = "/bin/claude";
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    CHECK(mgr->submit_prompt("s-cap", "read the big file", nullptr, false).is_ok());
    CHECK(mgr->session("s-cap")->open_turn == 1);
    CHECK(host.spawned_specs().size() == 1);

    const std::string head =
        R"({"type":"user","message":{"role":"user","content":[{"type":"tool_result","tool_use_id":"t1","content":")";
    const std::string piece(std::size_t{1} << 20, 'x');
    host.enqueue_stdout_bytes_all(
        R"({"type":"assistant","parent_tool_use_id":null,"message":{"id":"m-before","content":[{"type":"text","text":"reading it now"}]}})"
        "\n" + head);
    std::uint64_t now = 1000;
    const std::size_t to_limit = proto::kMaxVendorLineBytes >> 20;  // 64 pieces: the 64th passes the limit
    for (std::size_t i = 0; i + 1 < to_limit; ++i) {
        host.enqueue_stdout_bytes_all(piece);
        CHECK(mgr->poll_session("s-cap", 0, ++now).is_ok());
    }
    CHECK(log.empty());
    CHECK(mgr->session("s-cap")->open_turn == 1 && mgr->session("s-cap")->driver_alive);
    host.enqueue_stdout_bytes_all(piece);
    CHECK(mgr->poll_session("s-cap", 0, ++now).is_ok());
    CHECK(log.size() == 1);
    if (log.size() == 1) {
        const std::size_t read_of_it = head.size() + to_limit * piece.size();
        CHECK(log[0].find("nexus drivers[s-cap]: a claude stdout line passed the " +
                          std::to_string(proto::kMaxVendorLineBytes) + "-byte limit (" + std::to_string(read_of_it) +
                          " bytes of it read); turn 1 is ended and the driver stopped. It began: " +
                          head.substr(0, proto::kOversizedHeadBytes)) == 0);
        CHECK(log[0].find("xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx") == std::string::npos);
    }
    {
        const auto* snap = mgr->session("s-cap");
        bool saw_before = false;
        bool noticed = false;
        for (const auto& item : snap->transcript) {
            if (item.kind == SessionSnapshot::TranscriptItem::Kind::AiText &&
                item.text.find("reading it now") != std::string::npos)
                saw_before = true;
            if (item.kind == SessionSnapshot::TranscriptItem::Kind::Notice && item.turn == 1 &&
                item.text == v1_sentence)
                noticed = true;
        }
        CHECK(saw_before);
        CHECK(noticed);
        CHECK(snap->last_error_code == "driver_turn_failed");
        CHECK(snap->last_error_message == v1_sentence);
    }
    // More of the same line, still no newline: dropped, never logged again, while the driver is reaped.
    host.enqueue_stdout_bytes_all(piece);
    CHECK(mgr->poll_session("s-cap", 0, ++now).is_ok());
    {
        const auto* snap = mgr->session("s-cap");
        CHECK(snap->open_turn == 0);
        CHECK(!snap->driver_alive);
        CHECK(snap->driver_down);
        CHECK(snap->return_owed == 1);
        CHECK(snap->last_error_code == "driver_turn_failed");
        CHECK(snap->last_error_message == v1_sentence);
    }
    CHECK(log.size() == 1);
    CHECK(host.spawned_specs().size() == 1);

    // The reader seam, no turn open: logged only, and the driver goes on.
    log.clear();
    SessionConfig mcfg;
    mcfg.session_id = "s-cap-mock";
    mcfg.ai_name = "emma";
    mcfg.harness = Harness::Mock;
    mcfg.binary = "/bin/mock";
    CHECK(mgr->create_or_update_session(mcfg).is_ok());
    CHECK(mgr->start_driver("s-cap-mock").is_ok());
    CHECK(mgr->session("s-cap-mock")->open_turn == 0 && mgr->session("s-cap-mock")->driver_alive);
    proto::LineReader reader(64);
    const std::string planted = "sk-ant-api03-" + std::string(40, 'Q') + "\t" + std::string(60, 'y');
    CHECK(mgr->feed_raw_chunk("s-cap-mock", reader, planted.substr(0, 30), ++now).is_ok());
    CHECK(log.empty());
    CHECK(mgr->feed_raw_chunk("s-cap-mock", reader, planted.substr(30) + "\n", ++now).is_ok());
    CHECK(log.size() == 1);
    if (log.size() == 1) {
        CHECK(log[0].find("a mock stdout line passed the 64-byte limit (" + std::to_string(planted.size()) +
                          " bytes of it read); no turn is open, so nothing else is done.") != std::string::npos);
        CHECK(log[0].find("sk-ant-") == std::string::npos);
        CHECK(log[0].find("QQQQQQQQ") == std::string::npos);
        CHECK(log[0].find('\t') == std::string::npos);
    }
    CHECK(mgr->poll_session("s-cap-mock", 0, ++now).is_ok());
    CHECK(mgr->session("s-cap-mock")->driver_alive);
    CHECK(mgr->submit_prompt("s-cap-mock", "turn after the logged line", nullptr, false).is_ok());
    CHECK(mgr->session("s-cap-mock")->open_turn != 0);
    std::printf("  PASS test_vendor_line_over_cap_ends_turn_and_stops_driver\n");
}

// Row 1.15, the cases around the turn rule, through poll_session with the mock drivers' line limit at 64 bytes:
//  - B1: an over-limit line, then turn 1's Done, in one read, with a prompt queued. The Done closes turn 1 and the
//    queue opens turn 2 in the same poll; the over-limit line was written before turn 2's prompt, so it is only
//    logged: turn 2 stays open, its driver alive, and it gets no failure notice.
//  - F1: once the manager has stopped a driver for an over-limit line, nothing it wrote after is applied: the text
//    and the Done already in the pipe when the kill lands are dropped, and the reap closes the turn as failed with
//    its return owed, as v1 reads nothing after that line.
//  - No turn open: logged only, the driver goes on.
//  - The driver already stopping (its stdout closed) or restarting (a /restart waiting for the open turn): logged
//    only; the stop or restart already under way ends the turn its own way, not with v1's sentence.
void test_vendor_line_over_cap_turn_rule_edges() {
    std::printf("  [drivers] test_vendor_line_over_cap_turn_rule_edges\n");
    const std::string sentence64 = "The harness sent an RPC line longer than the 64 bytes nexus reads.";
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(fs, "/mem/line-cap-edges", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    host.set_stdout_line_limit(64);
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "guid-line-cap-edges", "/mem/home", mgr).is_ok());
    std::vector<std::string> log;
    mgr->set_driver_log([&](std::string_view line) { log.emplace_back(line); });
    auto mock_cfg = [](const char* sid) {
        SessionConfig c;
        c.session_id = sid;
        c.ai_name = "emma";
        c.harness = Harness::Mock;
        c.binary = "/bin/mock";
        return c;
    };
    auto done = [](std::uint64_t turn) {
        proto::Done d;
        d.turn = turn;
        d.outcome = proto::Outcome::Ok;
        return proto::encode_driver_message(d);
    };
    auto noticed = [&](const char* sid, const std::string& text) {
        for (const auto& item : mgr->session(sid)->transcript) {
            if (item.kind == SessionSnapshot::TranscriptItem::Kind::Notice && item.text.find(text) != std::string::npos)
                return true;
        }
        return false;
    };
    std::uint64_t now = 1000;

    // B1.
    CHECK(mgr->create_or_update_session(mock_cfg("s-b1")).is_ok());
    CHECK(mgr->submit_prompt("s-b1", "turn 1", nullptr, false).is_ok());
    CHECK(mgr->submit_prompt("s-b1", "queued behind turn 1", nullptr, false).is_ok());
    CHECK(mgr->session("s-b1")->open_turn == 1 && mgr->session("s-b1")->queue.size() == 1);
    const std::size_t spawned_b1 = host.spawned_specs().size();
    host.enqueue_stdout_bytes_all(std::string(65, 'x') + "\n" + done(1) + "\n");
    CHECK(mgr->poll_session("s-b1", 0, ++now).is_ok());
    {
        const auto* snap = mgr->session("s-b1");
        CHECK(snap->open_turn == 2);
        CHECK(snap->queue.empty());
        CHECK(snap->driver_alive);
        CHECK(!noticed("s-b1", "nexus reads"));
        CHECK(snap->last_error_message != sentence64);
    }
    CHECK(host.spawned_specs().size() == spawned_b1);
    CHECK(log.size() == 1);
    if (log.size() == 1) {
        CHECK(log[0].find("a mock stdout line passed the 64-byte limit (65 bytes of it read); turn 1, open when it "
                          "was read, has already ended, so nothing else is done.") != std::string::npos);
    }
    CHECK(mgr->poll_session("s-b1", 0, ++now).is_ok());
    CHECK(mgr->session("s-b1")->open_turn == 2 && mgr->session("s-b1")->driver_alive);
    host.enqueue_stdout_all(done(2));
    CHECK(mgr->poll_session("s-b1", 0, ++now).is_ok());
    CHECK(mgr->session("s-b1")->open_turn == 0);

    // F1.
    log.clear();
    CHECK(mgr->create_or_update_session(mock_cfg("s-f1")).is_ok());
    CHECK(mgr->submit_prompt("s-f1", "turn 1", nullptr, false).is_ok());
    CHECK(mgr->session("s-f1")->open_turn == 1);
    host.enqueue_stdout_bytes_all(std::string(65, 'y'));  // passes the limit; no newline yet
    CHECK(mgr->poll_session("s-f1", 0, ++now).is_ok());
    CHECK(log.size() == 1);
    CHECK(noticed("s-f1", sentence64));
    CHECK(mgr->session("s-f1")->open_turn == 1);  // closed by the reap
    {
        proto::Text late;
        late.turn = 1;
        late.delta = "written after the long line";
        host.enqueue_stdout_bytes_all("yyy\n" + proto::encode_driver_message(late) + "\n" + done(1) + "\n");
    }
    CHECK(mgr->poll_session("s-f1", 0, ++now).is_ok());
    {
        const auto* snap = mgr->session("s-f1");
        CHECK(snap->open_turn == 0);
        CHECK(!snap->driver_alive);
        CHECK(snap->return_owed == 1);
        CHECK(snap->last_error_code == "driver_turn_failed");
        CHECK(snap->last_error_message == sentence64);
        for (const auto& item : snap->transcript) {
            CHECK(item.text.find("written after the long line") == std::string::npos);
        }
    }
    CHECK(log.size() == 1);

    // No turn open.
    log.clear();
    CHECK(mgr->create_or_update_session(mock_cfg("s-idle")).is_ok());
    CHECK(mgr->start_driver("s-idle").is_ok());
    host.enqueue_stdout_bytes_all(std::string(100, 'z') + "\n");
    CHECK(mgr->poll_session("s-idle", 0, ++now).is_ok());
    CHECK(log.size() == 1);
    if (log.size() == 1) {
        CHECK(log[0].find("a mock stdout line passed the 64-byte limit (100 bytes of it read); no turn is open, so "
                          "nothing else is done.") != std::string::npos);
    }
    CHECK(mgr->session("s-idle")->driver_alive);
    CHECK(mgr->submit_prompt("s-idle", "turn after the logged line", nullptr, false).is_ok());
    CHECK(mgr->session("s-idle")->open_turn == 1);

    // Already stopping: its stdout closed, the exit not seen yet.
    log.clear();
    CHECK(mgr->create_or_update_session(mock_cfg("s-closing")).is_ok());
    CHECK(mgr->submit_prompt("s-closing", "turn 1", nullptr, false).is_ok());
    host.close_stdout_all();
    CHECK(mgr->poll_session("s-closing", 0, ++now).is_ok());
    host.enqueue_stdout_bytes_all(std::string(70, 'c') + "\n");
    CHECK(mgr->poll_session("s-closing", 0, ++now).is_ok());
    CHECK(log.size() == 1);
    if (log.size() == 1) CHECK(log[0].find("the driver is already stopping") != std::string::npos);
    CHECK(!noticed("s-closing", "nexus reads"));
    // Row 2.18: pinned by the state it ends in too. The line did not end the turn; the reap of the driver whose
    // stdout closed does, as a driver exit with its return owed, never with v1's over-limit sentence.
    CHECK(mgr->session("s-closing")->open_turn == 1);
    host.exit_all(0);
    CHECK(mgr->poll_session("s-closing", 0, now += 1000).is_ok());
    CHECK(mgr->session("s-closing")->open_turn == 0);
    CHECK(mgr->session("s-closing")->return_owed == 1);
    CHECK(mgr->session("s-closing")->last_error_message != sentence64);

    // Restarting: the person's /restart ended the turn and its driver; the fresh one's line meets no turn.
    log.clear();
    {
        SessionConfig rc = mock_cfg("s-restart");
        rc.ai_name = "ada";  // /restart acts on every session of its AI: this one alone
        CHECK(mgr->create_or_update_session(rc).is_ok());
    }
    CHECK(mgr->submit_prompt("s-restart", "turn 1", nullptr, false).is_ok());
    CHECK(mgr->session("s-restart")->open_turn == 1);
    std::string answer;
    CHECK(mgr->restart_driver("s-restart", ++now, &answer).is_ok());
    CHECK(answer.find("a fresh driver is starting") != std::string::npos);
    CHECK(mgr->session("s-restart")->open_turn == 0);
    host.enqueue_stdout_bytes_all(std::string(70, 'r') + "\n");
    CHECK(mgr->poll_session("s-restart", 0, ++now).is_ok());
    CHECK(log.size() == 1);
    if (log.size() == 1) CHECK(log[0].find("no turn is open") != std::string::npos);
    CHECK(!noticed("s-restart", "nexus reads"));
    // Row 2.18: the line neither opened a turn nor stopped the fresh driver.
    CHECK(mgr->session("s-restart")->open_turn == 0);
    CHECK(mgr->session("s-restart")->driver_alive);
    CHECK(mgr->session("s-restart")->last_error_message != sentence64);
    std::printf("  PASS test_vendor_line_over_cap_turn_rule_edges\n");
}

// Row 2.18, the reader's edges.
//  - LineReader::finish: at the end of the stream a last line with no newline is delivered (a carriage return before
//    the end dropped), nothing when nothing is held, and the rest of an over-limit line is dropped.
//  - Through the mock process and poll_session: Claude's final result with no newline, then the driver's exit, is read
//    and ends the turn as answered, where it used to be dropped and the turn ended as a driver exit with a return owed.
//  - parse_json's value limit, and the vendor line's: a line with kMaxVendorLineValues values parses, one more is
//    refused, by a refusal told apart from any other; as a turn's last line it ends the turn as an over-limit line
//    does (never left open), and with no turn open it is only logged.
//  - The redactor reads past the 64 quoted bytes: a secret that starts in them and runs past them is not quoted.
void test_vendor_reader_edges() {
    std::printf("  [drivers] test_vendor_reader_edges\n");
    {
        proto::LineReader r(64);
        std::vector<std::string> got;
        auto on_line = [&](std::string_view line) {
            got.emplace_back(line);
            return Status::ok();
        };
        CHECK(r.finish(on_line).is_ok() && got.empty());
        CHECK(r.scan("{\"a\":1}\n{\"last\":2}\r", on_line).is_ok());
        CHECK(got.size() == 1);
        CHECK(r.finish(on_line).is_ok());
        CHECK(got.size() == 2 && got[1] == "{\"last\":2}");
        CHECK(r.buffered_bytes() == 0);
        CHECK(r.finish(on_line).is_ok() && got.size() == 2);
        CHECK(r.scan(std::string(100, 'z'), on_line).is_ok() && r.discarding());
        CHECK(r.finish(on_line).is_ok() && got.size() == 2 && !r.discarding());
    }
    {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "reader-edges", st::OpenOptions{}, store).is_ok());
        MockProcessHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "srv1", "/srv", mgr).is_ok());
        SessionConfig cfg;
        cfg.session_id = "c-last";
        cfg.ai_name = "rowan";
        cfg.harness = Harness::Claude;
        cfg.binary = "/opt/vendor/bin/claude";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        CHECK(mgr->submit_prompt("c-last", "one line", nullptr, false).is_ok());
        CHECK(mgr->session("c-last")->open_turn == 1);
        host.enqueue_stdout_bytes_all(
            R"({"type":"assistant","parent_tool_use_id":null,"message":{"id":"m1","content":[{"type":"text","text":"the answer"}]}})"
            "\n"
            R"({"type":"result","subtype":"success","is_error":false,"result":"the answer"})");
        CHECK(mgr->poll_session("c-last", 0, 1000).is_ok());
        CHECK(mgr->session("c-last")->open_turn == 1);  // no newline yet: the result is held
        host.exit_all(0);
        CHECK(mgr->poll_session("c-last", 0, 2000).is_ok());
        CHECK(mgr->poll_session("c-last", 0, 3000).is_ok());
        const auto* snap = mgr->session("c-last");
        CHECK(snap->open_turn == 0);
        CHECK(snap->return_owed == 0);
        CHECK(!snap->last_turn_errored);
    }
    {
        JsonValue doc;
        CHECK(parse_json("[1,2,3]", doc, kDefaultMaxJsonBytes, kDefaultMaxJsonDepth, 4).is_ok());
        CHECK(parse_json("[1,2,3]", doc, kDefaultMaxJsonBytes, kDefaultMaxJsonDepth, 3).code() == st::Status::Code::Refused);
        CHECK(parse_json(R"({"a":{"b":[true,null]}})", doc, kDefaultMaxJsonBytes, kDefaultMaxJsonDepth, 5).is_ok());
        CHECK(!parse_json(R"({"a":{"b":[true,null]}})", doc, kDefaultMaxJsonBytes, kDefaultMaxJsonDepth, 4).is_ok());
        CHECK(parse_json("[1,2,3]", doc).is_ok());  // no limit unless one is named
        // What v1's readers take and strict JSON does not is read, never a line that ends the turn (parse_vendor_json).
        auto vendor = [&](std::string_view text) {
            return parse_vendor_json(text, doc, proto::kMaxVendorLineBytes, proto::kMaxVendorLineValues);
        };
        CHECK(vendor(R"({"a":"cut \ud83d","b":"\ude00\ud83dx","c":"\ud83d\ude00","d":"\ud83d\u0041"})").is_ok());
        CHECK(doc.get_str("a") == "cut \xEF\xBF\xBD" && doc.get_str("b") == "\xEF\xBF\xBD\xEF\xBF\xBDx");
        CHECK(doc.get_str("c") == "\xF0\x9F\x98\x80" && doc.get_str("d") == "\xEF\xBF\xBD" "A");
        CHECK(vendor(R"({"a":1,"a":2,"n":NaN,"i":-Infinity,"h":1e400})").is_ok());
        CHECK(doc.get_u64("a") == 2u && !doc.get_i64("n") && !doc.get_u64("i") && !doc.get_u64("h"));
        CHECK(vendor(std::string(900, '[') + std::string(900, ']')).is_ok());
        for (const char* bad : {"{\"a\":", "[1,]", "nope", "-In", "\"\\ud83", "{\"a\" 1}", "[1] x"}) CHECK(!vendor(bad).is_ok());
        CHECK(!parse_json(R"({"a":1,"a":2})", doc).is_ok() && !parse_json(R"("\ud83d")", doc).is_ok());  // strict stays strict
        // A vendor line: the object, the string "noise" and the array are three values (keys are not values); the
        // rest are the array's zeros.
        auto line_of = [](std::size_t zeros) {
            std::string l = R"({"type":"noise","a":[)";
            l.reserve(l.size() + 2 * zeros + 4);
            for (std::size_t i = 0; i < zeros; ++i) l += i ? ",0" : "0";
            l += "]}";
            return l;
        };
        HarnessAdapter adapter(Harness::Claude);
        std::vector<proto::DriverMessage> evs;
        CHECK(adapter.feed_vendor_line(line_of(proto::kMaxVendorLineValues - 3), 1, evs, 1000).is_ok());
        Status over = adapter.feed_vendor_line(line_of(proto::kMaxVendorLineValues - 2), 1, evs, 1000);
        CHECK(!over.is_ok() && over.message() == kJsonValueLimitRefusal);
        CHECK(parse_json("[1,", doc).message() != kJsonValueLimitRefusal);  // told apart from any other bad document
    }
    {
        // A turn's last line past the value limit (Claude's result, carrying an array of kMaxVendorLineValues zeros)
        // ends the turn as an over-limit line does, as v1 fails a turn on a line it cannot read: never left open.
        // A line after it in the same read is not applied. With no turn open, the same line is only logged.
        const std::string sentence = "The harness sent an RPC line of more than the " +
                                     std::to_string(proto::kMaxVendorLineValues) + " JSON values nexus parses.";
        std::string result = R"({"type":"result","subtype":"success","is_error":false,"result":"done","noise":[)";
        for (std::size_t i = 0; i < proto::kMaxVendorLineValues; ++i) result += i ? ",0" : "0";
        result += "]}";
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "reader-edges-values", st::OpenOptions{}, store).is_ok());
        MockProcessHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "srv1", "/srv", mgr).is_ok());
        std::vector<std::string> log;
        mgr->set_driver_log([&](std::string_view line) { log.emplace_back(line); });
        SessionConfig cfg;
        cfg.session_id = "c-values";
        cfg.ai_name = "rowan";
        cfg.harness = Harness::Claude;
        cfg.binary = "/opt/vendor/bin/claude";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        CHECK(mgr->submit_prompt("c-values", "one line", nullptr, false).is_ok());
        CHECK(mgr->session("c-values")->open_turn == 1);
        host.enqueue_stdout_bytes_all(
            R"({"type":"assistant","parent_tool_use_id":null,"message":{"id":"m1","content":[{"type":"text","text":"the answer"}]}})"
            "\n" + result + "\n" +
            R"({"type":"assistant","parent_tool_use_id":null,"message":{"id":"m2","content":[{"type":"text","text":"after it"}]}})"
            "\n");
        CHECK(mgr->poll_session("c-values", 0, 1000).is_ok());
        CHECK(log.size() == 1);
        if (log.size() == 1) {
            CHECK(log[0].find("nexus drivers[c-values]: a claude stdout line held more than the " +
                              std::to_string(proto::kMaxVendorLineValues) + " JSON values nexus parses in one line (" +
                              std::to_string(result.size()) + " bytes long); turn 1 is ended and the driver stopped. "
                              "It began: " + result.substr(0, proto::kOversizedHeadBytes)) == 0);
        }
        {
            const auto* snap = mgr->session("c-values");
            CHECK(snap->last_turn_errored);
            CHECK(snap->last_error_code == "driver_turn_failed");
            CHECK(snap->last_error_message == sentence);
            bool after = false;
            for (const auto& item : snap->transcript)
                if (item.text.find("after it") != std::string::npos) after = true;
            CHECK(!after);
        }
        CHECK(mgr->poll_session("c-values", 0, 2000).is_ok());
        {
            const auto* snap = mgr->session("c-values");
            CHECK(snap->open_turn == 0);
            CHECK(!snap->driver_alive);
            CHECK(snap->return_owed == 1);
            CHECK(snap->last_error_message == sentence);
        }
        // No turn open: the same line is only logged, and the driver goes on.
        st::MemFs mem2;
        std::unique_ptr<st::Store> store2;
        CHECK(st::Store::open(mem2, "reader-edges-values-idle", st::OpenOptions{}, store2).is_ok());
        MockProcessHost host2;
        std::unique_ptr<DriverSessionManager> mgr2;
        CHECK(open_test_mgr(*store2, host2, "srv2", "/srv", mgr2).is_ok());
        log.clear();
        mgr2->set_driver_log([&](std::string_view line) { log.emplace_back(line); });
        cfg.session_id = "c-idle";
        CHECK(mgr2->create_or_update_session(cfg).is_ok());
        CHECK(mgr2->start_driver("c-idle").is_ok());
        CHECK(mgr2->session("c-idle")->open_turn == 0);
        host2.enqueue_stdout_bytes_all(result + "\n");
        CHECK(mgr2->poll_session("c-idle", 0, 3000).is_ok());
        CHECK(log.size() == 1);
        if (log.size() == 1) CHECK(log[0].find("no turn is open, so nothing else is done") != std::string::npos);
        CHECK(mgr2->session("c-idle")->driver_alive);
        CHECK(!mgr2->session("c-idle")->last_turn_errored);
    }
    {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "reader-edges-redact", st::OpenOptions{}, store).is_ok());
        MockProcessHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "srv1", "/srv", mgr).is_ok());
        std::vector<std::string> log;
        mgr->set_driver_log([&](std::string_view line) { log.emplace_back(line); });
        SessionConfig mcfg;
        mcfg.session_id = "m-redact";
        mcfg.ai_name = "emma";
        mcfg.harness = Harness::Mock;
        mcfg.binary = "/bin/mock";
        CHECK(mgr->create_or_update_session(mcfg).is_ok());
        CHECK(mgr->start_driver("m-redact").is_ok());
        // The key starts at byte 50 of the line and runs to byte 102: the quote is bytes 0 to 63.
        const std::string secret = "sk-ant-api03-" + std::string(40, 'Q');
        const std::string line = std::string(49, 'x') + " " + secret + " " + std::string(100, 'y');
        proto::LineReader reader(64);
        CHECK(mgr->feed_raw_chunk("m-redact", reader, line + "\n", 1000).is_ok());
        CHECK(log.size() == 1);
        if (log.size() == 1) {
            CHECK(log[0].find("sk-ant") == std::string::npos);
            CHECK(log[0].find("QQQQ") == std::string::npos);
            CHECK(log[0].find(std::string(49, 'x')) != std::string::npos);
        }
    }
    {
        // Every vendor line that cannot be read takes the same rule (row 2.18, as v1's Rpc.read): through poll_session,
        // a line that is not JSON, and one that is JSON but not an object, each ends the open turn with its sentence
        // and stops the driver, and the result after it in the same read is not applied.
        const std::string result = R"({"type":"result","subtype":"success","is_error":false,"result":"done"})";
        for (const auto& [bad, sentence] : std::vector<std::pair<std::string, std::string>>{
                 {"{not json at all", "The harness sent an RPC line that is not JSON."},
                 {"[1,2,3]", "The harness sent an RPC line that is not a JSON object."}}) {
            st::MemFs mem;
            std::unique_ptr<st::Store> store;
            CHECK(st::Store::open(mem, "reader-edges-unreadable", st::OpenOptions{}, store).is_ok());
            MockProcessHost host;
            std::unique_ptr<DriverSessionManager> mgr;
            CHECK(open_test_mgr(*store, host, "srv1", "/srv", mgr).is_ok());
            std::vector<std::string> log;
            mgr->set_driver_log([&](std::string_view line) { log.emplace_back(line); });
            SessionConfig cfg;
            cfg.session_id = "c-bad";
            cfg.ai_name = "rowan";
            cfg.harness = Harness::Claude;
            cfg.binary = "/opt/vendor/bin/claude";
            CHECK(mgr->create_or_update_session(cfg).is_ok());
            CHECK(mgr->submit_prompt("c-bad", "one line", nullptr, false).is_ok());
            host.enqueue_stdout_bytes_all(bad + "\n" + result + "\n");
            CHECK(mgr->poll_session("c-bad", 0, 1000).is_ok());
            CHECK(log.size() == 1);
            if (log.size() == 1) CHECK(log[0].find("turn 1 is ended and the driver stopped") != std::string::npos);
            CHECK(mgr->session("c-bad")->last_error_message == sentence);
            CHECK(mgr->poll_session("c-bad", 0, 2000).is_ok());
            CHECK(mgr->session("c-bad")->open_turn == 0);
            CHECK(mgr->session("c-bad")->return_owed == 1);
            CHECK(!mgr->session("c-bad")->driver_alive);
        }
    }
    {
        // feed_raw_chunk takes the rule as poll_session does: an unreadable line in a turn that already ended in the
        // same read is only logged. Turn 1's result opens queued turn 2. Neither the bad line nor
        // the second result in this batch can answer a prompt that was written after the read.
        const std::string result = R"({"type":"result","subtype":"success","is_error":false,"result":"done"})";
        for (const bool raw : {false, true}) {
            st::MemFs mem;
            std::unique_ptr<st::Store> store;
            CHECK(st::Store::open(mem, "reader-edges-paths", st::OpenOptions{}, store).is_ok());
            MockProcessHost host;
            std::unique_ptr<DriverSessionManager> mgr;
            CHECK(open_test_mgr(*store, host, "srv1", "/srv", mgr).is_ok());
            std::vector<std::string> log;
            mgr->set_driver_log([&](std::string_view line) { log.emplace_back(line); });
            SessionConfig cfg;
            cfg.session_id = "c-paths";
            cfg.ai_name = "rowan";
            cfg.harness = Harness::Claude;
            cfg.binary = "/opt/vendor/bin/claude";
            CHECK(mgr->create_or_update_session(cfg).is_ok());
            CHECK(mgr->submit_prompt("c-paths", "first", nullptr, false).is_ok());
            CHECK(mgr->submit_prompt("c-paths", "second", nullptr, false).is_ok());
            CHECK(mgr->session("c-paths")->open_turn == 1);
            const std::string chunk = result + "\n{not json\n" + result + "\n";
            if (raw) {
                proto::LineReader reader(proto::kMaxVendorLineBytes);
                CHECK(mgr->feed_raw_chunk("c-paths", reader, chunk, 1000).is_ok());
            } else {
                host.enqueue_stdout_bytes_all(chunk);
                CHECK(mgr->poll_session("c-paths", 0, 1000).is_ok());
            }
            CHECK(log.size() == 1);
            if (log.size() == 1) CHECK(log[0].find("turn 1, open when it was read, has already ended") !=
                                       std::string::npos);
            CHECK(mgr->session("c-paths")->open_turn == 2);
            if (raw) {
                proto::LineReader reader(proto::kMaxVendorLineBytes);
                CHECK(mgr->feed_raw_chunk("c-paths", reader, result + "\n", 1100).is_ok());
            } else {
                host.enqueue_stdout_bytes_all(result + "\n");
                CHECK(mgr->poll_session("c-paths", 0, 1100).is_ok());
            }
            const auto* snap = mgr->session("c-paths");
            CHECK(snap->open_turn == 0);
            CHECK(snap->driver_alive);
            CHECK(!snap->last_turn_errored);
        }
    }
    std::printf("  PASS test_vendor_reader_edges\n");
}

// Row 1.15 on the real POSIX reader (a functional test: a real /bin/sh child and real pipe reads): a 1.1 MiB line,
// under the vendor limit, arrives whole; a 65 MiB line passes the limit, is reported once by take_oversized_lines with
// the bytes read when it passed (the limit and at most one 16 KiB read more) and its first bytes, and is never
// delivered; the line after it arrives.
void test_posix_host_oversized_stdout_line_recovery() {
#if !defined(_WIN32)
    std::printf("  [drivers] test_posix_host_oversized_stdout_line_recovery\n");
    auto host = make_posix_process_host();
    CHECK(host != nullptr);
    HarnessLaunchSpec spec;
    spec.argv = {
        "/bin/sh",
        "-c",
        "dd if=/dev/zero bs=1024 count=1100 2>/dev/null | tr '\\0' 'A'; printf '\\n';"
        "dd if=/dev/zero bs=1048576 count=65 2>/dev/null | tr '\\0' 'B'; printf '\\n{\"type\":\"ok\",\"seq\":2}\\n';"
        "printf '{\"type\":\"ok\",\"seq\":3}'",
    };
    std::unique_ptr<ProcessHandle> proc;
    CHECK(host->spawn(spec, {}, proc).is_ok());

    std::vector<std::string> all_lines;
    std::vector<proto::OversizedLine> over;
    bool eof = false;
    // A short pipe read can return immediately: a time budget, not a poll count, for the 66 MiB written.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(40);
    while (!eof && std::chrono::steady_clock::now() < deadline) {
        std::vector<std::string> chunk;
        const Status rs = proc->read_lines(100, chunk, eof);
        CHECK(rs.is_ok());
        proc->take_oversized_lines(over);
        for (auto& ln : chunk) all_lines.push_back(std::move(ln));
    }
    CHECK(eof);
    // Row 2.18: the last line, with no newline, is read at the pipe's end.
    CHECK(all_lines.size() == 3);
    CHECK(!all_lines.empty() && all_lines[0] == std::string(1100u * 1024u, 'A'));
    CHECK(all_lines.size() >= 2 && all_lines[1] == "{\"type\":\"ok\",\"seq\":2}");
    CHECK(all_lines.size() == 3 && all_lines[2] == "{\"type\":\"ok\",\"seq\":3}");
    CHECK(over.size() == 1);
    if (over.size() == 1) {
        CHECK(over[0].bytes > proto::kMaxVendorLineBytes);
        CHECK(over[0].bytes <= proto::kMaxVendorLineBytes + 16384u);
        CHECK(over[0].head == std::string(proto::kOversizedRedactBytes, 'B'));
    }
#endif
}

// Row 2.12, the vendor's stderr (stderr_tail.h). As v1.0.80's RPC driver keeps a harness's stderr (reach.py Tail: a
// pipe of its own, drained, the last 64 lines) and quotes it when the harness ends (driver.py harness_ended: the last
// three non-blank lines, redacted, at most 240 characters, `its stderr ends "..."`), and as Claude's stderr went to
// the server's log line by line:
//  - each line is redacted before it is logged or kept: a key split across two reads, and a PEM block over several
//    lines, are in no log line and no cause;
//  - a line past v1's 64 KiB is logged by its length only, and the next line is read;
//  - the driver's exit cause quotes the last three lines, white space made one space, a last line with no newline
//    included;
//  - a new driver's stderr is its own: the cause of its exit quotes nothing of the driver before it, while the log
//    keeps both.
void test_driver_stderr_redacted_log_and_exit_cause() {
    std::printf("  [drivers] test_driver_stderr_redacted_log_and_exit_cause\n");
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(fs, "/mem/stderr-log", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "guid-stderr", "/mem/home", mgr).is_ok());
    std::vector<std::string> log;
    mgr->set_driver_log([&](std::string_view line) { log.emplace_back(line); });
    auto logged = [&](std::string_view what) {
        for (const auto& l : log) {
            if (l.find(what) != std::string::npos) return true;
        }
        return false;
    };

    SessionConfig cfg;
    cfg.session_id = "s-err";
    cfg.ai_name = "rowan";
    cfg.harness = Harness::Claude;
    cfg.binary = "/bin/claude";
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    CHECK(mgr->submit_prompt("s-err", "start", nullptr, false).is_ok());
    CHECK(host.spawned_specs().size() == 1);
    std::uint64_t now = 1000;

    const std::string key = "sk-ant-api03-" + std::string(40, 'Q');
    const std::string pem_body = "MIIFAKESTDERRPEMBODY24680";
    host.enqueue_stderr_bytes_all("starting up\n\nauth: key " + key.substr(0, 20));
    CHECK(mgr->poll_session("s-err", 0, ++now).is_ok());
    host.enqueue_stderr_bytes_all(key.substr(20) + " refused\n-----BEGIN PRIVATE KEY-----\n" + pem_body +
                                  "\n-----END PRIVATE KEY-----\n" + std::string(70000, 'z') + "\nafter it\n");
    CHECK(mgr->poll_session("s-err", 0, ++now).is_ok());
    CHECK(logged("nexus drivers[s-err]: claude stderr: starting up"));
    CHECK(logged("auth: key "));
    CHECK(logged(" refused"));
    // Its newline came in the same read: its whole length is what was read of it (LineReader::note_oversized).
    CHECK(logged("a line passed the 65536-byte limit (70000 bytes of it read); it is not kept."));
    CHECK(logged("claude stderr: after it"));
    for (const auto& l : log) {
        CHECK(l.find(std::string(10, 'Q')) == std::string::npos);
        CHECK(l.find(pem_body) == std::string::npos);
        CHECK(l.find("zzzz") == std::string::npos);
    }

    host.enqueue_stderr_bytes_all("  Error:   login\trefused  \nfatal: no credential");
    host.exit_all(1);
    CHECK(mgr->poll_session("s-err", 0, ++now).is_ok());
    CHECK(mgr->poll_session("s-err", 0, ++now).is_ok());
    const auto* snap = mgr->session("s-err");
    CHECK(snap->open_turn == 0 && !snap->driver_alive);
    CHECK(snap->last_error_message ==
          "Driver exited with status 1; its stderr ends \"after it | Error: login refused | fatal: no credential\".");
    CHECK(logged("claude stderr: fatal: no credential"));

    // A new driver: its stderr is its own.
    CHECK(mgr->submit_prompt("s-err", "again", nullptr, false).is_ok());
    CHECK(host.spawned_specs().size() == 2);
    host.enqueue_stderr_bytes_all("second run\n");
    host.exit_all(3);
    CHECK(mgr->poll_session("s-err", 0, ++now).is_ok());
    CHECK(mgr->poll_session("s-err", 0, ++now).is_ok());
    snap = mgr->session("s-err");
    CHECK(snap->last_error_message == "Driver exited with status 3; its stderr ends \"second run\".");
    CHECK(logged("claude stderr: second run"));

    // A third that writes nothing to stderr: its cause is as before row 2.12.
    CHECK(mgr->submit_prompt("s-err", "once more", nullptr, false).is_ok());
    CHECK(host.spawned_specs().size() == 3);
    host.exit_all(4);
    CHECK(mgr->poll_session("s-err", 0, ++now).is_ok());
    CHECK(mgr->poll_session("s-err", 0, ++now).is_ok());
    CHECK(mgr->session("s-err")->last_error_message == "Driver exited with status 4.");
    std::printf("  PASS test_driver_stderr_redacted_log_and_exit_cause\n");
}

// Row 2.12: the tail itself. v1's 64 lines kept (reach.py TAIL_LINES); the quote is v1's: its end only when longer
// than 240 characters, cut at a space after an ellipsis, or at a whole UTF-8 character when there is no space.
void test_stderr_tail_bounds_and_quote() {
    std::printf("  [drivers] test_stderr_tail_bounds_and_quote\n");
    class PassThrough final : public TurnStreamRedactor {
    public:
        std::string feed(std::string_view chunk) override { return std::string(chunk); }
        std::string finish() override { return {}; }
        bool mark_cut() override { return false; }
        std::vector<std::size_t> take_cuts() override { return {}; }
        bool holds_input() const override { return false; }
    };
    {
        StderrTail tail(std::make_unique<PassThrough>());
        std::vector<std::string> emitted;
        const StderrTail::Emit emit = [&](std::string_view l) { emitted.emplace_back(l); };
        CHECK(tail.said().empty());
        for (int i = 0; i < 70; ++i) tail.add_line("line " + std::to_string(i), emit);
        tail.add_line("   ", emit);
        CHECK(emitted.size() == 70);
        CHECK(tail.lines().size() == kStderrTailLines);
        CHECK(tail.lines().front() == "line 6" && tail.lines().back() == "line 69");
        CHECK(tail.said() == "line 67 | line 68 | line 69");
        tail.finish(emit);
        tail.add_line("after the end", emit);
        CHECK(emitted.size() == 70);
    }
    {
        StderrTail tail(std::make_unique<PassThrough>());
        std::string words;
        for (int i = 0; i < 40; ++i) words += "w" + std::to_string(100 + i) + " ";
        tail.add_line(words, nullptr);
        tail.add_line(words, nullptr);
        tail.add_line(words + "the end", nullptr);
        const std::string said = tail.said();
        CHECK(said.rfind("\u2026", 0) == 0);
        CHECK(said.size() <= std::string("\u2026").size() + kStderrSaidChars - 1);
        CHECK(said.size() > kStderrSaidChars / 2);
        CHECK(said.compare(said.size() - 7, 7, "the end") == 0);
        CHECK(said.substr(std::string("\u2026").size(), 1) == "w");  // cut at a space: a whole word starts it
    }
    {
        // Characters are code points, as v1's Python counts them: 200 two-byte characters (400 bytes) are not cut,
        // 300 are, to their last 239 (there is no space to cut at).
        std::string e200;
        for (int i = 0; i < 200; ++i) e200 += "\u00e9";
        StderrTail short_tail(std::make_unique<PassThrough>());
        short_tail.add_line(e200, nullptr);
        CHECK(short_tail.said() == e200);
        StderrTail tail(std::make_unique<PassThrough>());
        std::string wide;
        for (int i = 0; i < 300; ++i) wide += "\u00e9";
        tail.add_line(wide, nullptr);
        std::string e239;
        for (std::size_t i = 0; i + 1 < kStderrSaidChars; ++i) e239 += "\u00e9";
        CHECK(tail.said() == "\u2026" + e239);
    }
    {
        // holding(): true while the redactor buffers input or a redacted line has not ended; a tail made with lines
        // kept elsewhere (a handover) keeps v1's 64 of them.
        class Holder final : public TurnStreamRedactor {
        public:
            std::string feed(std::string_view chunk) override {
                buf_.append(chunk);
                if (buf_.find("END\n") == std::string::npos) return {};
                std::string out;
                out.swap(buf_);
                return out;
            }
            std::string finish() override {
                std::string out;
                out.swap(buf_);
                return out;
            }
            bool mark_cut() override { return !buf_.empty(); }
            std::vector<std::size_t> take_cuts() override { return {}; }
            bool holds_input() const override { return !buf_.empty(); }

        private:
            std::string buf_;
        };
        StderrTail tail(std::make_unique<Holder>());
        CHECK(!tail.holding());
        tail.add_line("BEGIN", nullptr);
        CHECK(tail.holding());
        tail.add_line("END", nullptr);
        CHECK(!tail.holding());
        CHECK(tail.lines().size() == 2);
        std::deque<std::string> kept;
        for (int i = 0; i < 70; ++i) kept.push_back("kept " + std::to_string(i));
        StderrTail carried(std::make_unique<PassThrough>(), std::move(kept));
        CHECK(carried.lines().size() == kStderrTailLines && carried.lines().front() == "kept 6");
        carried.add_line("new", nullptr);
        CHECK(carried.said() == "kept 68 | kept 69 | new");
    }
    {
        // Bytes as v1 reads them, decode("utf-8", "replace"): one U+FFFD per maximal ill-formed subpart, before the
        // line is logged, kept, counted or quoted.
        const std::string R = "\xEF\xBF\xBD";
        auto replaced = [&](const std::string& raw) {
            StderrTail t(std::make_unique<PassThrough>());
            t.add_line(raw, nullptr);
            return t.lines().empty() ? std::string() : t.lines().back();
        };
        CHECK(replaced("a\x80" "b") == "a" + R + "b");                       // a stray continuation byte
        CHECK(replaced("\xC0\xAF") == R + R);                                 // an overlong two-byte form
        CHECK(replaced("\xE0\x80\xAF") == R + R + R);                          // an overlong three-byte form
        CHECK(replaced("\xED\xA0\x80") == R + R + R);                          // a surrogate
        CHECK(replaced("\xF4\x90\x80\x80") == R + R + R + R);                   // past U+10FFFF
        CHECK(replaced("x\xE2\x82") == "x" + R);                              // cut short at the end: one
        CHECK(replaced("\xF0\x9F\x98" "A") == R + "A");                        // cut short before ASCII: one
        CHECK(replaced("\xFF\xFE") == R + R);
        CHECK(replaced("ok \xE2\x82\xAC \xF0\x9F\x98\x80") == "ok \xE2\x82\xAC \xF0\x9F\x98\x80");  // valid stays
        // 300 stray continuation bytes are 300 characters, as in v1: the quote is the last 239 of them.
        StderrTail stray(std::make_unique<PassThrough>());
        stray.add_line(std::string(300, '\x80'), nullptr);
        std::string r239;
        for (std::size_t i = 0; i + 1 < kStderrSaidChars; ++i) r239 += R;
        CHECK(stray.said() == "\u2026" + r239);
    }
    std::printf("  PASS test_stderr_tail_bounds_and_quote\n");
}

// Row 2.12, the handover (review of #2199): a driver is not detached while its stderr redactor holds part of a block,
// so the rest of a multi-line secret never reaches a fresh redactor mid-block; once the block ends it is, and the
// successor keeps the redacted lines and quotes them with what the driver writes after.
void test_driver_stderr_handover_waits_for_block_end() {
    std::printf("  [drivers] test_driver_stderr_handover_waits_for_block_end\n");
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(fs, "/mem/stderr-swap", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "guid-stderr-swap", "/mem/home", mgr).is_ok());
    std::vector<std::string> log;
    mgr->set_driver_log([&](std::string_view line) { log.emplace_back(line); });
    SessionConfig cfg;
    cfg.session_id = "s-swap";
    cfg.ai_name = "rowan";
    cfg.harness = Harness::Claude;
    cfg.binary = "/bin/claude";
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    CHECK(mgr->submit_prompt("s-swap", "start", nullptr, false).is_ok());
    std::uint64_t now = 1000;
    const std::string body = "MIIFAKESWAPPEMBODY13579";
    host.enqueue_stderr_bytes_all("before the key\n-----BEGIN PRIVATE KEY-----\n" + body + "\n");
    CHECK(mgr->poll_session("s-swap", 0, ++now).is_ok());
    HandoverProcessState held;
    CHECK(mgr->detach_session_for_handover("s-swap", held).code() == st::Status::Code::Refused);
    CHECK(mgr->session("s-swap")->driver_alive);
    host.enqueue_stderr_bytes_all("-----END PRIVATE KEY-----\nafter the key\n");
    CHECK(mgr->poll_session("s-swap", 0, ++now).is_ok());
    CHECK(mgr->detach_session_for_handover("s-swap", held).is_ok());
    CHECK(mgr->reattach_held_driver("s-swap", held, ++now).is_ok());
    host.enqueue_stderr_bytes_all("after the swap\n");
    host.exit_all(2);
    CHECK(mgr->poll_session("s-swap", 0, ++now).is_ok());
    CHECK(mgr->poll_session("s-swap", 0, ++now).is_ok());
    const std::string& cause = mgr->session("s-swap")->last_error_message;
    const std::string want_end = "after the key | after the swap\".";
    CHECK(cause.rfind("Driver exited with status 2; its stderr ends \"", 0) == 0);
    CHECK(cause.size() >= want_end.size() && cause.compare(cause.size() - want_end.size(), want_end.size(), want_end) == 0);
    for (const auto& l : log) CHECK(l.find(body) == std::string::npos);
    CHECK(cause.find(body) == std::string::npos);
    std::printf("  PASS test_driver_stderr_handover_waits_for_block_end\n");
}

// Row 2.12 (second review of #2199): a private key block longer than the redactor's hold window is swallowed line by
// line with an empty buffer; the redactor still holds input (holds_input), so no handover happens inside it and no
// body line reaches the log. Past kStderrHoldHandoverMs of a hold (a certificate-style block holds all after it, and
// the vendor may go quiet), the handover stops the driver instead, on the polls' clock: never handed on mid-block.
void test_driver_stderr_handover_inside_long_key_and_hold_deadline() {
    std::printf("  [drivers] test_driver_stderr_handover_inside_long_key_and_hold_deadline\n");
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(fs, "/mem/stderr-swap-long", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "guid-stderr-swap-long", "/mem/home", mgr).is_ok());
    std::vector<std::string> log;
    mgr->set_driver_log([&](std::string_view line) { log.emplace_back(line); });
    auto no_body_logged = [&](const std::string& body_run) {
        for (const auto& l : log) {
            if (l.find(body_run) != std::string::npos) return false;
        }
        return true;
    };
    SessionConfig cfg;
    cfg.ai_name = "rowan";
    cfg.harness = Harness::Claude;
    cfg.binary = "/bin/claude";
    std::uint64_t now = 1000;
    {
        cfg.session_id = "s-long";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        CHECK(mgr->submit_prompt("s-long", "start", nullptr, false).is_ok());
        // 1,200 body lines of 65 bytes: 78 KiB, past the structural redactor's 64 KiB window (and the vault's 16 KiB).
        std::string block = "-----BEGIN RSA PRIVATE KEY-----\n";
        for (int i = 0; i < 1200; ++i) block += std::string(64, 'M') + "\n";
        host.enqueue_stderr_bytes_all(block);
        CHECK(mgr->poll_session("s-long", 0, ++now).is_ok());
        HandoverProcessState held;
        CHECK(mgr->detach_session_for_handover("s-long", held).code() == st::Status::Code::Refused);
        host.enqueue_stderr_bytes_all(std::string(64, 'M') + "\n" + std::string(64, 'M') + "\n");
        CHECK(mgr->poll_session("s-long", 0, ++now).is_ok());
        CHECK(mgr->detach_session_for_handover("s-long", held).code() == st::Status::Code::Refused);
        CHECK(mgr->session("s-long")->driver_alive);
        CHECK(no_body_logged(std::string(20, 'M')));
        host.enqueue_stderr_bytes_all("-----END RSA PRIVATE KEY-----\nafter the key\n");
        CHECK(mgr->poll_session("s-long", 0, ++now).is_ok());
        CHECK(mgr->detach_session_for_handover("s-long", held).is_ok());
        CHECK(mgr->reattach_held_driver("s-long", held, ++now).is_ok());
        host.exit_all(0);
        CHECK(mgr->poll_session("s-long", 0, ++now).is_ok());
        CHECK(mgr->poll_session("s-long", 0, ++now).is_ok());
        CHECK(no_body_logged(std::string(20, 'M')));
    }
    {
        cfg.session_id = "s-cert";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        CHECK(mgr->submit_prompt("s-cert", "start", nullptr, false).is_ok());
        host.enqueue_stderr_bytes_all("-----BEGIN CERTIFICATE-----\nMIIBcertificatebodyline\n");
        const std::uint64_t held_from = ++now;
        CHECK(mgr->poll_session("s-cert", 0, held_from).is_ok());
        HandoverProcessState held;
        CHECK(mgr->detach_session_for_handover("s-cert", held).code() == st::Status::Code::Refused);
        CHECK(mgr->poll_session("s-cert", 0, held_from + DriverSessionManager::kStderrHoldHandoverMs - 1).is_ok());
        CHECK(mgr->detach_session_for_handover("s-cert", held).code() == st::Status::Code::Refused);
        CHECK(mgr->session("s-cert")->driver_alive);  // refused, still running
        // A clock that steps back mid-hold (the polls' now_ms below where the hold began) is never overdue: the driver
        // is not stopped, and the deadline still runs from where the hold began.
        CHECK(mgr->poll_session("s-cert", 0, held_from - 500).is_ok());
        CHECK(mgr->detach_session_for_handover("s-cert", held).code() == st::Status::Code::Refused);
        CHECK(mgr->session("s-cert")->driver_alive);
        CHECK(held.pid <= 0 && !held.continuation);
        CHECK(mgr->poll_session("s-cert", 0, held_from + DriverSessionManager::kStderrHoldHandoverMs).is_ok());
        const Status past = mgr->detach_session_for_handover("s-cert", held);
        CHECK(past.code() == st::Status::Code::Refused);
        CHECK(past.message().find("was stopped, not handed over") != std::string::npos);
        const auto* snap = mgr->session("s-cert");
        CHECK(!snap->driver_alive && snap->driver_down);
        CHECK(snap->open_turn == 0 && snap->return_owed == 1);
        CHECK(held.pid <= 0 && !held.continuation);  // nothing was handed over
        now = held_from + DriverSessionManager::kStderrHoldHandoverMs;
    }
    std::printf("  PASS test_driver_stderr_handover_inside_long_key_and_hold_deadline\n");
}

// Row 2.12 (review of #2199): Codex exiting before its thread is ready says what its stderr ended with, a last line
// with no newline included (the final drain, ProcessHandle::finish_stderr).
void test_codex_boot_exit_quotes_stderr() {
    std::printf("  [drivers] test_codex_boot_exit_quotes_stderr\n");
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(fs, "/mem/stderr-codex", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "guid-stderr-codex", "/mem/home", mgr).is_ok());
    SessionConfig cfg;
    cfg.session_id = "s-codex";
    cfg.ai_name = "rowan";
    cfg.harness = Harness::Codex;
    cfg.binary = "/bin/codex";
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    CHECK(mgr->start_driver("s-codex").is_ok());
    host.enqueue_stderr_bytes_all("codex: starting\nError: the login was refused");
    host.exit_all(1);
    CHECK(!mgr->poll_session("s-codex", 0, 1000).is_ok());
    CHECK(mgr->session("s-codex")->last_error_code == "codex_startup");
    CHECK(mgr->session("s-codex")->last_error_message ==
          "Codex exited before its thread was ready; its stderr ends \"codex: starting | Error: the login was "
          "refused\". Restart the driver to retry.");
    std::printf("  PASS test_codex_boot_exit_quotes_stderr\n");
}

// Row 2.12, functional (review of #2199): what a driver wrote to stderr just before it ended is read by the final
// drain, though no read_lines came after it: a driver that closes stdout, then writes a last stderr line with no
// newline, then exits.
void test_posix_host_final_stderr_drain() {
#if !defined(_WIN32)
    std::printf("  [drivers] test_posix_host_final_stderr_drain\n");
    auto host = make_posix_process_host();
    CHECK(host != nullptr);
    HarnessLaunchSpec spec;
    spec.argv = {"/bin/sh", "-c", "exec 1>&-; printf 'first\\nthe last words' >&2; exit 3"};
    std::unique_ptr<ProcessHandle> proc;
    CHECK(host->spawn(spec, {}, proc).is_ok());
    ProcessExit ex;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(40);
    while (!(ex = proc->poll_exit()).exited && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(ex.exited && ex.status && *ex.status == 3);
    proc->finish_stderr();
    std::vector<std::string> lines;
    std::vector<proto::OversizedLine> over;
    proc->take_stderr_lines(lines, over);
    CHECK(lines.size() == 2 && lines[0] == "first" && lines[1] == "the last words");
    CHECK(over.empty());
#endif
}

// Row 2.12, functional (a real process, a bounded wait): a driver that writes a megabyte to stderr and nothing to
// stdout runs to its end. Its stderr is a pipe of its own, drained by read_lines: undrained, it would block at the
// pipe's size and never exit. Every line comes through, a last one with no newline too, and a line past 64 KiB is
// reported and the next one read.
void test_posix_host_stderr_megabyte_does_not_stall() {
#if !defined(_WIN32)
    std::printf("  [drivers] test_posix_host_stderr_megabyte_does_not_stall\n");
    auto host = make_posix_process_host();
    CHECK(host != nullptr);
    HarnessLaunchSpec spec;
    spec.argv = {
        "/bin/sh",
        "-c",
        "yes \"$(printf '%01023d' 0)\" | head -n 1024 >&2;"
        "dd if=/dev/zero bs=1000 count=70 2>/dev/null | tr '\\0' 'z' >&2;"
        "printf '\\nafter\\nno newline' >&2; exit 5",
    };
    std::unique_ptr<ProcessHandle> proc;
    CHECK(host->spawn(spec, {}, proc).is_ok());

    std::vector<std::string> out_lines;
    std::vector<std::string> err_lines;
    std::vector<proto::OversizedLine> over;
    bool eof = false;
    ProcessExit ex;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(40);
    while (std::chrono::steady_clock::now() < deadline) {
        std::vector<std::string> chunk;
        CHECK(proc->read_lines(100, chunk, eof).is_ok());
        for (auto& l : chunk) out_lines.push_back(std::move(l));
        proc->take_stderr_lines(err_lines, over);
        ex = proc->poll_exit();
        if (eof && ex.exited && !err_lines.empty() && err_lines.back() == "no newline") break;
    }
    CHECK(eof && ex.exited && ex.status && *ex.status == 5);
    CHECK(out_lines.empty());
    CHECK(err_lines.size() == 1024 + 2);
    std::size_t whole = 0;
    for (std::size_t i = 0; i < err_lines.size() && i < 1024; ++i) {
        if (err_lines[i] == std::string(1023, '0')) ++whole;
    }
    CHECK(whole == 1024);
    CHECK(err_lines.size() == 1026 && err_lines[1024] == "after" && err_lines[1025] == "no newline");
    CHECK(over.size() == 1);
    if (over.size() == 1) CHECK(over[0].bytes > kMaxStderrLineBytes);
#endif
}

void test_driver_terminal_outcomes_project_matching_turn() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "driver-outcomes", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "driver-outcomes-server", "/terminal", mgr).is_ok());
    SessionConfig cfg;
    cfg.ai_name = "test";
    cfg.harness = Harness::Mock;
    cfg.binary = "/bin/mock";

    for (const auto outcome : {proto::Outcome::Error, proto::Outcome::Ok, proto::Outcome::Stopped}) {
        cfg.session_id = "done-" + std::to_string(static_cast<int>(outcome));
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        CHECK(mgr->submit_prompt(cfg.session_id, "work").is_ok());
        proto::Done done;
        done.turn = 2;
        done.outcome = proto::Outcome::Error;
        host.enqueue_stdout_all(proto::encode_driver_message(done));
        CHECK(mgr->poll_session(cfg.session_id, 0, 1000).is_ok());
        CHECK(mgr->session(cfg.session_id)->open_turn == 1);
        CHECK(!mgr->session(cfg.session_id)->last_turn_errored);

        done.turn = 1;
        done.outcome = outcome;
        host.enqueue_stdout_all(proto::encode_driver_message(done));
        CHECK(mgr->poll_session(cfg.session_id, 0, 1001).is_ok());
        const auto* snap = mgr->session(cfg.session_id);
        CHECK(snap->open_turn == 0);
        CHECK(snap->last_turn_errored == (outcome == proto::Outcome::Error));
        CHECK(snap->last_error_code == (outcome == proto::Outcome::Error ? "driver_turn_failed" : ""));
        CHECK(snap->last_error_message == (outcome == proto::Outcome::Error ? "Driver reported a failed turn." : ""));
    }

    for (const bool usage : {false, true}) {
        cfg.session_id = usage ? "usage" : "rate";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        CHECK(mgr->submit_prompt(cfg.session_id, "work").is_ok());
        proto::Error limit;
        limit.turn = 1;
        limit.code = usage ? proto::ErrorCode::UsageLimit : proto::ErrorCode::RateLimit;
        limit.cause = "Synthetic upstream details";
        limit.resets_at = 100;
        host.enqueue_stdout_all(proto::encode_driver_message(limit));
        CHECK(mgr->poll_session(cfg.session_id, 0, 1000).is_ok());
        const auto* snap = mgr->session(cfg.session_id);
        CHECK(snap->open_turn == 0);
        CHECK(snap->last_turn_errored);
        CHECK(snap->last_error_code == (usage ? "usage-limit" : "rate-limit"));
        CHECK(snap->last_error_message == (usage ? "Provider usage limit reached." : "Provider rate limit reached."));
    }
}

void test_h20_corrupt_session_quarantined_without_bricking_open() {
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(fs, "/h20", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;

    {
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "guid-h20", "/home-h20", mgr).is_ok());
        SessionConfig cfg;
        cfg.session_id = "s-good";
        cfg.ai_name = "emma";
        cfg.harness = Harness::Mock;
        cfg.memory_dir = "/ws";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
    }

    // Plant one undecodable corrupt session record alongside healthy s-good.
    const std::string bad_bytes = "{{{not json";
    CHECK(store->transact([&](st::Transaction& tx) {
        return tx.put(std::string(DriverSessionManager::kSessionKind), "s-corrupt",
                      st::Bytes(bad_bytes.begin(), bad_bytes.end()),
                      st::SchemaVersion{1, 0, 1});
    }).is_ok());

    std::unique_ptr<DriverSessionManager> reloaded;
    const Status ost = open_test_mgr(*store, host, "guid-h20", "/home-h20", reloaded);
    CHECK(ost.is_ok());
    CHECK(reloaded->session("s-good") != nullptr);
    CHECK(reloaded->session("s-corrupt") == nullptr);
    CHECK(reloaded->corrupt_sessions().size() == 1);
    CHECK(reloaded->corrupt_sessions()[0].key == "s-corrupt");
    CHECK(!reloaded->corrupt_sessions()[0].error.empty());

    // Atomic quarantine: s-corrupt must have moved out of driver_session into driver_session_quarantined.
    CHECK(!store->get(std::string(DriverSessionManager::kSessionKind), "s-corrupt").has_value());
    const auto q_recs = store->list("driver_session_quarantined");
    CHECK(q_recs.size() == 1);

    // Creating a new healthy session with the SAME id "s-corrupt" must NOT clobber the quarantined copy,
    // and both the healthy session and the quarantined record must survive reopen.
    {
        SessionConfig fresh;
        fresh.session_id = "s-corrupt";
        fresh.ai_name = "emma";
        fresh.harness = Harness::Mock;
        fresh.memory_dir = "/ws";
        CHECK(reloaded->create_or_update_session(fresh).is_ok());
    }
    reloaded.reset();
    CHECK(open_test_mgr(*store, host, "guid-h20", "/home-h20", reloaded).is_ok());
    CHECK(reloaded->session("s-corrupt") != nullptr);
    CHECK(reloaded->session("s-corrupt")->config.ai_name == "emma");
    CHECK(store->list("driver_session_quarantined").size() == 1);
    CHECK(reloaded->corrupt_sessions().size() == 1);
    CHECK(reloaded->corrupt_sessions()[0].key == "s-corrupt");

    // Strict decode: {} and JSON objects missing required fields (session_id, ai_name, harness)
    // or with next_turn == 0 must be rejected and quarantined instead of silently loading default values.
    // A valid session object that omits next_turn defaults next_turn to 1.
    const std::string empty_obj = "{}";
    const std::string missing_ai = R"({"session_id":"s-no-ai","harness":"mock","next_turn":1})";
    const std::string bad_harness = R"({"session_id":"s-bad-h","ai_name":"emma","harness":"unknown-xyz","next_turn":1})";
    const std::string bad_turn = R"({"session_id":"s-zero-t","ai_name":"emma","harness":"mock","next_turn":0})";
    CHECK(store->transact([&](st::Transaction& tx) {
        Status st = tx.put(std::string(DriverSessionManager::kSessionKind), "s-empty-obj",
                           st::Bytes(empty_obj.begin(), empty_obj.end()), st::SchemaVersion{1, 0, 1});
        if (!st.is_ok()) return st;
        st = tx.put(std::string(DriverSessionManager::kSessionKind), "s-no-ai",
                    st::Bytes(missing_ai.begin(), missing_ai.end()), st::SchemaVersion{1, 0, 1});
        if (!st.is_ok()) return st;
        st = tx.put(std::string(DriverSessionManager::kSessionKind), "s-bad-h",
                    st::Bytes(bad_harness.begin(), bad_harness.end()), st::SchemaVersion{1, 0, 1});
        if (!st.is_ok()) return st;
        return tx.put(std::string(DriverSessionManager::kSessionKind), "s-zero-t",
                      st::Bytes(bad_turn.begin(), bad_turn.end()), st::SchemaVersion{1, 0, 1});
    }).is_ok());

    reloaded.reset();
    CHECK(open_test_mgr(*store, host, "guid-h20", "/home-h20", reloaded).is_ok());
    CHECK(reloaded->session("s-empty-obj") == nullptr);
    CHECK(reloaded->session("s-no-ai") == nullptr);
    CHECK(reloaded->session("s-bad-h") == nullptr);
    CHECK(reloaded->session("s-zero-t") == nullptr);

    // Valid session JSON without next_turn loads cleanly with next_turn defaulted to 1.
    const std::string omit_turn = R"({"session_id":"s-default-turn","ai_name":"emma","harness":"mock"})";
    CHECK(store->transact([&](st::Transaction& tx) {
        return tx.put(std::string(DriverSessionManager::kSessionKind), "s-default-turn",
                      st::Bytes(omit_turn.begin(), omit_turn.end()), st::SchemaVersion{1, 0, 1});
    }).is_ok());
    reloaded.reset();
    CHECK(open_test_mgr(*store, host, "guid-h20", "/home-h20", reloaded).is_ok());
    CHECK(reloaded->session("s-default-turn") != nullptr);
    CHECK(reloaded->session("s-default-turn")->next_turn == 1ULL);
    CHECK(reloaded->corrupt_sessions().size() == 5);
    CHECK(store->list("driver_session_quarantined").size() == 5);
    std::printf("  PASS test_h20_corrupt_session_quarantined_without_bricking_open\n");
}

// Row 1.14: driver_base_env's rules, value by value. The engine's environment is a map read only through the lookup,
// which records every name it is asked for. Codex asks for PATH alone on POSIX.
void test_driver_base_env_rules() {
    std::vector<std::string> asked;
    auto lookup_over = [&asked](std::map<std::string, std::string> engine) {
        return EngineEnvLookup([&asked, engine = std::move(engine)](std::string_view name) -> std::optional<std::string> {
            asked.emplace_back(name);
            const auto it = engine.find(std::string(name));
            if (it == engine.end()) return std::nullopt;
            return it->second;
        });
    };
    auto names_of = [](const std::map<std::string, std::string>& env) {
        std::set<std::string> out;
        for (const auto& kv : env) out.insert(kv.first);
        return out;
    };
    const std::vector<std::string> reach = {"/usr", "/bin", "/opt/homebrew", "/work/ai"};
    const std::map<std::string, std::string> full = {
        {"PATH", "/usr/bin:/bin"}, {"USER", "person"}, {"LOGNAME", "person"}, {"SHELL", "/bin/zsh"},
        {"TERM", "xterm-256color"}, {"GH_TOKEN", "ghp_planted0123456789"}, {"AWS_SECRET_ACCESS_KEY", "planted"}};

    // Claude: the five names are asked for, one time each, and a secret-looking name never is.
    {
        asked.clear();
        const auto env = driver_base_env(Harness::Claude, lookup_over(full), false, reach);
        CHECK((names_of(env) == std::set<std::string>{"LOGNAME", "PATH", "SHELL", "TERM", "USER"}));
        std::set<std::string> asked_set(asked.begin(), asked.end());
        CHECK((asked_set == std::set<std::string>{"LOGNAME", "PATH", "SHELL", "TERM", "USER"}));
        CHECK(asked.size() == 5);
    }
    // Grok, Antigravity and Muse keep v1's fixed PATH and ask the engine for nothing.
    for (const Harness h : {Harness::Grok, Harness::Antigravity, Harness::Muse}) {
        for (const bool admin : {true, false}) {
            asked.clear();
            const auto env = driver_base_env(h, lookup_over(full), admin, reach);
            CHECK(asked.empty());
#if !defined(_WIN32)
            CHECK((names_of(env) == std::set<std::string>{"PATH"}));
            CHECK(env.at("PATH") == std::string(kRpcHarnessPath));
            CHECK(env.at("PATH") == "/bin:/usr/bin");
#else
            CHECK(env.empty());
#endif
        }
    }
    // Codex asks for PATH alone, and keeps its system fallback when no approved entry is present.
    asked.clear();
    const auto codex = driver_base_env(Harness::Codex, lookup_over(full), false, reach);
#if defined(_WIN32)
    CHECK(asked.empty() && codex.empty());
#else
    CHECK(asked == std::vector<std::string>{"PATH"});
    CHECK((codex == std::map<std::string, std::string>{{"PATH", "/usr/bin:/bin"}}));
    CHECK(driver_base_env(Harness::Codex, lookup_over({{"PATH", "/outside/bin"}}), false, reach).at("PATH") ==
          kRpcHarnessPath);
    // No lookup at all: the PATH fallback alone; no USER, LOGNAME, SHELL or TERM made up.
    {
        const auto env = driver_base_env(Harness::Claude, EngineEnvLookup{}, false, reach);
        CHECK((names_of(env) == std::set<std::string>{"PATH"}));
        CHECK(env.at("PATH") == std::string(kDriverFallbackPath));
        CHECK(env.at("PATH") == "/usr/bin:/bin");
        const auto just_path = driver_base_env(Harness::Claude, lookup_over({{"PATH", "/usr/bin"}}), true, reach);
        CHECK((names_of(just_path) == std::set<std::string>{"PATH"}));
    }
    // A walled PATH keeps only absolute, clean entries its wall reads, in order, once each, without trailing slashes.
    {
        const std::string path =
            "/opt/homebrew/bin:/Users/person/.cargo/bin::relative/bin:/usr/local/bin/:/usr/../etc:/work/ai/./x:"
            "/work/ai/node_modules/.bin:/usr/bin:/bin:/opt/homebrew/bin:/usr2/bin";
        const auto walled = driver_base_env(Harness::Claude, lookup_over({{"PATH", path}}), false, reach);
        CHECK(walled.at("PATH") == "/opt/homebrew/bin:/usr/local/bin:/work/ai/node_modules/.bin:/usr/bin:/bin");
        // The admin seat (unwalled) gets the engine's PATH as it is.
        const auto admin = driver_base_env(Harness::Claude, lookup_over({{"PATH", path}}), true, reach);
        CHECK(admin.at("PATH") == path);
        // Nothing reachable, or a control byte anywhere: the fallback.
        CHECK(driver_base_env(Harness::Claude, lookup_over({{"PATH", "/Users/person/bin:/nix/store/x/bin"}}), false, reach)
                  .at("PATH") == "/usr/bin:/bin");
        CHECK(driver_base_env(Harness::Claude, lookup_over({{"PATH", std::string("/usr/bin\n:/bin")}}), true, reach)
                  .at("PATH") == "/usr/bin:/bin");
        CHECK(driver_base_env(Harness::Claude, lookup_over({{"PATH", ""}}), true, reach).at("PATH") == "/usr/bin:/bin");
    }
    // SHELL: a walled seat's must be inside its wall's reach, the admin's any absolute path; otherwise none at all.
    {
        auto shell_of = [&](const std::string& v, bool admin) {
            const auto env = driver_base_env(Harness::Claude, lookup_over({{"SHELL", v}}), admin, reach);
            const auto it = env.find("SHELL");
            return it == env.end() ? std::string("<none>") : it->second;
        };
        CHECK(shell_of("/bin/zsh", false) == "/bin/zsh");
        CHECK(shell_of("/opt/homebrew/bin/fish", false) == "/opt/homebrew/bin/fish");
        CHECK(shell_of("/Users/person/bin/myshell", false) == "<none>");
        CHECK(shell_of("/Users/person/bin/myshell", true) == "/Users/person/bin/myshell");
        CHECK(shell_of("zsh", true) == "<none>");
        CHECK(shell_of("/usr/../tmp/sh", false) == "<none>");
    }
#endif
    // USER and LOGNAME: each a plain name, or left out.
    for (const char* name : {"USER", "LOGNAME"}) {
        auto value_of = [&](const std::string& v, bool admin) {
            const auto env = driver_base_env(Harness::Claude, lookup_over({{name, v}}), admin, reach);
            const auto it = env.find(name);
            return it == env.end() ? std::string("<none>") : it->second;
        };
        CHECK(value_of("person", false) == "person");
        CHECK(value_of("first.last-2", true) == "first.last-2");
        CHECK(value_of("../../etc", false) == "<none>");
        CHECK(value_of("a b", false) == "<none>");
        CHECK(value_of("x=y", false) == "<none>");
        CHECK(value_of(std::string("per\x1bson"), true) == "<none>");
        CHECK(value_of(std::string(257, 'a'), true) == "<none>");
    }
    // TERM: a plain terminal name, or none at all (never one made up).
    {
        auto term_of = [&](const std::string& v, bool admin) {
            const auto env = driver_base_env(Harness::Claude, lookup_over({{"TERM", v}}), admin, reach);
            const auto it = env.find("TERM");
            return it == env.end() ? std::string("<none>") : it->second;
        };
        CHECK(term_of("xterm-256color", false) == "xterm-256color");
        CHECK(term_of("screen.xterm+x_1", true) == "screen.xterm+x_1");
        CHECK(term_of("xterm\x1b[31m", true) == "<none>");
        CHECK(term_of("../../x", false) == "<none>");
        CHECK(term_of(std::string(65, 'x'), false) == "<none>");
    }
#if defined(_WIN32)
    // Windows runs no walled driver: the engine's ';'-separated PATH as it is, and no PATH made up.
    {
        CHECK(driver_base_env(Harness::Claude, lookup_over({{"PATH", "C:\\Windows\\system32;C:\\Tools"}}), true, reach)
                  .at("PATH") == "C:\\Windows\\system32;C:\\Tools");
        CHECK(driver_base_env(Harness::Claude, EngineEnvLookup{}, true, reach).empty());
    }
#endif
    std::printf("  PASS test_driver_base_env_rules\n");
}

// Row 1.14 through start_driver: for each of the five harnesses, as the admin seat and as a walled seat, the exact
// names of the environment the child is spawned with, so a new variable cannot slip in unnoticed; the base values
// driver_base_env gives (v1's per harness); and the engine's planted secrets in none of it. Row 1.20: every harness
// also gets git's and ssh's no-prompt names and the empty credential.helper, with v1's values, and Grok its
// GROK_MAX_MCP_OUTPUT_BYTES and GROK_AGENT; no value carries a control byte; the engine is asked for nothing new.
void test_driver_env_allow_list_per_harness_and_seat() {
#if defined(_WIN32)
    std::printf("  SKIP test_driver_env_allow_list_per_harness_and_seat (no walled driver on Windows)\n");
#else
    TempDir td("drvenv");
    const std::string proj = (td.path / "proj").string();
    fs::create_directories(proj);
    const std::string planted_token = "ghp_plantedDriverToken0123456789abcdef";
    const std::string developer = "/Applications/Fixture.app/Contents/Developer";
    const std::string sdk = (td.path / "sdk").string();
    fs::create_directories(sdk);
    const std::string standard_path = "/opt/homebrew/bin:/usr/local/bin:" + proj + "/node_modules/.bin:/usr/bin:/bin";
    const std::string engine_path = developer + "/usr/bin:" + sdk + "/bin:/Users/person/.cargo/bin:relative/bin:" +
                                    standard_path;
    const std::map<std::string, std::string> engine = {
        {"PATH", engine_path},
        {"USER", "person"},
        {"LOGNAME", "person"},
        {"SHELL", "/bin/zsh"},
        {"TERM", "xterm-256color"},
        {"GH_TOKEN", planted_token},
        {"ANTHROPIC_API_KEY", "sk-ant-api03-planted-driver-key"},
        {"CLAUDE_CODE_OAUTH_TOKEN", "sk-ant-oat01-planted"},
        {"OPENAI_API_KEY", "sk-planted-openai"},
        {"AWS_SECRET_ACCESS_KEY", "planted-aws-secret"},
        {"SSH_AUTH_SOCK", "/private/tmp/planted-agent.sock"},
        {"NEXUS_ENGINE_STATE_DIR", "/planted/engine/state"},
        {"HOME", "/Users/person"},
        {"XDG_CONFIG_HOME", "/fixture/config"},
        {"XDG_DATA_HOME", "/fixture/data"},
        {"XDG_CACHE_HOME", "/fixture/cache"},
        {"XDG_STATE_HOME", "/fixture/state"},
        {"CLAUDE_CONFIG_DIR", "/fixture/foreign-claude"},
        {"TMPDIR", "/var/folders/planted/T"},
    };
    std::vector<std::string> asked;
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "drvenv", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "srv1", "/srv", mgr).is_ok());
    mgr->set_admin_authority([](const std::string& ai) { return ai == "admin-ai"; });
    mgr->set_engine_env(
        [&](std::string_view name) -> std::optional<std::string> {
            asked.emplace_back(name);
            const auto it = engine.find(std::string(name));
            if (it == engine.end()) return std::nullopt;
            return it->second;
        },
        {"/usr", "/bin", "/sbin", "/opt/homebrew"}, {developer});

    // The fixture supplies HOME and XDG for admin Claude. The other launches derive both from the account home.
    const std::set<std::string> common = {
        "BROWSER", "CARGO_HOME", "GOCACHE", "GOENV", "GOMODCACHE", "GOPATH", "HOME", "LANG", "PATH",
        "PIP_CACHE_DIR", "PYTHONPYCACHEPREFIX", "TMPDIR", "TMPPREFIX",
        "XDG_CACHE_HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME", "npm_config_cache",
        "GIT_ASKPASS", "GIT_CONFIG_COUNT", "GIT_CONFIG_KEY_0", "GIT_CONFIG_VALUE_0", "GIT_TERMINAL_PROMPT", "SSH_ASKPASS",
    };
    struct Case {
        Harness harness;
        const char* name;
        std::set<std::string> own;
    };
    const std::vector<Case> cases = {
        {Harness::Claude, "claude",
         {"CLAUDE_CODE_TMPDIR", "CLAUDE_CONFIG_DIR", "CLAUDE_CODE_MAX_CONCURRENT_SUBAGENTS", "LOGNAME", "SHELL", "TERM", "USER"}},
        {Harness::Codex, "codex", {"CODEX_HOME"}},
        {Harness::Antigravity, "antigravity", {"AGY_CLI_FORCE_FILE_TOKEN_STORAGE"}},
        {Harness::Grok, "grok", {"GROK_AGENT", "GROK_HOME", "GROK_MAX_CONCURRENT_SUBAGENTS", "GROK_MAX_MCP_OUTPUT_BYTES"}},
        {Harness::Muse, "muse", {"TBH_CREDENTIAL_BACKEND"}},
    };
    for (const Case& c : cases) {
        for (const bool admin : {true, false}) {
            const std::string seat = admin ? "admin" : "walled";
            const std::string account_home = (td.path / "harness" / c.name / seat).string();
            fs::create_directories(account_home);
            SessionConfig cfg;
            cfg.session_id = std::string("env-") + c.name + "-" + seat;
            cfg.ai_name = admin ? "admin-ai" : "walled-ai";
            cfg.harness = c.harness;
            cfg.binary = std::string("/opt/vendor/bin/") + c.name;
            cfg.account_home = account_home;
            cfg.project_dir = proj;
            if (c.harness == Harness::Codex) cfg.read_dirs = {sdk};
            CHECK(mgr->create_or_update_session(cfg).is_ok());
            const std::size_t before = host.spawned_specs().size();
            asked.clear();
            const Status started = mgr->start_driver(cfg.session_id);
            if (!started.is_ok()) std::fprintf(stderr, "%s: %s\n", cfg.session_id.c_str(), started.message().c_str());
            CHECK(started.is_ok());
            CHECK(host.spawned_specs().size() == before + 1);
            if (host.spawned_specs().size() != before + 1) continue;
            const auto& env = host.spawned_specs().back().env;

            std::set<std::string> expected = common;
            expected.insert(c.own.begin(), c.own.end());
            std::set<std::string> names;
            for (const auto& [k, v] : env) {
                names.insert(k);
                CHECK(v.find("planted") == std::string::npos);
                CHECK(v.find(planted_token) == std::string::npos);
                for (const char ch : v) {
                    const auto u = static_cast<unsigned char>(ch);
                    CHECK(u >= 0x20 && u != 0x7f);
                }
            }
            if (names != expected) {
                for (const auto& n : names) {
                    if (expected.count(n) == 0) std::fprintf(stderr, "%s: unexpected %s\n", cfg.session_id.c_str(), n.c_str());
                }
                for (const auto& n : expected) {
                    if (names.count(n) == 0) std::fprintf(stderr, "%s: missing %s\n", cfg.session_id.c_str(), n.c_str());
                }
            }
            CHECK(names == expected);
            const std::set<std::string> asked_set(asked.begin(), asked.end());
            if (c.harness == Harness::Claude) {
                std::set<std::string> allowed{"LOGNAME", "PATH", "SHELL", "TERM", "USER"};
                if (admin) {
                    allowed.insert({"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME"});
                }
                CHECK(asked_set == allowed && asked.size() == allowed.size());
                // The admin seat gets the engine's PATH as it is; a walled seat only the entries its wall reads (the
                // system roots it was given and its own project directory).
                CHECK(env.at("PATH") == (admin ? engine_path : standard_path));
                CHECK(env.at("USER") == "person");
                CHECK(env.at("LOGNAME") == "person");
                CHECK(env.at("SHELL") == "/bin/zsh");
                CHECK(env.at("TERM") == "xterm-256color");
                CHECK(env.at("CLAUDE_CODE_TMPDIR") == account_home + "/tmp");
                CHECK(env.at("CLAUDE_CONFIG_DIR") == account_home + "/.claude");
            } else if (c.harness == Harness::Codex) {
                CHECK(asked == std::vector<std::string>{"PATH"});
                const std::string expected_path =
                    admin ? engine_path : developer + "/usr/bin:" + sdk + "/bin:" + standard_path;
                CHECK(env.at("PATH") == expected_path);
                const auto& argv = host.spawned_specs().back().argv;
                const auto is_shell_env = [](const std::string& arg) {
                    return arg.rfind("shell_environment_policy.set=", 0) == 0;
                };
                const auto setting = std::find_if(argv.begin(), argv.end(), is_shell_env);
                CHECK(std::count_if(argv.begin(), argv.end(), is_shell_env) == 1);
                CHECK(setting != argv.end() && setting->find("PATH=" + JsonValue(expected_path).dump()) !=
                                                   std::string::npos);
            } else {
                // The other RPC harnesses keep the fixed PATH.
                CHECK(asked.empty());
                CHECK(env.at("PATH") == "/bin:/usr/bin");
            }
            // Row 1.20: git and ssh never prompt and ask no credential helper, as in v1.
            CHECK(env.count("GIT_TERMINAL_PROMPT") == 1 && env.at("GIT_TERMINAL_PROMPT") == "0");
            CHECK(env.count("GIT_ASKPASS") == 1 && env.at("GIT_ASKPASS") == "/usr/bin/false");
            CHECK(env.count("SSH_ASKPASS") == 1 && env.at("SSH_ASKPASS") == "/usr/bin/false");
            CHECK(env.count("GIT_CONFIG_COUNT") == 1 && env.at("GIT_CONFIG_COUNT") == "1");
            CHECK(env.count("GIT_CONFIG_KEY_0") == 1 && env.at("GIT_CONFIG_KEY_0") == "credential.helper");
            CHECK(env.count("GIT_CONFIG_VALUE_0") == 1 && env.at("GIT_CONFIG_VALUE_0").empty());
            if (c.harness == Harness::Grok) {
                CHECK(env.at("GROK_MAX_MCP_OUTPUT_BYTES") == "131072");
                CHECK(env.at("GROK_AGENT") == "nexus-conversation");
            }
            const bool uses_login_home = c.harness == Harness::Claude && admin;
            CHECK(env.at("HOME") == (uses_login_home ? engine.at("HOME") : account_home));
            CHECK(env.at("XDG_CONFIG_HOME") == (uses_login_home ? engine.at("XDG_CONFIG_HOME") : account_home + "/.config"));
            CHECK(env.at("XDG_DATA_HOME") == (uses_login_home ? engine.at("XDG_DATA_HOME") : account_home + "/.local/share"));
            CHECK(env.at("XDG_CACHE_HOME") == (uses_login_home ? engine.at("XDG_CACHE_HOME") : account_home + "/.cache"));
            CHECK(env.at("XDG_STATE_HOME") == (uses_login_home ? engine.at("XDG_STATE_HOME") : account_home + "/.local/state"));
            CHECK(env.at("TMPDIR").rfind(account_home + "/", 0) == 0);
        }
    }
    std::printf("  PASS test_driver_env_allow_list_per_harness_and_seat\n");
#endif
}

// Row 1.20: add_no_keychain_git_env's rule, as v1's no_keychain_env and noKeychainGitEnv: the no-prompt names always;
// the empty credential.helper after the pairs already given; not again when the last credential.helper there is
// already the empty one; and a count that is not 1 to 4 digits dropped with the pairs before it is added.
void test_no_keychain_git_env_rules() {
    std::printf("  [drivers] test_no_keychain_git_env_rules\n");
    {
        std::map<std::string, std::string> env;
        add_no_keychain_git_env(env);
        const std::map<std::string, std::string> want = {
            {"GIT_ASKPASS", "/usr/bin/false"}, {"GIT_CONFIG_COUNT", "1"}, {"GIT_CONFIG_KEY_0", "credential.helper"},
            {"GIT_CONFIG_VALUE_0", ""}, {"GIT_TERMINAL_PROMPT", "0"}, {"SSH_ASKPASS", "/usr/bin/false"},
        };
        CHECK(env == want);
        add_no_keychain_git_env(env);  // once: the last helper is already the empty one
        CHECK(env == want);
    }
    {
        std::map<std::string, std::string> env = {
            {"GIT_CONFIG_COUNT", "2"}, {"GIT_CONFIG_KEY_0", "credential.helper"}, {"GIT_CONFIG_VALUE_0", "osxkeychain"},
            {"GIT_CONFIG_KEY_1", "core.hooksPath"}, {"GIT_CONFIG_VALUE_1", "/guard/git-hooks"},
        };
        add_no_keychain_git_env(env);
        CHECK(env.at("GIT_CONFIG_COUNT") == "3");
        CHECK(env.at("GIT_CONFIG_KEY_2") == "credential.helper" && env.at("GIT_CONFIG_VALUE_2").empty());
        CHECK(env.at("GIT_CONFIG_VALUE_0") == "osxkeychain" && env.at("GIT_CONFIG_VALUE_1") == "/guard/git-hooks");
    }
    {
        std::map<std::string, std::string> env = {
            {"GIT_CONFIG_COUNT", "1x"}, {"GIT_CONFIG_KEY_0", "credential.helper"}, {"GIT_CONFIG_VALUE_0", "store"},
        };
        add_no_keychain_git_env(env);
        CHECK(env.at("GIT_CONFIG_COUNT") == "1");
        CHECK(env.at("GIT_CONFIG_KEY_0") == "credential.helper" && env.at("GIT_CONFIG_VALUE_0").empty());
    }
    {
        std::map<std::string, std::string> env = {{"GIT_CONFIG_COUNT", "12345"}};
        add_no_keychain_git_env(env);
        CHECK(env.at("GIT_CONFIG_COUNT") == "1" && env.at("GIT_CONFIG_VALUE_0").empty());
    }
    // Mock, no vendor's, gets none of them.
    const auto mock = build_process_env(Harness::Mock, "/srv/acct", {}, true);
    CHECK(mock.count("GIT_TERMINAL_PROMPT") == 0 && mock.count("GIT_CONFIG_COUNT") == 0);
    std::printf("  PASS test_no_keychain_git_env_rules\n");
}

// Row 1.19 (v1 a6a3c4b83, drivers/rpc/test_no_keychain_cases.py and test_codex_account.py): Codex's shell drops an
// inherited GIT_CONFIG_KEY_0 and keeps the count, so its git would stop on every command; the no-keychain names go
// again, whole, through shell_environment_policy.set, walled and admin. The setting is exact, given once, and names
// the same pairs and count as the harness's own environment, so the harness and its shell agree.
void test_codex_shell_gets_no_keychain_names() {
    std::printf("  [drivers] test_codex_shell_gets_no_keychain_names\n");
    const std::string want =
        "shell_environment_policy.set={GIT_ASKPASS=\"/usr/bin/false\", GIT_CONFIG_COUNT=\"1\", "
        "GIT_CONFIG_KEY_0=\"credential.helper\", GIT_CONFIG_VALUE_0=\"\", GIT_TERMINAL_PROMPT=\"0\", "
        "SSH_ASKPASS=\"/usr/bin/false\"}";
    CHECK(codex_shell_git_setting({}) == want);
    auto given_once = [&](const std::vector<std::string>& argv) {
        std::size_t n = 0;
        for (std::size_t i = 0; i < argv.size(); ++i) {
            if (argv[i].rfind("shell_environment_policy", 0) != 0) continue;
            ++n;
            CHECK(i > 0 && argv[i - 1] == "-c");
            CHECK(argv[i] == want);
        }
        return n == 1;
    };
    WallOptions admin;
    admin.admin = true;
    CHECK(given_once(codex_config_overrides(admin, "", "", true)));
    WallOptions walled;
    walled.limited = true;
    walled.cwd = "/srv/work/ai";
    CHECK(given_once(codex_config_overrides(walled, "", "", false)));
    WallOptions plain;  // neither admin nor limited
    plain.limited = false;
    CHECK(given_once(codex_config_overrides(plain, "", "", false)));

    // Codex's own sandbox is off for every one of them, a limited AI too: the wall is round the whole process, and macOS
    // refuses a sandbox inside it, so with workspace-write no command of a limited AI ran.
    for (const WallOptions& w : {admin, walled, plain}) {
        const auto argv = codex_config_overrides(w, "", "", false);
        CHECK(std::count(argv.begin(), argv.end(), "sandbox_mode=\"danger-full-access\"") == 1);
        for (const auto& a : argv) CHECK(a.find("workspace") == std::string::npos);
    }

    HarnessLaunchOptions opts;
    opts.harness = Harness::Codex;
    opts.binary = "/usr/bin/codex";
    opts.account_home = "/srv/codex";
    opts.wall.admin = true;
    HarnessLaunchSpec spec;
    CHECK(build_launch_spec(opts, spec).is_ok());
    CHECK(given_once(spec.argv));
    // The harness's own environment, as build_process_env gives Codex, carries the same pairs and count.
    const auto env = build_process_env(Harness::Codex, "/srv/codex", {}, true);
    CHECK(env.at("GIT_CONFIG_COUNT") == "1");
    CHECK(env.at("GIT_CONFIG_KEY_0") == "credential.helper" && env.at("GIT_CONFIG_VALUE_0").empty());
    // Signing in runs no shell: the login command line is left as it was.
    opts.login = true;
    CHECK(build_launch_spec(opts, spec).is_ok());
    for (const auto& a : spec.argv) CHECK(a.rfind("shell_environment_policy", 0) != 0);
    std::printf("  PASS test_codex_shell_gets_no_keychain_names\n");
}

// Row 1.13: Claude's permission bypass is given only behind the guard. claude_turn_flags' two lists exactly; the
// launch spec of an admin seat and of a seat the engine's wall wraps carries the bypass, one with neither does not;
// through start_driver, the admin seat starts with it and no wall, a walled seat starts with it only through the
// wall wrapper (which sees walled_by_engine), a wrapper that refuses starts nothing, and with no wrapper at all a
// non-admin Claude seat is refused and nothing is spawned.
void test_claude_bypass_only_behind_the_wall() {
    std::printf("  [drivers] test_claude_bypass_only_behind_the_wall\n");
    const std::vector<std::string> always = {"--include-partial-messages", "--setting-sources=",
                                             "--permission-prompts=none"};
    std::vector<std::string> unguarded = always;
    unguarded.push_back("--permission-mode=dontAsk");
    std::vector<std::string> guarded = always;
    guarded.push_back("--permission-mode=bypassPermissions");
    guarded.push_back("--allow-dangerously-skip-permissions");
    CHECK(claude_turn_flags(ClaudePermissionGuard::none) == unguarded);
    CHECK(claude_turn_flags(ClaudePermissionGuard::admin_seat) == guarded);
    CHECK(claude_turn_flags(ClaudePermissionGuard::engine_wall) == guarded);
    // wraps_command: a different program first and the command's arguments as the tail; nothing else.
    const std::vector<std::string> bare = {"/opt/vendor/bin/claude", "--print", "--model", "m"};
    CHECK(wraps_command(bare, {"/usr/bin/sandbox-exec", "-p", "(profile)", "--", "/opt/vendor/bin/claude", "--print",
                               "--model", "m"}));
    CHECK(wraps_command(bare, {"/opt/nexus/nexus-wall-exec", "--plan-fd", "7", "--", "/real/claude", "--print",
                               "--model", "m"}));
    CHECK(!wraps_command(bare, bare));
    CHECK(!wraps_command(bare, {"/opt/vendor/bin/claude", "--print", "--model", "m", "--extra"}));
    CHECK(!wraps_command(bare, {"/usr/bin/env", "/opt/vendor/bin/claude", "--print", "--model", "other"}));
    CHECK(!wraps_command(bare, {"/usr/bin/sandbox-exec", "--model", "m"}));

    auto has = [](const std::vector<std::string>& argv, const std::string& a) {
        return std::find(argv.begin(), argv.end(), a) != argv.end();
    };
    auto bypassed = [&](const std::vector<std::string>& argv) {
        return has(argv, "--permission-mode=bypassPermissions") && has(argv, "--allow-dangerously-skip-permissions");
    };
    auto unbypassed = [&](const std::vector<std::string>& argv) {
        return !has(argv, "--permission-mode=bypassPermissions") && !has(argv, "--allow-dangerously-skip-permissions") &&
               !has(argv, "--dangerously-skip-permissions");
    };
    {
        HarnessLaunchOptions o;
        o.harness = Harness::Claude;
        o.binary = "/opt/vendor/bin/claude";
        o.account_home = "/srv/acct";
        HarnessLaunchSpec spec;
        CHECK(build_launch_spec(o, spec).is_ok());
        CHECK(unbypassed(spec.argv));
        CHECK(has(spec.argv, "--include-partial-messages") && has(spec.argv, "--permission-prompts=none") &&
              has(spec.argv, "--setting-sources="));
        // The unguarded turn names its mode: never left to the CLI's default, which may be 'auto'.
        CHECK(has(spec.argv, "--permission-mode=dontAsk"));
        o.wall.admin = true;
        CHECK(build_launch_spec(o, spec).is_ok());
        CHECK(bypassed(spec.argv));
        o.wall.admin = false;
        o.walled_by_engine = true;
        CHECK(build_launch_spec(o, spec).is_ok());
        CHECK(bypassed(spec.argv));
        // The version check and the sign-in take none of them.
        o.check = true;
        CHECK(build_launch_spec(o, spec).is_ok());
        CHECK(unbypassed(spec.argv) && !has(spec.argv, "--include-partial-messages"));
        o.check = false;
        o.login = true;
        CHECK(build_launch_spec(o, spec).is_ok());
        CHECK(unbypassed(spec.argv) && !has(spec.argv, "--include-partial-messages"));
    }

    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "claude-guard", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok());  // no wall wrapper yet
    mgr->set_admin_authority([](const std::string& ai) { return ai == "admin-ai"; });
    auto claude_cfg = [](const char* sid, const char* ai) {
        SessionConfig c;
        c.session_id = sid;
        c.ai_name = ai;
        c.harness = Harness::Claude;
        c.binary = "/opt/vendor/bin/claude";
        c.account_home = "/srv/acct";
        return c;
    };

    // No wall wrapper: a non-admin Claude seat never starts.
    CHECK(mgr->create_or_update_session(claude_cfg("c-nowall", "walled-ai")).is_ok());
    CHECK(mgr->start_driver("c-nowall").code() == st::Status::Code::Refused);
    CHECK(host.spawned_specs().empty());

    // The admin seat: unwalled by design, and bypassed.
    CHECK(mgr->create_or_update_session(claude_cfg("c-admin", "admin-ai")).is_ok());
    CHECK(mgr->start_driver("c-admin").is_ok());
    CHECK(host.spawned_specs().size() == 1);
    if (host.spawned_specs().size() == 1) CHECK(bypassed(host.spawned_specs()[0].argv));

    // A walled seat: bypassed only because the wrapper wraps it.
    int wraps = 0;
    bool saw_walled_flag = false;
    bool refuse = false;
    mgr->set_wall_wrapper([&](const SessionConfig&, const HarnessLaunchOptions& lo, std::vector<std::string>& argv,
                              std::vector<int>&) {
        ++wraps;
        saw_walled_flag = lo.walled_by_engine && !lo.wall.admin;
        if (refuse) return Status::refused("wall refused: test");
        argv.insert(argv.begin(), "/test/wall-exec");
        return Status::ok();
    });
    CHECK(mgr->create_or_update_session(claude_cfg("c-walled", "walled-ai")).is_ok());
    CHECK(mgr->start_driver("c-walled").is_ok());
    CHECK(wraps == 1 && saw_walled_flag);
    CHECK(host.spawned_specs().size() == 2);
    if (host.spawned_specs().size() == 2) {
        const auto& argv = host.spawned_specs()[1].argv;
        CHECK(!argv.empty() && argv[0] == "/test/wall-exec");
        CHECK(bypassed(argv));
    }
    // A wrapper that returns ok but leaves the command as it was: the start is refused and nothing is spawned.
    {
        int noop_calls = 0;
        mgr->set_wall_wrapper([&](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>&,
                                  std::vector<int>&) {
            ++noop_calls;
            return Status::ok();
        });
        CHECK(mgr->create_or_update_session(claude_cfg("c-noop", "walled-ai")).is_ok());
        const Status noop = mgr->start_driver("c-noop");
        CHECK(noop.code() == st::Status::Code::Refused);
        CHECK(noop.message().find("returned without wrapping") != std::string::npos);
        CHECK(noop_calls == 1);
        CHECK(host.spawned_specs().size() == 2);
        CHECK(!mgr->session("c-noop")->driver_alive && !mgr->session("c-noop")->durable_live);
        mgr->set_wall_wrapper([&](const SessionConfig&, const HarnessLaunchOptions& lo, std::vector<std::string>& argv,
                                  std::vector<int>&) {
            ++wraps;
            saw_walled_flag = lo.walled_by_engine && !lo.wall.admin;
            if (refuse) return Status::refused("wall refused: test");
            argv.insert(argv.begin(), "/test/wall-exec");
            return Status::ok();
        });
    }
    // A wrapper that cannot build the wall: nothing starts.
    refuse = true;
    CHECK(mgr->create_or_update_session(claude_cfg("c-refused", "walled-ai")).is_ok());
    CHECK(!mgr->start_driver("c-refused").is_ok());
    CHECK(wraps == 2);
    CHECK(host.spawned_specs().size() == 2);
    CHECK(!mgr->session("c-refused")->driver_alive);
    std::printf("  PASS test_claude_bypass_only_behind_the_wall\n");
}

// Row 1.13, partial messages through the session (the mock process seam, recorded stream-json lines): the deltas of
// one reply arrive across three polls and the growing text grows in order; the complete assistant message and the
// result that follow do not add it again, so the transcript holds the reply once. A turn cut mid-stream keeps what
// had arrived.
void test_claude_partial_messages_stream_through_session() {
    std::printf("  [drivers] test_claude_partial_messages_stream_through_session\n");
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "claude-stream", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "srv1", "/srv", mgr).is_ok());
    SessionConfig cfg;
    cfg.session_id = "c-stream";
    cfg.ai_name = "rowan";
    cfg.harness = Harness::Claude;
    cfg.binary = "/opt/vendor/bin/claude";
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    CHECK(mgr->submit_prompt("c-stream", "say hello", nullptr, false).is_ok());
    CHECK(mgr->session("c-stream")->open_turn == 1);

    auto delta = [](const char* text) {
        return std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") +
               text + R"("}}})";
    };
    auto ai_texts = [&]() {
        std::vector<std::string> out;
        for (const auto& item : mgr->session("c-stream")->transcript) {
            if (item.kind == SessionSnapshot::TranscriptItem::Kind::AiText) out.push_back(item.text);
        }
        return out;
    };
    std::uint64_t now = 1000;
    host.enqueue_stdout_all(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"msg_1"}}})");
    host.enqueue_stdout_all(delta("Hel"));
    CHECK(mgr->poll_session("c-stream", 0, ++now).is_ok());
    CHECK(mgr->session("c-stream")->growing_text == "Hel");
    host.enqueue_stdout_all(delta("lo, "));
    CHECK(mgr->poll_session("c-stream", 0, ++now).is_ok());
    CHECK(mgr->session("c-stream")->growing_text == "Hello, ");
    host.enqueue_stdout_all(delta("world"));
    CHECK(mgr->poll_session("c-stream", 0, ++now).is_ok());
    CHECK(mgr->session("c-stream")->growing_text == "Hello, world");
    host.enqueue_stdout_all(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
    host.enqueue_stdout_all(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
    host.enqueue_stdout_all(R"({"type":"assistant","parent_tool_use_id":null,"message":{"id":"msg_1","content":[{"type":"text","text":"Hello, world"}]}})");
    host.enqueue_stdout_all(R"({"type":"result","subtype":"success","is_error":false,"result":"Hello, world"})");
    CHECK(mgr->poll_session("c-stream", 0, ++now).is_ok());
    CHECK(mgr->session("c-stream")->open_turn == 0);
    {
        const auto texts = ai_texts();
        CHECK(texts.size() == 1);
        CHECK(!texts.empty() && texts[0] == "Hello, world");
    }

    // Cut mid-stream: what arrived stays.
    CHECK(mgr->submit_prompt("c-stream", "and again", nullptr, false).is_ok());
    CHECK(mgr->session("c-stream")->open_turn == 2);
    host.enqueue_stdout_all(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"msg_2"}}})");
    host.enqueue_stdout_all(delta("half a "));
    host.enqueue_stdout_all(delta("reply"));
    CHECK(mgr->poll_session("c-stream", 0, ++now).is_ok());
    CHECK(mgr->session("c-stream")->growing_text == "half a reply");
    CHECK(mgr->handle_driver_crash("c-stream", "cut mid-stream").is_ok());
    CHECK(mgr->session("c-stream")->open_turn == 0);
    {
        const auto texts = ai_texts();
        CHECK(texts.size() == 2);
        CHECK(texts.size() == 2 && texts[0] == "Hello, world" && texts[1] == "half a reply");
    }
    std::printf("  PASS test_claude_partial_messages_stream_through_session\n");
}

// PR #1270 clearing review, note 1: a Mock driver is never walled, so starting one for a non-admin session is
// refused unless this library was built with NEXUS_DRIVERS_MOCK_HARNESS (the test variant, nexus_app_drivers_mock_on).
// app_drivers_mock_refused runs this against the library as shipped (expect_allowed false); app_drivers_unit runs it
// against the test variant (expect_allowed true), the reversed witness that the compile flag, and nothing in the
// session, is what decides. In both builds the admin seat may start Mock.
void test_mock_harness_gate(bool expect_allowed) {
    CHECK(DriverSessionManager::mock_harness_allowed_in_build() == expect_allowed);
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "mockgate", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "srv1", "/srv", mgr).is_ok());
    mgr->set_admin_authority([](const std::string& ai) { return ai == "admin-ai"; });

    SessionConfig cfg;
    cfg.session_id = "mock-seat";
    cfg.ai_name = "walled-ai";
    cfg.harness = Harness::Mock;
    cfg.binary = "/bin/mock";
    CHECK(mgr->create_or_update_session(cfg).is_ok());

    const Status started = mgr->start_driver("mock-seat");
    if (expect_allowed) {
        CHECK(started.is_ok());
        CHECK(host.spawned_specs().size() == 1);
        CHECK(mgr->session("mock-seat")->driver_alive);
    } else {
        CHECK(started.code() == st::Status::Code::Refused);
        CHECK(started.message().find("mock harness refused") != std::string::npos);
        CHECK(host.spawned_specs().empty());
        CHECK(!mgr->session("mock-seat")->driver_alive);
        CHECK(!mgr->session("mock-seat")->durable_live);
        // Every way to a start goes through the same gate: another AI's prompt is refused too, the
        // person's is kept in the queue, and still nothing is spawned.
        CHECK(!mgr->submit_prompt("mock-seat", "hello", nullptr, true).is_ok());
        CHECK(mgr->submit_prompt("mock-seat", "hello", nullptr, false).is_ok());
        CHECK(mgr->session("mock-seat")->queue.size() == 1 && mgr->session("mock-seat")->open_turn == 0);
        CHECK(host.spawned_specs().empty());
        CHECK(!mgr->session("mock-seat")->durable_live);
    }

    // The admin seat is unwalled anyway: its Mock session starts in either build.
    const std::size_t before = host.spawned_specs().size();
    SessionConfig admin_cfg = cfg;
    admin_cfg.session_id = "mock-admin";
    admin_cfg.ai_name = "admin-ai";
    CHECK(mgr->create_or_update_session(admin_cfg).is_ok());
    CHECK(mgr->start_driver("mock-admin").is_ok());
    CHECK(host.spawned_specs().size() == before + 1);
    CHECK(mgr->session("mock-admin")->driver_alive);

    std::printf("  PASS test_mock_harness_gate (%s build)\n", expect_allowed ? "test" : "shipped");
}

// PR #1334: start_driver fails closed. A non-admin, non-Mock session with no wall wrapper (the engine's is set at
// open and cleared first in close()) is refused with nothing written or spawned; setting a wall lets the same session
// start, and the admin seat (the human, by design) starts with none. Runs in both builds: the gate is not the flag's.
void test_fail_closed_without_a_wall() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "failclosed", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok());  // no wall wrapper
    mgr->set_admin_authority([](const std::string& ai) { return ai == "admin-ai"; });

    SessionConfig cfg;
    cfg.session_id = "walled-seat";
    cfg.ai_name = "walled-ai";
    cfg.harness = Harness::Claude;
    cfg.binary = "/bin/claude";
    CHECK(mgr->create_or_update_session(cfg).is_ok());

    const Status started = mgr->start_driver("walled-seat");
    CHECK(started.code() == st::Status::Code::Refused);
    CHECK(started.message().find("no wall is set") != std::string::npos);
    CHECK(host.spawned_specs().empty());
    CHECK(!mgr->session("walled-seat")->driver_alive);
    CHECK(!mgr->session("walled-seat")->durable_live);
    // The prompt path reaches the same gate: another AI's is refused, the person's is kept, and neither starts one.
    CHECK(!mgr->submit_prompt("walled-seat", "hello", nullptr, true).is_ok());
    CHECK(mgr->submit_prompt("walled-seat", "hello", nullptr, false).is_ok());
    CHECK(mgr->session("walled-seat")->queue.size() == 1 && mgr->session("walled-seat")->open_turn == 0);
    CHECK(host.spawned_specs().empty());
    CHECK(!mgr->session("walled-seat")->durable_live);

    // Reversed witness: with a wall set, the same session starts, and the wall saw it.
    int wall_calls = 0;
    mgr->set_wall_wrapper([&](const SessionConfig& c, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                              std::vector<int>&) {
        if (c.session_id == "walled-seat") ++wall_calls;
        argv.insert(argv.begin(), {"/test/wall-exec", "--"});
        return Status::ok();
    });
    CHECK(mgr->start_driver("walled-seat").is_ok());
    CHECK(wall_calls == 1);
    CHECK(host.spawned_specs().size() == 1);

    // Clearing the wall (what close() does) refuses the next start again.
    mgr->set_wall_wrapper(nullptr);
    SessionConfig second = cfg;
    second.session_id = "walled-seat-2";
    CHECK(mgr->create_or_update_session(second).is_ok());
    CHECK(mgr->start_driver("walled-seat-2").code() == st::Status::Code::Refused);
    CHECK(host.spawned_specs().size() == 1);

    // The admin seat runs as the human by design: it starts with no wall.
    SessionConfig admin_cfg = cfg;
    admin_cfg.session_id = "admin-seat";
    admin_cfg.ai_name = "admin-ai";
    CHECK(mgr->create_or_update_session(admin_cfg).is_ok());
    CHECK(mgr->start_driver("admin-seat").is_ok());
    CHECK(host.spawned_specs().size() == 2);

#if !defined(_WIN32)
    // All five harnesses need a wall for ordinary seats. The three room harnesses also need one for admins.
    TempDir vendor_fixture("vendor-wall");
    struct WallCase {
        Harness harness;
        bool admin;
    };
    const WallCase cases[] = {
        {Harness::Claude, false}, {Harness::Codex, false}, {Harness::Antigravity, false},
        {Harness::Grok, false},   {Harness::Muse, false},  {Harness::Antigravity, true},
        {Harness::Grok, true},    {Harness::Muse, true},
    };
    for (const auto& seat : cases) {
        const Harness harness = seat.harness;
        const std::string vendor(harness_name(harness));
        SessionConfig vendor_cfg = seat.admin ? admin_cfg : cfg;
        vendor_cfg.harness = harness;
        vendor_cfg.session_id = (seat.admin ? "admin-" : "walled-") + vendor;
        vendor_cfg.binary = "/test/bin/" + vendor;
        vendor_cfg.account_home = (vendor_fixture.path / vendor_cfg.session_id / "seat").string();
        vendor_cfg.project_dir = (vendor_fixture.path / "checkout").string();
        vendor_cfg.include_project_tools = false;
        fs::create_directories(vendor_cfg.account_home);
        fs::create_directories(vendor_cfg.project_dir);
        CHECK(mgr->create_or_update_session(vendor_cfg).is_ok());
        CHECK(mgr->seat_is_admin(vendor_cfg.ai_name) == seat.admin);
        const auto spawns_before = host.spawned_specs().size();
        const Status without_wall = mgr->start_driver(vendor_cfg.session_id);
        CHECK(without_wall.code() == st::Status::Code::Refused);
        CHECK(host.spawned_specs().size() == spawns_before);
        CHECK(!mgr->session(vendor_cfg.session_id)->durable_live);

        // An installed wrapper that reports success without changing argv must fail before spawn or persistence.
        int noop_calls = 0;
        mgr->set_wall_wrapper([&](const SessionConfig&, const HarnessLaunchOptions& options,
                                  std::vector<std::string>&, std::vector<int>&) {
            CHECK(options.harness == harness && options.walled_by_engine);
            ++noop_calls;
            return Status::ok();
        });
        const Status noop = mgr->start_driver(vendor_cfg.session_id);
        CHECK(noop_calls == 1);
        CHECK(noop.code() == st::Status::Code::Refused);
        CHECK(noop.message().find("returned without wrapping") != std::string::npos);
        CHECK(host.spawned_specs().size() == spawns_before);
        CHECK(!mgr->session(vendor_cfg.session_id)->driver_alive);
        CHECK(!mgr->session(vendor_cfg.session_id)->durable_live);

        int vendor_wall_calls = 0;
        mgr->set_wall_wrapper([&](const SessionConfig& session, const HarnessLaunchOptions& options,
                                  std::vector<std::string>& argv, std::vector<int>&) {
            CHECK(session.session_id == vendor_cfg.session_id);
            CHECK(options.harness == harness && options.walled_by_engine);
            ++vendor_wall_calls;
            argv.insert(argv.begin(), {"/test/wall-exec", "--"});
            return Status::ok();
        });
        CHECK(mgr->start_driver(vendor_cfg.session_id).is_ok());
        mgr->set_wall_wrapper(nullptr);
        CHECK(vendor_wall_calls == 1);
        CHECK(host.spawned_specs().size() == spawns_before + 1);
        const auto& argv = host.spawned_specs().back().argv;
        CHECK(argv.size() >= 3 && argv[0] == "/test/wall-exec" && argv[1] == "--");
        CHECK(std::find(argv.begin(), argv.end(), vendor_cfg.binary) != argv.end());
    }

    // The program of a look at an account's usage (look_launch) is walled where its driver is: the admin's Antigravity
    // too, and only the admin's Codex runs without one.
    const WallCase looks[] = {{Harness::Codex, false}, {Harness::Codex, true},
                              {Harness::Antigravity, false}, {Harness::Antigravity, true}};
    for (const auto& seat : looks) {
        const std::string vendor(harness_name(seat.harness));
        const bool walled = !seat.admin || seat.harness == Harness::Antigravity;
        SessionConfig look_cfg = seat.admin ? admin_cfg : cfg;
        look_cfg.harness = seat.harness;
        look_cfg.session_id = (seat.admin ? "look-admin-" : "look-walled-") + vendor;
        look_cfg.binary = "/test/bin/" + vendor;
        look_cfg.account_home = (vendor_fixture.path / look_cfg.session_id / "seat").string();
        look_cfg.project_dir = (vendor_fixture.path / "checkout").string();
        fs::create_directories(look_cfg.account_home);
        CHECK(mgr->create_or_update_session(look_cfg).is_ok());
        LookLaunch bare;
        CHECK(mgr->look_launch(look_cfg.session_id, bare).is_ok() == !walled);

        int calls = 0;
        bool wraps = false;
        mgr->set_wall_wrapper([&](const SessionConfig&, const HarnessLaunchOptions& options,
                                  std::vector<std::string>& argv, std::vector<int>&) {
            CHECK(options.walled_by_engine && !options.wall.admin);
            ++calls;
            if (wraps) argv.insert(argv.begin(), {"/test/wall-exec", "--"});
            return Status::ok();
        });
        LookLaunch noop;
        CHECK(mgr->look_launch(look_cfg.session_id, noop).is_ok() == !walled);
        wraps = true;
        LookLaunch look;
        CHECK(mgr->look_launch(look_cfg.session_id, look).is_ok());
        mgr->set_wall_wrapper(nullptr);
        CHECK(calls == (walled ? 2 : 0));
        CHECK(!look.spec.argv.empty() && (look.spec.argv.front() == "/test/wall-exec") == walled);
    }
#endif

    std::printf("  PASS test_fail_closed_without_a_wall\n");
}

// #1334 cold read, finding 1: admin is the authority's answer, never the stored record's. A record rewritten to say
// "admin":true (a store write, a restore, a migration bug) for a non-admin AI starts walled; with "harness":"mock"
// too it is refused in the shipped library. With no authority at all, every AI is non-admin.
void test_admin_from_authority_not_record() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "rec", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    {
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "g", "/srv", mgr).is_ok());
        SessionConfig cfg;
        cfg.session_id = "s1";
        cfg.ai_name = "walled-ai";
        cfg.harness = Harness::Claude;
        cfg.binary = "/bin/claude";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        cfg.session_id = "s1-mock";
        cfg.harness = Harness::Mock;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
    }
    // The tamper: "admin":true written into each record (the record carries no admin field of its own any more).
    for (const char* id : {"s1", "s1-mock"}) {
        auto rec = store->get(std::string(DriverSessionManager::kSessionKind), id);
        CHECK(rec.has_value());
        if (!rec.has_value()) continue;
        std::string text(rec->value.begin(), rec->value.end());
        CHECK(text.find("\"admin\"") == std::string::npos);
        const std::string anchor_text = "\"ai_name\":\"walled-ai\"";
        const std::size_t at = text.find(anchor_text);
        CHECK(at != std::string::npos);
        if (at == std::string::npos) continue;
        text.insert(at + anchor_text.size(), ",\"admin\":true");
        CHECK(store->transact([&](st::Transaction& tx) {
            return tx.put(std::string(DriverSessionManager::kSessionKind), id, st::Bytes(text.begin(), text.end()),
                          st::SchemaVersion{1, 0, 1});
        }).is_ok());
    }
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(DriverSessionManager::open(*store, host, "g", "/srv", mgr).is_ok());
    mgr->set_admin_authority([](const std::string& ai) { return ai == "admin-ai"; });
    int wall_calls = 0;
    mgr->set_wall_wrapper([&](const SessionConfig&, const HarnessLaunchOptions& lo, std::vector<std::string>& argv,
                              std::vector<int>&) {
        ++wall_calls;
        CHECK(!lo.wall.admin);
        argv.insert(argv.begin(), {"/test/wall-exec", "--"});
        return Status::ok();
    });
    CHECK(!mgr->seat_is_admin("walled-ai"));
    CHECK(mgr->start_driver("s1").is_ok());
    CHECK(wall_calls == 1);  // walled, whatever the record says
    CHECK(host.spawned_specs().size() == 1);
    if (!DriverSessionManager::mock_harness_allowed_in_build()) {
        const Status m = mgr->start_driver("s1-mock");
        CHECK(m.code() == st::Status::Code::Refused);
        CHECK(m.message().find("mock harness refused") != std::string::npos);
        CHECK(host.spawned_specs().size() == 1);
    }
    // No authority: nobody is admin. Reversed witness: the authority naming this AI is what makes it admin.
    mgr->set_admin_authority(nullptr);
    CHECK(!mgr->seat_is_admin("admin-ai"));
    mgr->set_admin_authority([](const std::string& ai) { return ai == "walled-ai"; });
    CHECK(mgr->seat_is_admin("walled-ai"));
    std::printf("  PASS test_admin_from_authority_not_record\n");
}

// #1334 cold read, finding 2: a live driver keeps the decision it was started under only while that decision holds.
// Demoting its AI (the authority's answer changes) restarts it walled at the next start or prompt; changing a wall
// input through create_or_update_session restarts it at once, or is refused while a turn is open.
void test_live_driver_restarts_when_its_wall_changes() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "demote", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(DriverSessionManager::open(*store, host, "g", "/srv", mgr).is_ok());
    bool is_admin = true;
    mgr->set_admin_authority([&](const std::string& ai) { return ai == "was-admin" && is_admin; });
    int wall_calls = 0;
    mgr->set_wall_wrapper([&](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                              std::vector<int>&) {
        ++wall_calls;
        argv.insert(argv.begin(), {"/test/wall-exec", "--"});
        return Status::ok();
    });
    SessionConfig cfg;
    cfg.session_id = "s2";
    cfg.ai_name = "was-admin";
    cfg.harness = Harness::Claude;
    cfg.binary = "/bin/claude";
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    CHECK(mgr->start_driver("s2").is_ok());
    CHECK(wall_calls == 0);  // admin: unwalled, by design
    const std::int64_t admin_pid = mgr->driver_pid("s2");

    // The reader's repro: demoted, then start_driver. The unwalled driver is stopped and a walled one started.
    is_admin = false;
    CHECK(mgr->start_driver("s2").is_ok());
    CHECK(wall_calls == 1);
    CHECK(host.spawned_specs().size() == 2);
    CHECK(mgr->driver_pid("s2") != admin_pid);
    CHECK(mgr->session("s2")->driver_alive);

    // Promoted and demoted again, now reached through a prompt (no explicit start).
    is_admin = true;
    CHECK(mgr->start_driver("s2").is_ok());  // restarted unwalled
    CHECK(wall_calls == 1 && host.spawned_specs().size() == 3);
    is_admin = false;
    CHECK(mgr->submit_prompt("s2", "hello", nullptr, false).is_ok());
    CHECK(wall_calls == 2 && host.spawned_specs().size() == 4);
    CHECK(mgr->session("s2")->open_turn != 0);

    // A wall input changed while that turn is open: refused, config kept, driver untouched.
    SessionConfig moved = cfg;
    moved.project_dir = "/srv/elsewhere";
    const Status refused = mgr->create_or_update_session(moved);
    CHECK(refused.code() == st::Status::Code::Conflict);
    CHECK(mgr->session("s2")->config.project_dir.empty());
    CHECK(host.spawned_specs().size() == 4);
    CHECK(mgr->driver_pid("s2") != -1);

    // Idle (another session, no turn): the same kind of update restarts it at once, walled, under the new input.
    // A change that is not a wall input (the model) leaves the driver as it is.
    SessionConfig idle = cfg;
    idle.session_id = "s3";
    CHECK(mgr->create_or_update_session(idle).is_ok());
    CHECK(mgr->start_driver("s3").is_ok());
    CHECK(wall_calls == 3 && host.spawned_specs().size() == 5);
    const std::int64_t idle_pid = mgr->driver_pid("s3");
    SessionConfig idle_moved = idle;
    idle_moved.project_dir = "/srv/elsewhere";
    CHECK(mgr->create_or_update_session(idle_moved).is_ok());
    CHECK(wall_calls == 4 && host.spawned_specs().size() == 6);
    CHECK(mgr->driver_pid("s3") != idle_pid && mgr->session("s3")->driver_alive);
    CHECK(mgr->session("s3")->config.project_dir == "/srv/elsewhere");
    SessionConfig remodel = idle_moved;
    remodel.model = "other-model";
    CHECK(mgr->create_or_update_session(remodel).is_ok());
    CHECK(host.spawned_specs().size() == 6);
    std::printf("  PASS test_live_driver_restarts_when_its_wall_changes\n");
}

// A swap across the wall revision must refresh even an otherwise identical launch. A room harness
// runs behind the wall even for an admin, whereas an admin's own Claude remains outside it.
void test_handover_refreshes_previous_wall_version() {
    for (const auto harness : {Harness::Claude, Harness::Antigravity}) {
        TempDir home("wall-refresh");
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "wall-refresh", st::OpenOptions{}, store).is_ok());
        MockProcessHost host;
        const auto authority = [harness](const std::string&) { return harness == Harness::Antigravity; };
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "g", home.path.string(), mgr).is_ok());
        mgr->set_admin_authority(authority);
        SessionConfig cfg;
        cfg.session_id = "refresh";
        cfg.ai_name = "seat";
        cfg.harness = harness;
        cfg.binary = "/bin/fixture";
        cfg.account_home = (home.path / "account").string();
        cfg.include_project_tools = false;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        // A process still waiting for its ACP session cannot be handed over.
        const auto start_ready = [&] {
            if (harness == Harness::Antigravity) {
                open_vendor_session(*mgr, host, cfg.session_id, "refresh-acp");
            } else {
                CHECK(mgr->start_driver(cfg.session_id).is_ok());
            }
        };
        start_ready();
        std::map<std::string, HandoverProcessState> held;
        auto& state = held[cfg.session_id];
        CHECK(mgr->detach_session_for_handover(cfg.session_id, state).is_ok());
        mgr.reset();

        // The old manager wrote exactly the same fields except for this final length-prefixed field.
        constexpr std::string_view version = "7:wall-v2";
        CHECK(state.launch_key.size() > version.size());
        const auto offset = state.launch_key.size() - version.size();
        CHECK(state.launch_key.compare(offset, version.size(), version) == 0);
        state.launch_key.resize(offset);
        CHECK(open_swap_test_mgr(*store, host, "g", home.path.string(), held, mgr, {}, 0, authority).is_ok());
        CHECK(mgr->driver_pid(cfg.session_id) == -1);
        start_ready();
        CHECK(mgr->driver_pid(cfg.session_id) != state.pid);
        CHECK(host.spawned_specs().size() == 2);
        for (const auto& spec : host.spawned_specs()) {
            CHECK(!spec.argv.empty() && spec.argv.front() != cfg.binary);
        }

        // With the new decision intact, a second swap must retain the replacement.
        std::map<std::string, HandoverProcessState> refreshed;
        auto& current = refreshed[cfg.session_id];
        CHECK(mgr->detach_session_for_handover(cfg.session_id, current).is_ok());
        CHECK(current.launch_key == state.launch_key + std::string(version));
        mgr.reset();
        CHECK(open_swap_test_mgr(*store, host, "g", home.path.string(), refreshed, mgr, {}, 0, authority).is_ok());
        CHECK(mgr->driver_pid(cfg.session_id) == current.pid);
    }
}

// #1334 cold read, finding 2, handover: a held driver is adopted only under the decision it was started under, carried
// in memory in HandoverProcessState; demoted in between, or handed no decision, it is stopped, not kept.
void test_handover_keeps_only_a_matching_decision() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "swapwall", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    bool is_admin = true;
    auto authority = [&](const std::string& ai) { return ai == "was-admin" && is_admin; };
    std::map<std::string, HandoverProcessState> held;
    {
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "g", "/srv", mgr).is_ok());
        mgr->set_admin_authority(authority);
        SessionConfig cfg;
        cfg.session_id = "h1";
        cfg.ai_name = "was-admin";
        cfg.harness = Harness::Claude;
        cfg.binary = "/bin/claude";
        cfg.read_dirs = {"/srv/read-first", "/srv/read-second"};
        cfg.keep_out = {"/srv/keep-out"};
        cfg.deny_write = {"/srv/read-only"};
        cfg.net_tcp.emplace();
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        cfg.session_id = "h2";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        CHECK(mgr->start_driver("h1").is_ok());
        CHECK(mgr->start_driver("h2").is_ok());
        CHECK(mgr->detach_session_for_handover("h1", held["h1"]).is_ok());
        CHECK(mgr->detach_session_for_handover("h2", held["h2"]).is_ok());
        CHECK(!held["h1"].launch_key.empty());
    }
    {
        std::unique_ptr<DriverSessionManager> mgr;
        const std::map<std::string, HandoverProcessState> aliases{{"h1", held["h1"]}, {"h2", held["h1"]}};
        CHECK(open_swap_test_mgr(*store, host, "g", "/srv", aliases, mgr, {}, 0, authority).code() ==
              st::Status::Code::Conflict);
        CHECK(!mgr);
    }

    const std::string session_kind(DriverSessionManager::kSessionKind);
    const auto load_h1 = [&]() {
        const auto record = store->get(session_kind, "h1");
        CHECK(record.has_value());
        JsonValue doc;
        CHECK(parse_json(std::string(record->value.begin(), record->value.end()), doc).is_ok());
        CHECK(doc.is_object());
        return doc;
    };
    JsonValue stale = load_h1();
    (*stale.as_object_mut())["durable_live"] = false;
    (*stale.as_object_mut())["driver_down"] = true;
    (*stale.as_object_mut())["last_exit_status"] = JsonValue(42);
    const std::string stale_json = stale.dump();
    const st::Bytes stale_bytes(stale_json.begin(), stale_json.end());
    CHECK(store->transact([&](st::Transaction& tx) {
        auto status = tx.put(session_kind, "h1", stale_bytes, st::SchemaVersion{1, 1, 1});
        if (!status.is_ok()) return status;
        return tx.put(session_kind, "h1-alias", stale_bytes, st::SchemaVersion{1, 1, 1});
    }).is_ok());

    // Witness: the decision still holds, so the swap adopts h1.
    {
        std::unique_ptr<DriverSessionManager> mgr;
        std::map<std::string, HandoverProcessState> one{{"h1", held["h1"]}};
        CHECK(open_swap_test_mgr(*store, host, "g", "/srv", one, mgr, {}, 0, authority).is_ok());
        CHECK(mgr->session("h1")->driver_alive);
        CHECK(mgr->driver_pid("h1") == held["h1"].pid);
        CHECK(!mgr->session("h1-alias"));
        CHECK(!store->get(session_kind, "h1-alias"));
        const JsonValue adopted = load_h1();
        CHECK(adopted.get_bool("durable_live") == true);
        CHECK(adopted.get_bool("driver_down") == false);
        CHECK(adopted.get("last_exit_status") == nullptr);
        const auto& cfg = mgr->session("h1")->config;
        CHECK(cfg.read_dirs.size() == 2 && cfg.read_dirs.front() == "/srv/read-first");
        CHECK(cfg.keep_out.size() == 1 && cfg.keep_out.front() == "/srv/keep-out");
        CHECK(cfg.deny_write.size() == 1 && cfg.deny_write.front() == "/srv/read-only");
        CHECK(cfg.net_tcp && cfg.net_tcp->empty());
        CHECK(mgr->reattach_held_driver("h2", held["h1"], 0).code() == st::Status::Code::Conflict);
        CHECK(mgr->detach_session_for_handover("h1", held["h1"]).is_ok());
    }
    // Demoted between detach and adopt: neither the swap nor reattach keeps the unwalled process.
    is_admin = false;
    {
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_swap_test_mgr(*store, host, "g", "/srv", held, mgr, {}, 0, authority).is_ok());
        CHECK(!mgr->session("h1")->driver_alive);
        CHECK(mgr->driver_pid("h1") == -1);
        CHECK(!mgr->session("h2")->driver_alive);
        // reattach_held_driver, the other door, refuses too (and stops what it would have adopted).
        const Status rs = mgr->reattach_held_driver("h2", held["h2"], 0);
        CHECK(rs.code() == st::Status::Code::Refused);
        CHECK(mgr->driver_pid("h2") == -1);
    }
    // No decision handed over at all (an older manager, a hand-built state): stopped as well, even as admin.
    is_admin = true;
    {
        HandoverProcessState bare = held["h1"];
        bare.launch_key.clear();
        std::unique_ptr<DriverSessionManager> mgr;
        std::map<std::string, HandoverProcessState> one{{"h1", bare}};
        CHECK(open_swap_test_mgr(*store, host, "g", "/srv", one, mgr, {}, 0, authority).is_ok());
        CHECK(!mgr->session("h1")->driver_alive);
    }
    std::printf("  PASS test_handover_keeps_only_a_matching_decision\n");
}

void test_swap_validates_session_identity_and_launch_settings() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "swap-identity", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "g", "/srv", mgr).is_ok());
    const std::string kind(DriverSessionManager::kSessionKind);
    std::map<std::string, HandoverProcessState> held;
    SessionConfig cfg;
    cfg.ai_name = "fixture";
    cfg.harness = Harness::Claude;
    cfg.binary = "/bin/claude";
    cfg.model = "first";
    cfg.max_subagents = 7;
    cfg.net_tcp = std::vector<std::string>{"443", "8443"};
    for (const std::string id : {"good", "foreign", "thread", "limit", "model"}) {
        cfg.session_id = id;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        CHECK(mgr->submit_prompt(id, "work").is_ok());
        CHECK(mgr->begin_mcp_wait(id, "waiting").is_ok());
        CHECK(mgr->detach_session_for_handover(id, held[id]).is_ok());
        CHECK(!mgr->session(id)->driver_alive && mgr->session(id)->durable_live);
        if (id == "good") continue;
        const auto record = store->get(kind, id);
        CHECK(record.has_value());
        JsonValue doc;
        CHECK(parse_json(std::string(record->value.begin(), record->value.end()), doc).is_ok());
        auto& obj = *doc.as_object_mut();
        if (id == "foreign") obj["global_id"] = "another-server.foreign";
        if (id == "thread") obj["vendor_session_id"] = "another-thread";
        if (id == "limit") obj["max_subagents"] = JsonValue(3);
        if (id == "model") obj["model"] = "second";
        const auto json = doc.dump();
        CHECK(store->transact([&](st::Transaction& tx) {
            return tx.put(kind, id, st::Bytes(json.begin(), json.end()), st::SchemaVersion{1, 1, 1});
        }).is_ok());
    }
    mgr.reset();
    CHECK(open_swap_test_mgr(*store, host, "g", "/srv", held, mgr).is_ok());
    const auto* good = mgr->session("good");
    CHECK(good && good->driver_alive && good->open_turn == 1 && good->mcp_wait_active);
    CHECK(good->config.max_subagents == 7 && good->config.net_tcp == cfg.net_tcp);
    CHECK(mgr->driver_pid("good") == held.at("good").pid);
    CHECK(!mgr->session("foreign") && !store->get(kind, "foreign"));
    CHECK(mgr->corrupt_sessions().size() == 1 && mgr->corrupt_sessions().front().key == "foreign");
    for (const std::string id : {"thread", "limit", "model"}) {
        const auto* cut = mgr->session(id);
        CHECK(cut && !cut->driver_down && !cut->driver_alive && !cut->durable_live);
        CHECK(mgr->driver_pid(id) == -1 && cut->open_turn == 0 && cut->return_owed == 1);
        CHECK(!cut->mcp_wait_active && cut->mcp_wait_nonce.empty() && cut->mcp_wait_tool.empty());
    }
}

// v1.0.80 tests/server/drivers_functional.cpp:2833-2843. With no person waiting
// to send another prompt, a server restart must itself continue the cut turn.
void test_midturn_restart() {
    st::MemFs mem;
    const std::string prompt = "Draft a picnic list";
    const std::string id = "42";
    {
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "midturn", st::OpenOptions{}, store).is_ok());
        MockProcessHost host([](std::string_view) { return std::vector<std::string>{}; });
        std::unique_ptr<DriverSessionManager> manager;
        CHECK(open_test_mgr(*store, host, "g", "/srv", manager).is_ok());
        SessionConfig cfg;
        cfg.session_id = id;
        cfg.ai_name = "fixture";
        cfg.harness = Harness::Mock;
        cfg.binary = "/bin/mock";
        CHECK(manager->create_or_update_session(cfg).is_ok());
        CHECK(manager->submit_prompt(id, prompt).is_ok());
        CHECK(manager->session(id)->open_turn == 1 && manager->session(id)->queue.empty());
        store->abandon_lock_for_test();
    }

    mem.clean_reboot();
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "midturn", st::OpenOptions{}, store).is_ok());
    std::vector<proto::Send> sends;
    MockProcessHost host([&](std::string_view line) {
        proto::ServerMessage message;
        if (proto::decode_server_message(line, message).is_ok()) {
            if (const auto* send = std::get_if<proto::Send>(&message)) sends.push_back(*send);
        }
        return std::vector<std::string>{};
    });
    std::unique_ptr<DriverSessionManager> manager;
    CHECK(open_test_mgr(*store, host, "g", "/srv", manager).is_ok());
    CHECK(manager->session(id) != nullptr);
    for (unsigned now = 0; now <= 10000; now += 100) {
        CHECK(manager->poll_session(id, 0, now).is_ok());
    }
    std::fprintf(stderr, "automatic sends after restart: %zu\n", sends.size());
    CHECK(sends.size() == 1);
    CHECK(sends.front().turn == 2);
    CHECK(sends.front().prompt.find("The session was interrupted. Please continue") != std::string::npos);
    CHECK(sends.front().prompt.find(prompt) == std::string::npos);
    const auto& transcript = manager->session(id)->transcript;
    CHECK(transcript.size() == 2);
    CHECK(transcript.front().kind == SessionSnapshot::TranscriptItem::Kind::UserPrompt);
    CHECK(transcript.front().text == prompt);
    CHECK(transcript.back().kind == SessionSnapshot::TranscriptItem::Kind::Notice);
    CHECK(transcript.back().turn == 1 && transcript.back().text.find("could not confirm delivery") != std::string::npos);
}

void test_swap_recovers_lost_or_refused_driver() {
    for (bool adoption_refused : {false, true}) {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "swap-lost", st::OpenOptions{}, store).is_ok());
        std::vector<std::string> writes;
        MockProcessHost host([&](std::string_view line) {
            writes.emplace_back(line);
            return std::vector<std::string>{};
        });
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "g", "/srv", mgr).is_ok());
        SessionConfig cfg;
        cfg.session_id = "lost-driver";
        cfg.ai_name = "fixture";
        cfg.harness = Harness::Mock;
        cfg.binary = "/bin/mock";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        CHECK(mgr->submit_prompt(cfg.session_id, "interrupted work").is_ok());
        CHECK(mgr->submit_prompt(cfg.session_id, "queued work").is_ok());
        CHECK(mgr->session(cfg.session_id)->open_turn == 1);
        std::map<std::string, HandoverProcessState> held;
        if (adoption_refused) {
            CHECK(mgr->detach_session_for_handover(cfg.session_id, held[cfg.session_id]).is_ok());
            held.at(cfg.session_id).pid = -1;
        }
        mgr.reset();
        writes.clear();
        CHECK(open_swap_test_mgr(*store, host, "g", "/srv", held, mgr).is_ok());
        CHECK(mgr->driver_pid(cfg.session_id) == -1);
        const auto* snap = mgr->session(cfg.session_id);
        CHECK(snap != nullptr);
        CHECK(snap->open_turn == 0 && !snap->driver_down && !snap->durable_live);
        // The cut turn is told to go on, once, ahead of what waits.
        CHECK(snap->return_owed == 1 && snap->queue.size() == 2 && snap->queue.front().is_wake);
        CHECK(snap->queue.back().text == "queued work" && writes.empty());

        mgr.reset();
        CHECK(open_swap_test_mgr(*store, host, "g", "/srv", {}, mgr).is_ok());
        CHECK(mgr->session(cfg.session_id)->return_owed == 1 && mgr->session(cfg.session_id)->queue.size() == 2);
        CHECK(mgr->admin_start(cfg.session_id, true, 1000).is_ok());
        CHECK(writes.size() == 1);
        CHECK(writes.front().find("RETURNED:") != std::string::npos);
        CHECK(writes.front().find("The session was interrupted. Please continue") != std::string::npos);
        proto::Done done;
        done.turn = mgr->session(cfg.session_id)->open_turn;
        host.enqueue_stdout_all(proto::encode_driver_message(done));
        CHECK(mgr->poll_session(cfg.session_id, 0, 2000).is_ok());
        CHECK(writes.size() == 2 && writes.back().find("queued work") != std::string::npos);
        for (const auto& w : writes) CHECK(w.find("interrupted work") == std::string::npos);
    }
}

// Row 2.7, as v1 (drivers/claude/src/driver.ts:1716-1730, 1693-1707; test/unit/driver.test.ts:251): a background agent
// ends with no turn open; Claude begins a turn of its own to hand the result over; that turn is the wake's: it opens as
// a wake, nothing is written to Claude for it, and Claude's own words are the turn's. On a stopped AI the own turn
// wakes nothing. An Antigravity child ending at rest never wakes the AI (v1 backends.py:3134).
static void test_claude_own_turn_is_the_wake() {
    std::printf("  [drivers] Claude's own turn is the wake; Antigravity never wakes\n");
    for (const bool stopped : {false, true}) {
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "claude-wake", st::OpenOptions{}, store).is_ok());
        MockProcessHost host;
        std::vector<std::string> sent;
        host.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
            sent.emplace_back(line);
            return {};
        });
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(open_test_mgr(*store, host, "claude-wake", "/srv", mgr).is_ok());
        SessionConfig cfg;
        cfg.session_id = "cw";
        cfg.ai_name = "emma";
        cfg.harness = Harness::Claude;
        cfg.binary = "/bin/claude";
        cfg.account_home = "/srv/fixture-account";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        std::uint64_t t1 = 0;
        CHECK(mgr->submit_prompt("cw", "start a background agent", &t1, false, 1000).is_ok());
        CHECK(t1 != 0);
        auto out = [&](const char* line, std::uint64_t now) {
            host.enqueue_stdout_all(line);
            CHECK(mgr->poll_session("cw", 0, now).is_ok());
        };
        out(R"({"type":"system","subtype":"task_started","task_id":"bg1","run_id":"r1","task_type":"local_agent","is_backgrounded":true,"description":"audit"})", 1100);
        out(R"({"type":"result","subtype":"success","is_error":false})", 1200);
        CHECK(mgr->session("cw")->open_turn == 0 && mgr->session("cw")->child_count == 1);
        if (stopped) {
            // The person's stop ends the driver at rest, and with it the turn Claude would begin for its agent's result: it
            // is told to stop, and nothing else is written.
            const std::size_t before = sent.size();
            CHECK(mgr->blank_slate("cw").is_ok());
            CHECK(sent.size() == before + 1 && sent.back().find("\"subtype\":\"interrupt\"") != std::string::npos);
            CHECK(!mgr->session("cw")->driver_alive && mgr->session("cw")->child_count == 0);
            out(R"({"type":"assistant","message":{"id":"m9","content":[{"type":"text","text":"The audit found two."}]}})", 1400);
            CHECK(mgr->session("cw")->open_turn == 0 && sent.size() == before + 1 && host.spawned_specs().size() == 1);
            continue;
        }
        out(R"({"type":"system","subtype":"task_notification","task_id":"bg1","run_id":"r1","status":"completed","summary":"found two"})", 1300);
        CHECK(mgr->session("cw")->open_turn == 0 && mgr->session("cw")->child_count == 0);
        const std::size_t writes = sent.size();
        out(R"({"type":"assistant","message":{"id":"m9","content":[{"type":"text","text":"The audit found two."}]}})", 1400);
        const auto* snap = mgr->session("cw");
        CHECK(snap->open_turn != 0 && snap->open_turn_is_wake);
        CHECK(sent.size() == writes);  // nothing written to Claude: its own turn is the wake's
        out(R"({"type":"result","subtype":"success","is_error":false})", 1500);
        CHECK(snap->open_turn == 0 && sent.size() == writes);
        bool own_words = false, wake_text = false;
        for (const auto& item : snap->transcript) {
            own_words = own_words || item.text.find("The audit found two.") != std::string::npos;
            wake_text = wake_text || item.text.find("sub-agent") != std::string::npos;
        }
        CHECK(own_words && !wake_text);
    }
    {
        HarnessAdapter agy(Harness::Antigravity);
        std::vector<proto::DriverMessage> evs;
        CHECK(agy.feed_vendor_line(
            R"({"jsonrpc":"2.0","method":"session/update","params":{"update":{"sessionUpdate":"tool_call","toolCallId":"w1","kind":"subagent","title":"worker"}}})",
            1, evs).is_ok());
        evs.clear();
        CHECK(agy.feed_vendor_line(
            R"({"jsonrpc":"2.0","method":"session/update","params":{"update":{"sessionUpdate":"tool_call_update","toolCallId":"w1","status":"completed"}}})",
            0, evs).is_ok());
        bool woke = false;
        for (const auto& ev : evs) {
            if (const auto* ca = std::get_if<proto::ChildAgents>(&ev)) woke = woke || ca->wake_required;
            woke = woke || std::holds_alternative<proto::Wake>(ev);
        }
        CHECK(!woke);
    }
    std::printf("  PASS test_claude_own_turn_is_the_wake\n");
}

static void test_claude_own_turn_leaves_deferred_return_owed() {
    pr1280::Rig r("/claude-deferred-return", Harness::Claude);
    CHECK(r.mgr->submit_prompt("s", "first").is_ok());
    const std::string near_cap(max_write_line_bytes(Harness::Claude) - 1024u, 'A');
    CHECK(r.mgr->submit_prompt("s", near_cap).is_ok());
    CHECK(r.mgr->handle_driver_crash("s", std::string(2048u, 'r')).is_ok());
    CHECK(r.mgr->admin_start("s", true, 2000).is_ok());
    CHECK(r.snap().open_turn != 0 && r.snap().queue.empty());
    CHECK(r.host.last != nullptr && !r.host.last->written.empty());
    if (r.host.last == nullptr || r.host.last->written.empty()) return;
    CHECK(r.host.last->written.back().find(near_cap) != std::string::npos);
    CHECK(r.host.last->written.back().find("RETURNED:") == std::string::npos);
    CHECK(r.snap().return_owed == 1 && !r.snap().return_carried && r.snap().return_sent_count == 0);

    CHECK(r.feed(
        R"({"type":"system","subtype":"task_started","task_id":"bg1","run_id":"r1","task_type":"local_agent","is_backgrounded":true,"description":"audit"})"
        "\n", 2100).is_ok());
    CHECK(r.feed(pr1280::kClaudeResult, 2200).is_ok());
    CHECK(r.snap().open_turn == 0 && r.snap().child_count == 1);
    CHECK(r.feed(
        R"({"type":"system","subtype":"task_notification","task_id":"bg1","run_id":"r1","status":"completed","summary":"found two"})"
        "\n", 2300).is_ok());
    const int writes = r.host.write_attempts;
    CHECK(r.feed(
        R"({"type":"assistant","message":{"id":"m9","content":[{"type":"text","text":"The audit found two."}]}})"
        "\n", 2400).is_ok());
    CHECK(r.snap().open_turn != 0 && r.snap().open_turn_is_wake);
    CHECK(r.host.write_attempts == writes);
    CHECK(r.snap().return_owed == 1 && !r.snap().return_carried && r.snap().return_sent_count == 0);
    CHECK(r.feed(pr1280::kClaudeResult, 2500).is_ok());
    CHECK(r.snap().open_turn == 0 && r.host.write_attempts == writes);
    CHECK(r.snap().return_owed == 1 && !r.snap().return_carried && r.snap().return_sent_count == 0);

    CHECK(r.mgr->submit_prompt("s", "next prompt", nullptr, false, 2600).is_ok());
    CHECK(r.host.write_attempts == writes + 1);
    CHECK(r.host.last->written.back().find("RETURNED:") != std::string::npos);
    CHECK(r.host.last->written.back().find("possibly repeated") == std::string::npos);
    CHECK(r.snap().return_owed == 1 && r.snap().return_carried && r.snap().return_sent_count == 1);
    CHECK(r.feed(pr1280::kClaudeResult, 2700).is_ok());
    CHECK(r.snap().return_owed == 0);
}

static void test_h5_claude_background_agents_shells_and_monitors() {
    std::printf("  [unit] H5: Claude background agents, shells, Monitors, and task lifecycle\n");
    HarnessAdapter claude(Harness::Claude);
    std::vector<proto::DriverMessage> evs;

    // 1. Background Agent: tool_use (run_in_background=true) -> task_started -> tool_result (launch ack)
    //    MUST stay counted (count == 1) after launch tool_result and after turn result!
    CHECK(claude.feed_vendor_line(
        R"({"type":"assistant","message":{"content":[{"type":"tool_use","id":"tu_bg_ag","name":"Agent","input":{"description":"bg audit","run_in_background":true}}]}})",
        1, evs).is_ok());
    CHECK(claude.active_child_count() == 1);

    evs.clear();
    CHECK(claude.feed_vendor_line(
        R"({"type":"system","subtype":"task_started","task_id":"task_ag_1","run_id":"r1","tool_use_id":"tu_bg_ag","task_type":"local_agent","is_backgrounded":true,"description":"bg audit"})",
        1, evs).is_ok());
    CHECK(claude.active_child_count() == 1);

    // Launch tool_result arrives immediately: MUST NOT drop child_count to 0!
    evs.clear();
    CHECK(claude.feed_vendor_line(
        R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"tu_bg_ag","content":"launched"}]}})",
        1, evs).is_ok());
    CHECK(claude.active_child_count() == 1);

    // 2. Background Bash shell: task_started (local_bash, is_backgrounded=true) -> count == 2
    evs.clear();
    CHECK(claude.feed_vendor_line(
        R"({"type":"assistant","message":{"content":[{"type":"tool_use","id":"tu_bg_sh","name":"Bash","input":{"command":"sleep 10","run_in_background":true}}]}})",
        1, evs).is_ok());
    CHECK(claude.active_child_count() == 2);
    evs.clear();
    CHECK(claude.feed_vendor_line(
        R"({"type":"system","subtype":"task_started","task_id":"task_sh_1","run_id":"r2","tool_use_id":"tu_bg_sh","task_type":"local_bash","is_backgrounded":true,"description":"sleep 10"})",
        1, evs).is_ok());
    CHECK(claude.active_child_count() == 2);
    evs.clear();
    CHECK(claude.feed_vendor_line(
        R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"tu_bg_sh","content":"running"}]}})",
        1, evs).is_ok());
    CHECK(claude.active_child_count() == 2);

    // 3. Monitor (is_backgrounded omitted, task_type != local_bash) -> count == 3
    evs.clear();
    CHECK(claude.feed_vendor_line(
        R"({"type":"assistant","message":{"content":[{"type":"tool_use","id":"tu_mon","name":"Monitor","input":{"description":"watch ci"}}]}})",
        1, evs).is_ok());
    CHECK(claude.active_child_count() == 3);
    evs.clear();
    CHECK(claude.feed_vendor_line(
        R"({"type":"system","subtype":"task_started","task_id":"task_mon_1","run_id":"r3","tool_use_id":"tu_mon","task_type":"monitor","description":"watch ci"})",
        1, evs).is_ok());
    CHECK(claude.active_child_count() == 3);
    evs.clear();
    CHECK(claude.feed_vendor_line(
        R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"tu_mon","content":"watching"}]}})",
        1, evs).is_ok());
    CHECK(claude.active_child_count() == 3);

    // 4. Ambient task MUST be ignored (count stays 3), and foreground local_bash (is_backgrounded=false) stays 3 until task_updated!
    evs.clear();
    CHECK(claude.feed_vendor_line(
        R"({"type":"system","subtype":"task_started","task_id":"task_amb","ambient":true,"task_type":"local_agent","description":"housekeep"})",
        1, evs).is_ok());
    CHECK(claude.active_child_count() == 3);

    evs.clear();
    CHECK(claude.feed_vendor_line(
        R"({"type":"system","subtype":"task_started","task_id":"task_fg_sh","run_id":"r4","task_type":"local_bash","is_backgrounded":false,"description":"fg cmd"})",
        1, evs).is_ok());
    CHECK(claude.active_child_count() == 3);
    evs.clear();
    CHECK(claude.feed_vendor_line(
        R"({"type":"system","subtype":"task_updated","task_id":"task_fg_sh","run_id":"r4","patch":{"is_backgrounded":true}})",
        1, evs).is_ok());
    CHECK(claude.active_child_count() == 4);

    // 5. Turn ends (active_turn -> 0): all 4 background tasks remain counted.
    //    Reconcile via background_tasks_changed dropping task_mon_1 & task_fg_sh -> count == 2.
    evs.clear();
    CHECK(claude.feed_vendor_line(
        R"({"type":"system","subtype":"background_tasks_changed","tasks":[{"task_id":"task_ag_1","run_id":"r1","task_type":"local_agent","description":"bg audit"},{"task_id":"task_sh_1","run_id":"r2","task_type":"local_bash","description":"sleep 10"}]})",
        0, evs).is_ok());
    CHECK(claude.active_child_count() == 2);

    // 6. task_notification (stopped) drops task_sh_1 -> count == 1 (wake_required == false).
    evs.clear();
    CHECK(claude.feed_vendor_line(
        R"({"type":"system","subtype":"task_notification","task_id":"task_sh_1","run_id":"r2","status":"stopped","summary":"stopped"})",
        0, evs).is_ok());
    CHECK(claude.active_child_count() == 1);
    CHECK(!evs.empty() && std::holds_alternative<proto::ChildAgents>(evs.back()));
    CHECK(!std::get<proto::ChildAgents>(evs.back()).wake_required);

    // 7. task_notification (completed) drops last background agent task_ag_1 -> count == 0, and no wake: the wake is
    // Claude's own turn that hands the result over (v1 driver.ts take(); test_claude_own_turn_is_the_wake).
    evs.clear();
    CHECK(claude.feed_vendor_line(
        R"({"type":"system","subtype":"task_notification","task_id":"task_ag_1","run_id":"r1","status":"completed","summary":"done"})",
        0, evs).is_ok());
    CHECK(claude.active_child_count() == 0);
    CHECK(!evs.empty() && std::holds_alternative<proto::ChildAgents>(evs.back()));
    CHECK(!std::get<proto::ChildAgents>(evs.back()).wake_required);

    // 8. Foreground Agent (run_in_background absent/false): increments to 1 on tool_use/task_started
    //    and MUST drop back to 0 on tool_result!
    evs.clear();
    CHECK(claude.feed_vendor_line(
        R"({"type":"assistant","message":{"content":[{"type":"tool_use","id":"tu_fg_ag","name":"Agent","input":{"description":"fg check"}}]}})",
        2, evs).is_ok());
    CHECK(claude.active_child_count() == 1);
    evs.clear();
    CHECK(claude.feed_vendor_line(
        R"({"type":"system","subtype":"task_started","task_id":"task_fg_ag","run_id":"r5","tool_use_id":"tu_fg_ag","task_type":"local_agent","is_backgrounded":false,"description":"fg check"})",
        2, evs).is_ok());
    CHECK(claude.active_child_count() == 1);
    evs.clear();
    CHECK(claude.feed_vendor_line(
        R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"tu_fg_ag","content":"done"}]}})",
        2, evs).is_ok());
    CHECK(claude.active_child_count() == 0);

    // 9. Background Bash & Monitor whose launch tool_result has is_error=true (no task_started)
    //    MUST release cleanly back to 0!
    evs.clear();
    CHECK(claude.feed_vendor_line(
        R"({"type":"assistant","message":{"content":[{"type":"tool_use","id":"tu_err_sh","name":"Bash","input":{"command":"bad","run_in_background":true}},{"type":"tool_use","id":"tu_err_mon","name":"Monitor","input":{"description":"bad mon"}}]}})",
        3, evs).is_ok());
    CHECK(claude.active_child_count() == 2);
    evs.clear();
    CHECK(claude.feed_vendor_line(
        R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"tu_err_sh","is_error":true,"content":"denied"},{"type":"tool_result","tool_use_id":"tu_err_mon","is_error":true,"content":"failed"}]}})",
        3, evs).is_ok());
    CHECK(claude.active_child_count() == 0);
    // 10. Pending background launch tool_use set MUST not retain finished entries!
    CHECK(claude.claude_bg_tool_use_count() == 0);
}

static void test_claude_uncounted_bash_does_not_keep_a_tool_task() {
    std::printf("  [unit] uncounted Claude bash does not keep a tool to task entry\n");
    HarnessAdapter claude(Harness::Claude);
    std::vector<proto::DriverMessage> evs;
    CHECK(claude.feed_vendor_line(
        R"({"type":"system","subtype":"task_started","task_id":"task_bash","run_id":"rb","tool_use_id":"tu_bash","task_type":"local_bash","is_backgrounded":false,"description":"echo"})",
        1, evs).is_ok());
    CHECK(claude.active_child_count() == 0);
    CHECK(claude.claude_tool_task_count() == 0);
    CHECK(claude.feed_vendor_line(
        R"({"type":"system","subtype":"task_notification","task_id":"task_bash","run_id":"rb","status":"completed","summary":"ok"})",
        1, evs).is_ok());
    CHECK(claude.claude_tool_task_count() == 0);

    // zzz-oldest sorts after a-000, so evicting map.begin() would keep it and drop a-000.
    // v1 drops the oldest insertion. 256 stored models, then one more.
    CHECK(claude.feed_vendor_line(
        R"({"type":"assistant","parent_tool_use_id":"zzz-oldest","message":{"id":"m-old","model":"oldest-model","content":[]}})",
        1, evs).is_ok());
    for (int i = 0; i < 255; ++i) {
        char line[192];
        std::snprintf(line, sizeof(line),
            "{\"type\":\"assistant\",\"parent_tool_use_id\":\"a-%03d\",\"message\":{\"id\":\"p%d\",\"model\":\"pad\",\"content\":[]}}",
            i, i);
        CHECK(claude.feed_vendor_line(line, 1, evs).is_ok());
    }
    CHECK(claude.feed_vendor_line(
        R"({"type":"assistant","parent_tool_use_id":"a-new","message":{"id":"m-new","model":"newest","content":[]}})",
        1, evs).is_ok());
    CHECK(claude.feed_vendor_line(
        R"({"type":"system","subtype":"task_started","task_id":"task_old","run_id":"ro","tool_use_id":"zzz-oldest","task_type":"local_agent","is_backgrounded":true,"description":"old"})",
        1, evs).is_ok());
    CHECK(claude.feed_vendor_line(
        R"({"type":"system","subtype":"task_started","task_id":"task_pad","run_id":"rp","tool_use_id":"a-000","task_type":"local_agent","is_backgrounded":true,"description":"pad"})",
        1, evs).is_ok());
    bool saw_old = false;
    bool saw_pad = false;
    for (const auto& run : claude.active_child_runs()) {
        if (run.first == "oldest-model") saw_old = true;
        if (run.first == "pad") saw_pad = true;
    }
    CHECK(!saw_old);
    CHECK(saw_pad);
    CHECK(claude.claude_tool_task_count() == 2);
    std::printf("  PASS test_claude_uncounted_bash_does_not_keep_a_tool_task\n");
}

static void test_claude_nested_agent_is_not_a_child_of_the_main_ai() {
    std::printf("  [unit] Claude nested Agent tool_use is not a child of the main AI\n");
    HarnessAdapter claude(Harness::Claude);
    std::vector<proto::DriverMessage> evs;

    // Real stream order: Agent tool_use, then task_started moves the key to the task id,
    // then the sub-agent's own message. Claude sends task_started first (bgwake fixture).
    CHECK(claude.feed_vendor_line(
        R"({"type":"assistant","parent_tool_use_id":null,"message":{"id":"m-main","content":[{"type":"tool_use","id":"tu_main","name":"Agent","input":{"description":"main audit"}}]}})",
        1, evs).is_ok());
    CHECK(claude.active_child_count() == 1);
    CHECK(claude.feed_vendor_line(
        R"({"type":"system","subtype":"task_started","task_id":"task_main","run_id":"r1","tool_use_id":"tu_main","task_type":"local_agent","is_backgrounded":true,"description":"main audit"})",
        1, evs).is_ok());
    CHECK(claude.active_child_count() == 1);
    CHECK(claude.active_child_labels().size() == 1);
    CHECK(claude.active_child_labels()[0] == "main audit");
    CHECK(claude.active_child_runs().size() == 1);
    CHECK(claude.active_child_runs()[0].first.empty());

    evs.clear();
    CHECK(claude.feed_vendor_line(
        R"({"type":"assistant","parent_tool_use_id":"tu_main","message":{"id":"m-sub","model":"claude-opus-5-5","content":[{"type":"tool_use","id":"tu_nested_ag","name":"Agent","input":{"description":"nested agent"}},{"type":"tool_use","id":"tu_nested_task","name":"Task","input":{"description":"nested task"}}]}})",
        1, evs).is_ok());
    CHECK(claude.active_child_count() == 1);
    CHECK(claude.active_child_labels().size() == 1);
    CHECK(claude.active_child_runs().size() == 1);
    CHECK(claude.active_child_runs()[0].first == "claude-opus-5-5");
    bool saw_model = false;
    for (const auto& ev : evs) {
        if (!std::holds_alternative<proto::ChildAgents>(ev)) continue;
        const auto& children = std::get<proto::ChildAgents>(ev);
        CHECK(children.count == 1);
        if (!children.models.empty()) {
            CHECK(children.models.size() == 1);
            CHECK(children.models[0] == "claude-opus-5-5");
            saw_model = true;
        }
    }
    CHECK(saw_model);

    evs.clear();
    CHECK(claude.feed_vendor_line(
        R"({"type":"assistant","parent_tool_use_id":"tu_main","message":{"id":"m-sub-2","model":"claude-opus-5-5","content":[{"type":"tool_use","id":"tu_again","name":"Agent","input":{"description":"again"}}]}})",
        1, evs).is_ok());
    CHECK(claude.active_child_count() == 1);
    CHECK(claude.active_child_runs()[0].first == "claude-opus-5-5");
    CHECK(evs.empty());

    // A model that arrives before task_started is applied when the key moves.
    evs.clear();
    CHECK(claude.feed_vendor_line(
        R"({"type":"assistant","parent_tool_use_id":null,"message":{"id":"m-early","content":[{"type":"tool_use","id":"tu_early","name":"Agent","input":{"description":"early audit"}}]}})",
        1, evs).is_ok());
    CHECK(claude.active_child_count() == 2);
    evs.clear();
    CHECK(claude.feed_vendor_line(
        R"({"type":"assistant","parent_tool_use_id":"tu_early","message":{"id":"m-early-sub","model":"claude-haiku-4-5","content":[]}})",
        1, evs).is_ok());
    CHECK(claude.active_child_count() == 2);
    CHECK(claude.feed_vendor_line(
        R"({"type":"system","subtype":"task_started","task_id":"task_early","run_id":"r2","tool_use_id":"tu_early","task_type":"local_agent","is_backgrounded":true,"description":"early audit"})",
        1, evs).is_ok());
    CHECK(claude.active_child_count() == 2);
    bool saw_early = false;
    for (const auto& run : claude.active_child_runs()) {
        if (run.first == "claude-haiku-4-5") saw_early = true;
        CHECK(run.first == "claude-opus-5-5" || run.first == "claude-haiku-4-5");
    }
    CHECK(saw_early);

    std::printf("  PASS test_claude_nested_agent_is_not_a_child_of_the_main_ai\n");
}

void test_no_credential_sign_in_hold_clears_and_resumes() {
    std::printf("  [drivers] test_no_credential_sign_in_hold_clears_and_resumes\n");
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(fs, "/mem/drivers-signin", st::OpenOptions{}, store).is_ok());

    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "guid-signin", "/mem/home", mgr).is_ok());

    SessionConfig cfg;
    cfg.session_id = "s-signin";
    cfg.ai_name = "emma";
    cfg.harness = Harness::Mock;
    cfg.account = "acct-1";
    cfg.binary = "/bin/mock";
    CHECK(mgr->create_or_update_session(cfg).is_ok());

    // Open turn 1 and deliver a NoCredential error -> session enters sign_in_held and takes no other AI's prompt.
    CHECK(mgr->submit_prompt("s-signin", "initial prompt").is_ok());
    {
        proto::Error nc;
        nc.cause = "Not signed in";
        nc.fix = "Run login";
        nc.turn = 1;
        nc.code = proto::ErrorCode::NoCredential;
        host.enqueue_stdout_all(proto::encode_driver_message(nc));
    }
    CHECK(mgr->poll_session("s-signin", 0, 1000ULL).is_ok());
    CHECK(mgr->session("s-signin")->sign_in_held);
    CHECK(!mgr->submit_prompt("s-signin", "blocked while signed out", nullptr, true).is_ok());
    // Admin start by another AI must still be refused while sign_in_held is active.
    CHECK(!mgr->admin_start("s-signin", true, 1000ULL).is_ok());

    // Path 1: /signin never lifts the hold by itself (v1 has no /signin; it starts the vendor's login, row 2.5
    // part 4): the login landing does (v1 Hub::signInEnrolled, then Drivers::signedIn = clear_account_sign_in_hold),
    // and the subsequent prompt succeeds.
    std::string notice;
    CHECK(!mgr->submit_user_command("s-signin", "/signin", &notice).is_ok());
    CHECK(mgr->session("s-signin")->sign_in_held);
    CHECK(mgr->clear_account_sign_in_hold("acct-1", 1500ULL).size() == 1);
    CHECK(!mgr->session("s-signin")->sign_in_held);
    CHECK(mgr->submit_prompt("s-signin", "prompt after the sign-in").is_ok());
    {
        proto::Done d;
        d.turn = mgr->session("s-signin")->open_turn;
        d.outcome = proto::Outcome::Ok;
        host.enqueue_stdout_all(proto::encode_driver_message(d));
    }
    CHECK(mgr->poll_session("s-signin", 0, 2000ULL).is_ok());

    // Path 2: Trigger NoCredential again, then switch account via create_or_update_session -> clears sign_in_held!
    CHECK(mgr->submit_prompt("s-signin", "trigger again").is_ok());
    {
        proto::Error nc;
        nc.cause = "Token expired";
        nc.fix = "Re-authenticate";
        nc.turn = mgr->session("s-signin")->open_turn;
        nc.code = proto::ErrorCode::NoCredential;
        host.enqueue_stdout_all(proto::encode_driver_message(nc));
    }
    CHECK(mgr->poll_session("s-signin", 0, 3000ULL).is_ok());
    CHECK(mgr->session("s-signin")->sign_in_held);

    cfg.account = "acct-2";
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    CHECK(!mgr->session("s-signin")->sign_in_held);
    CHECK(mgr->submit_prompt("s-signin", "prompt after account switch").is_ok());
    {
        proto::Done d;
        d.turn = mgr->session("s-signin")->open_turn;
        d.outcome = proto::Outcome::Ok;
        host.enqueue_stdout_all(proto::encode_driver_message(d));
    }
    CHECK(mgr->poll_session("s-signin", 0, 4000ULL).is_ok());

    // Path 3: clear_account_sign_in_hold clears sign_in_held across sibling sessions on the same account.
    SessionConfig sib = cfg;
    sib.session_id = "s-signin-sib";
    CHECK(mgr->create_or_update_session(sib).is_ok());
    CHECK(mgr->submit_prompt("s-signin", "fail 1").is_ok());
    CHECK(mgr->submit_prompt("s-signin-sib", "fail 2").is_ok());
    {
        proto::Error nc1;
        nc1.cause = "No creds"; nc1.fix = "Sign in"; nc1.turn = mgr->session("s-signin")->open_turn;
        nc1.code = proto::ErrorCode::NoCredential;
        host.enqueue_stdout_all(proto::encode_driver_message(nc1));
    }
    CHECK(mgr->poll_session("s-signin", 0, 5000ULL).is_ok());
    {
        proto::Error nc2;
        nc2.cause = "No creds"; nc2.fix = "Sign in"; nc2.turn = mgr->session("s-signin-sib")->open_turn;
        nc2.code = proto::ErrorCode::NoCredential;
        host.enqueue_stdout_all(proto::encode_driver_message(nc2));
    }
    CHECK(mgr->poll_session("s-signin-sib", 0, 5000ULL).is_ok());
    CHECK(mgr->session("s-signin")->sign_in_held);
    CHECK(mgr->session("s-signin-sib")->sign_in_held);

    const auto resumed = mgr->clear_account_sign_in_hold("acct-2", 6000ULL);
    CHECK(resumed.size() == 2);
    CHECK(!mgr->session("s-signin")->sign_in_held);
    CHECK(!mgr->session("s-signin-sib")->sign_in_held);
    CHECK(mgr->submit_prompt("s-signin-sib", "resumed sibling prompt").is_ok());

    // Guard 1 (Finding 2): driver_down=true with sign_in_held=false MUST NOT be cleared by
    // resume_after_sign_in or account/account_home change in create_or_update_session!
    SessionConfig dcfg;
    dcfg.session_id = "s-down-not-signin";
    dcfg.ai_name = "emma";
    dcfg.harness = Harness::Mock;
    dcfg.account = "acct-down-1";
    dcfg.account_home = "/tmp/home-a";
    dcfg.binary = "/bin/mock";
    CHECK(mgr->create_or_update_session(dcfg).is_ok());
    CHECK(mgr->submit_prompt("s-down-not-signin", "work before crash").is_ok());
    CHECK(mgr->handle_driver_crash("s-down-not-signin", "simulated crash").is_ok());
    CHECK(mgr->session("s-down-not-signin")->driver_down);
    CHECK(!mgr->session("s-down-not-signin")->sign_in_held);
    CHECK(!mgr->resume_after_sign_in("s-down-not-signin", 7000ULL).is_ok());
    CHECK(mgr->session("s-down-not-signin")->driver_down);
    dcfg.account_home = "/tmp/home-b";
    CHECK(mgr->create_or_update_session(dcfg).is_ok());
    CHECK(mgr->session("s-down-not-signin")->driver_down);

    // Guard 2 (Finding 3): failed open_turn_internal during resume_after_sign_in MUST NOT drop queued prompt!
    struct ToggleFailHost final : public ProcessHost {
        MockProcessHost inner;
        bool fail_spawn = false;
        Status spawn(const HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                     std::unique_ptr<ProcessHandle>& out) override {
            if (fail_spawn) return Status::failed("simulated spawn failure");
            return inner.spawn(spec, preserve_fds, out);
        }
    };
    st::MemFs fs2;
    std::unique_ptr<st::Store> store2;
    CHECK(st::Store::open(fs2, "/mem/drivers-signin-q", st::OpenOptions{}, store2).is_ok());
    ToggleFailHost thost;
    std::unique_ptr<DriverSessionManager> mgr2;
    CHECK(open_test_mgr(*store2, thost, "guid-signin-q", "/mem/home", mgr2).is_ok());
    SessionConfig qcfg;
    qcfg.session_id = "s-q";
    qcfg.ai_name = "emma";
    qcfg.harness = Harness::Mock;
    qcfg.account = "acct-q";
    qcfg.binary = "/bin/mock";
    CHECK(mgr2->create_or_update_session(qcfg).is_ok());
    // Turn 1 opens, queue a second prompt while turn 1 is open, then NoCredential + crash kills driver.
    CHECK(mgr2->submit_prompt("s-q", "turn 1").is_ok());
    CHECK(mgr2->submit_prompt("s-q", "precious queued prompt").is_ok());
    CHECK(mgr2->session("s-q")->queue.size() == 1);
    {
        proto::Error nc;
        nc.cause = "No creds"; nc.fix = "Sign in"; nc.turn = 1; nc.code = proto::ErrorCode::NoCredential;
        thost.inner.enqueue_stdout_all(proto::encode_driver_message(nc));
    }
    CHECK(mgr2->poll_session("s-q", 0, 1000ULL).is_ok());
    CHECK(mgr2->handle_driver_crash("s-q", "driver stopped while signed out").is_ok());
    CHECK(mgr2->session("s-q")->sign_in_held);
    CHECK(mgr2->session("s-q")->queue.size() == 1);
    // Inject spawn failure during resume_after_sign_in -> prompt MUST remain at front of queue!
    thost.fail_spawn = true;
    CHECK(!mgr2->resume_after_sign_in("s-q", 2000ULL).is_ok());
    CHECK(mgr2->session("s-q")->queue.size() == 1);
    if (!mgr2->session("s-q")->queue.empty()) {
        CHECK(mgr2->session("s-q")->queue.front().text == "precious queued prompt");
    }
}


void test_terminal_notice_order_and_no_prompt_replay() {
    auto notices = [](const SessionSnapshot& snap, std::string_view needle) {
        std::size_t n = 0;
        for (const auto& item : snap.transcript) {
            if (item.kind == SessionSnapshot::TranscriptItem::Kind::Notice &&
                item.text.find(needle) != std::string::npos) {
                ++n;
            }
        }
        return n;
    };
    auto has_prompt = [](const SessionSnapshot& snap, std::string_view text) {
        for (const auto& item : snap.transcript) {
            if (item.kind == SessionSnapshot::TranscriptItem::Kind::UserPrompt && item.text == text) return true;
        }
        return false;
    };

    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "l3b", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::size_t writes = 0;
    host.set_reply_handler([&](std::string_view) {
        ++writes;
        return std::vector<std::string>{};
    });
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "g-l3b", "/srv", mgr).is_ok());

    SessionConfig cfg;
    cfg.session_id = "7";
    cfg.ai_name = "emma";
    cfg.harness = Harness::Mock;
    cfg.binary = "/bin/mock";
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    SessionConfig other = cfg;
    other.session_id = "8";
    other.ai_name = "other";
    CHECK(mgr->create_or_update_session(other).is_ok());
    CHECK(mgr->start_driver("7").is_ok());
    CHECK(mgr->start_driver("8").is_ok());

    std::uint64_t turn = 0;
    CHECK(mgr->submit_prompt("7", "window-prompt-7", &turn, false).is_ok());
    CHECK(turn != 0);
    CHECK(mgr->session("7")->open_turn == turn);
    CHECK(has_prompt(*mgr->session("7"), "window-prompt-7"));
    CHECK(writes == 1);
    CHECK(mgr->session("8")->transcript.empty());
    CHECK(mgr->session("8")->open_turn == 0);

    CHECK(mgr->poll_session("7", 0, 1000).is_ok());
    CHECK(writes == 1);

    proto::Text partial;
    partial.turn = turn;
    partial.delta = "Last text before the error.";
    host.enqueue_stdout_all(proto::encode_driver_message(partial));
    proto::Error er;
    er.cause = "fixture-cli-died";
    er.turn = turn;
    er.code = proto::ErrorCode::Other;
    host.enqueue_stdout_all(proto::encode_driver_message(er));
    CHECK(mgr->poll_session("7", 0, 1100).is_ok());
    {
        const auto* snap = mgr->session("7");
        CHECK(has_prompt(*snap, "window-prompt-7"));
        CHECK(notices(*snap, "fixture-cli-died") == 1);
        CHECK(snap->transcript.size() >= 3);
        CHECK(snap->transcript[snap->transcript.size() - 2].text == "Last text before the error.");
        CHECK(snap->transcript.back().text == "fixture-cli-died");
        CHECK(snap->open_turn == 0);
        CHECK(!snap->turn_errored);
        CHECK(snap->last_turn_errored);
        CHECK(snap->last_error_code == "other");
        CHECK(snap->last_error_message.find("fixture-cli-died") != std::string::npos);
        CHECK(writes == 1);
    }
    CHECK(mgr->poll_session("7", 0, 1200).is_ok());
    CHECK(mgr->poll_session("7", 0, 1300).is_ok());
    CHECK(writes == 1);
    CHECK(notices(*mgr->session("7"), "fixture-cli-died") == 1);
    // The same failure line again is not a second prompt and not a second notice.
    host.enqueue_stdout_all(proto::encode_driver_message(er));
    CHECK(mgr->poll_session("7", 0, 1400).is_ok());
    CHECK(writes == 1);
    CHECK(notices(*mgr->session("7"), "fixture-cli-died") == 1);
    CHECK(mgr->session("8")->transcript.empty());
    CHECK(!mgr->session("8")->last_turn_errored);
    CHECK(mgr->session("8")->open_turn == 0);

    (void)store->close();
    std::unique_ptr<st::Store> store2;
    CHECK(st::Store::open(mem, "l3b", st::OpenOptions{}, store2).is_ok());
    MockProcessHost host2;
    std::unique_ptr<DriverSessionManager> mgr2;
    CHECK(open_test_mgr(*store2, host2, "g-l3b", "/srv", mgr2).is_ok());
    {
        const auto* snap = mgr2->session("7");
        CHECK(snap != nullptr);
        // A new server shows nothing failed now (v1 keeps the mark in memory); what was said stays in the session.
        CHECK(!snap->last_turn_errored && snap->last_error_code.empty() && snap->last_error_message.empty());
        CHECK(has_prompt(*snap, "window-prompt-7"));
        CHECK(notices(*snap, "fixture-cli-died") == 1);
    }
    // The server ended while the failed turn's recovery was owed: the AI is told to go on first, then the prompt goes.
    CHECK(mgr2->submit_prompt("7", "next-prompt", nullptr, false).is_ok());
    CHECK(mgr2->session("7")->open_turn_is_wake && mgr2->session("7")->queue.size() == 1);
    CHECK(!mgr2->session("7")->last_turn_errored);
    proto::Done went_on;
    went_on.turn = mgr2->session("7")->open_turn;
    host2.enqueue_stdout_all(proto::encode_driver_message(went_on));
    CHECK(mgr2->poll_session("7", 0, 2000).is_ok());
    CHECK(mgr2->session("7")->open_turn == went_on.turn + 1);
    CHECK(!mgr2->session("7")->last_turn_errored);
    CHECK(mgr2->session("7")->last_error_code.empty());
    CHECK(mgr2->session("7")->last_error_message.empty());
    CHECK(!mgr2->session("7")->last_exit_status.has_value());
    CHECK(has_prompt(*mgr2->session("7"), "next-prompt"));

    // A nonzero exit is a terminal failure on that session, and a later poll does not write the prompt again.
    {
        st::MemFs emem;
        std::unique_ptr<st::Store> estore;
        CHECK(st::Store::open(emem, "l3b-exit", st::OpenOptions{}, estore).is_ok());
        MockProcessHost ehost;
        std::size_t ewrites = 0;
        ehost.set_reply_handler([&](std::string_view) {
            ++ewrites;
            return std::vector<std::string>{};
        });
        std::unique_ptr<DriverSessionManager> emgr;
        CHECK(open_test_mgr(*estore, ehost, "g-l3b", "/srv", emgr).is_ok());
        SessionConfig ecfg;
        ecfg.session_id = "ex";
        ecfg.ai_name = "emma";
        ecfg.harness = Harness::Mock;
        ecfg.binary = "/bin/mock";
        CHECK(emgr->create_or_update_session(ecfg).is_ok());
        CHECK(emgr->start_driver("ex").is_ok());
        CHECK(emgr->submit_prompt("ex", "exit-prompt", nullptr, false).is_ok());
        const std::size_t before = ewrites;
        ehost.exit_all(3);
        CHECK(emgr->poll_session("ex", 0, 2000).is_ok());
        CHECK(emgr->session("ex")->last_turn_errored);
        CHECK(emgr->session("ex")->last_error_code == "driver_exit");
        CHECK(emgr->session("ex")->last_exit_status.has_value());
        CHECK(*emgr->session("ex")->last_exit_status == 3);
        CHECK(emgr->poll_session("ex", 0, 2100).is_ok());
        CHECK(ewrites == before);
    }
}

// Stop and stay stopped (app/common/stop_rule.h; v1 #1272, #1295): the person's stop interrupts the open turn, drops
// the person's queue and steers, keeps another AI's prompt; nothing but the person opens a turn after it, also across a
// restart of the manager; the person's prompt goes first, then what was held.
void test_legacy_session_open_line_decodes_as_unknown() {
    // A driver still on the retired session-open line is skipped: decode yields Unknown, and
    // apply_driver_message has no arm for it, so the line falls through as ok.
    proto::DriverMessage msg;
    CHECK(proto::decode_driver_message(
              R"({"kind":"session-open","turn":1,"nonce":"old","name":"tab","brief":"hello"})",
              msg)
              .is_ok());
    const auto* unknown = std::get_if<proto::Unknown>(&msg);
    CHECK(unknown && unknown->kind == "session-open");
}

void test_stop_blank_slate_and_stay_stopped() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "stop-blank", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    host.ends_on_eof = true;
    std::vector<std::string> sent;
    host.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
        sent.emplace_back(line);
        return {};
    });
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(open_test_mgr(*store, host, "g-stop", "/srv", mgr).is_ok());
    SessionConfig cfg;
    cfg.session_id = "s-stop";
    cfg.ai_name = "emma";
    cfg.harness = Harness::Mock;
    cfg.binary = "/bin/mock";
    CHECK(mgr->create_or_update_session(cfg).is_ok());

    std::uint64_t t1 = 0;
    CHECK(mgr->submit_prompt("s-stop", "person-A", &t1).is_ok() && t1 == 1);
    CHECK(mgr->submit_prompt("s-stop", "person-queued", nullptr, false).is_ok());
    CHECK(mgr->submit_prompt("s-stop", "peer-queued", nullptr, /*is_peer=*/true).is_ok());
    CHECK(mgr->session("s-stop")->queue.size() == 2);

    DriverBlankSlate slate;
    const std::size_t before_stop = sent.size();
    CHECK(mgr->blank_slate("s-stop", &slate).is_ok());
    CHECK(slate.turn_stopped && sent.size() == before_stop + 1);  // the interrupt went to the harness
    CHECK(slate.prompts_dropped == 1 && slate.peer_prompts_kept == 1);
    CHECK(mgr->session("s-stop")->stopped_by_person);
    CHECK(mgr->session("s-stop")->queue.size() == 1 && mgr->session("s-stop")->queue.front().text == "peer-queued");

    // The stopped turn ends: nothing drains, no peer steer, no wake opens a turn.
    proto::Done d1;
    d1.turn = 1;
    d1.outcome = proto::Outcome::Ok;
    host.enqueue_stdout_all(proto::encode_driver_message(d1));
    CHECK(mgr->poll_session("s-stop", 0, 1000ULL).is_ok());
    CHECK(mgr->session("s-stop")->open_turn == 0);
    const std::size_t after_turn = sent.size();
    CHECK(mgr->submit_prompt("s-stop", "peer-later", nullptr, true, 1100ULL).is_ok());
    CHECK(!mgr->send_automated_wake("s-stop", "harness wake", 1200ULL).is_ok());
    CHECK(mgr->session("s-stop")->wake_pending);
    (void)mgr->check_reset_auto_wakes(1300ULL);
    CHECK(mgr->session("s-stop")->open_turn == 0 && sent.size() == after_turn);
    CHECK(mgr->session_activity("s-stop", 1300ULL) == SessionActivity::Idle);  // grey although work waits

    // A restart of the manager finds the session stopped.
    mgr.reset();
    CHECK(open_test_mgr(*store, host, "g-stop", "/srv", mgr).is_ok());
    CHECK(mgr->session("s-stop") != nullptr && mgr->session("s-stop")->stopped_by_person);
    CHECK(mgr->session("s-stop")->queue.size() == 2);
    (void)mgr->check_reset_auto_wakes(1400ULL);
    CHECK(mgr->session("s-stop")->open_turn == 0);

    // The person's prompt ends the stop and goes first; the held peer prompts follow, in order.
    std::uint64_t tp = 0;
    const std::size_t before_person = sent.size();
    CHECK(mgr->submit_prompt("s-stop", "person-B", &tp, false, 1500ULL).is_ok());
    CHECK(tp != 0 && !mgr->session("s-stop")->stopped_by_person);
    CHECK(sent.size() > before_person && sent.back().find("person-B") != std::string::npos);
    CHECK(mgr->session("s-stop")->queue.size() == 2 && mgr->session("s-stop")->queue.front().text == "peer-queued");
    proto::Done d2;
    d2.turn = tp;
    d2.outcome = proto::Outcome::Ok;
    host.enqueue_stdout_all(proto::encode_driver_message(d2));
    CHECK(mgr->poll_session("s-stop", 0, 1600ULL).is_ok());
    CHECK(mgr->session("s-stop")->open_turn != 0 && sent.back().find("peer-queued") != std::string::npos);

    // end_stop_by_person (an empty Enter) ends a stop and lets what was held go, sending nothing of its own.
    CHECK(mgr->blank_slate("s-stop", &slate).is_ok());
    CHECK(mgr->session("s-stop")->queue.size() == 1);  // peer-later kept
    proto::Done d3;
    d3.turn = mgr->session("s-stop")->open_turn;
    d3.outcome = proto::Outcome::Ok;
    host.enqueue_stdout_all(proto::encode_driver_message(d3));
    CHECK(mgr->poll_session("s-stop", 0, 1700ULL).is_ok());
    CHECK(mgr->session("s-stop")->open_turn == 0);
    CHECK(mgr->end_stop_by_person("s-stop", 1800ULL).is_ok());
    CHECK(mgr->session("s-stop")->open_turn != 0 && sent.back().find("peer-later") != std::string::npos);

    // A new person prompt releases the hold, but the interrupted turn must never receive a steer.
    CHECK(mgr->blank_slate("s-stop", &slate).is_ok());
    CHECK(mgr->submit_prompt("s-stop", "resume").is_ok());
    CHECK(!mgr->session("s-stop")->stopped_by_person);
    CHECK(!mgr->steer_open_turn("s-stop", "peer while stopping", false).is_ok());

    const TempDir tmp("stop-before-codex-ready");
    cfg.session_id = "cold";
    cfg.harness = Harness::Codex;
    cfg.binary = "/bin/codex";
    cfg.project_dir = tmp.path.string();
    cfg.account_home = tmp.path.string();
    cfg.include_project_tools = false;
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    CHECK(mgr->blank_slate("cold").is_ok());
    CHECK(mgr->submit_prompt("cold", "held", nullptr, true).is_ok());
    CHECK(mgr->submit_prompt("cold", "resume first").is_ok());
    const auto& pending = mgr->session("cold")->queue;
    CHECK(pending.size() == 2 && pending.front().text == "resume first" && pending.back().text == "held");
}

int main(int argc, char** argv) {
    bool run_unit = true;
    bool run_func = true;
    if (argc > 1) {
        if (std::strcmp(argv[1], "--midturn-restart") == 0) {
            test_midturn_restart();
            return 0;
        }
        if (std::strcmp(argv[1], "--stop") == 0) {
            test_stop_blank_slate_and_stay_stopped();
            std::printf("ALL PASSED (%d assertions)\n", g_checks.load());
            return 0;
        }
        if (std::strcmp(argv[1], "--unit") == 0) run_func = false;
        else if (std::strcmp(argv[1], "--functional") == 0) run_unit = false;
        else if (std::strcmp(argv[1], "--mock-refused") == 0) {
            // Built against nexus_app_drivers, the library as shipped: only the gate runs, expecting refusal.
            std::printf("Running app_drivers mock-harness gate (shipped library):\n");
            test_mock_harness_gate(false);
            test_fail_closed_without_a_wall();
            test_admin_from_authority_not_record();
            test_live_driver_restarts_when_its_wall_changes();
            test_handover_refreshes_previous_wall_version();
            test_handover_keeps_only_a_matching_decision();
            test_swap_validates_session_identity_and_launch_settings();
            CHECK(g_checks.load() > 0);
            std::printf("ALL PASSED (%d assertions)\n", g_checks.load());
            return 0;
        }
    }

    if (run_unit) {
        std::printf("Running app_drivers unit tests:\n");
#if !defined(_WIN32)
        test_killed_child_is_reaped_at_close();
#endif
        test_json_parser_and_protocol();
        test_claude_streamed();
        test_claude_unstreamed();
        test_claude_distinct_ids();
        test_claude_fallback_identity();
        test_claude_boundaries();
        test_codex_will_retry();
        test_codex_no_retry_quota_fallback();
        test_codex_interrupted_text_boundary();
        test_codex_stop_targets_vendor_turn();
        test_codex_late_completion_preserves_new_turn();
        test_codex_text_completion_once();
        test_codex_token_usage_meter();
        test_claude_turn_zero();
        test_codex_turn_zero();
        test_grok_native_children_outlive_parent_reply();
        test_grok_idle_adapter_suppresses_reply_and_keeps_tool_notices();
        test_session_manager_ignores_unowned_text_and_preserves_background_activity();
        test_codex_idless_and_partial();
        test_pq_hybrid_ed25519_and_mldsa65();
        test_antigravity_settings_and_worker_agent();
        test_all_five_harness_wall_and_launch_specs();
        test_harness_adapters_and_catalog_sweep();
        test_claude_context_is_its_last_messages();
        test_session_meter_and_nexus_health();
        test_credits_reset_at_hold_and_auto_wake();
        test_poll_session_reaps_eof_on_a_later_poll_without_sleeping();
        test_exit_zero_only_owes_return_for_open_work();
        test_exit_zero_reaps_after_final_stdout();
        test_eof_final_done_keeps_queued_prompt_off_closing_driver();
        test_one_turn_child_separation_and_ended_work_return();
        test_harness_updater_pq_verify_canary_and_rollback();
        test_committed_head_instructions_and_memory_md();
        test_codex_failed_turn_keeps_driver_and_child();
        test_codex_boot_waits_for_thread_before_first_prompt();
        test_codex_boot_timeout_preserves_queued_prompt();
        test_codex_generated_image_staging_and_adapter();
        test_person_steer_preempts_antigravity_mcp_without_cancel();
        test_antigravity_canceled_statuses_end_the_mcp_call();
        test_antigravity_canceled_parent_tool_settle_behaviour();
        test_r244_antigravity_quota_usage_update_and_usage_report();
        test_r243_seal_growing_text_before_mid_turn_commands();
        test_r249_antigravity_silent_empty_output_and_whitespace_reply_filter();
        test_r250_antigravity_back_to_back_steer_fifo_no_midflight_cancel();
        test_antigravity_ordered_stop_keeps_unwritten_peer_steers(/*scrub=*/false);
        test_antigravity_ordered_stop_keeps_unwritten_peer_steers(/*scrub=*/true);
        test_r251_antigravity_agents_manage_subagents_kill_and_kill_all();
        test_zero_alloc_steady_state_line_scanner_and_adversarial();
        test_empty_user_submit_never_opens_or_queues_a_turn();
        test_empty_user_queue_entry_is_removed_on_recovery();
        test_v1_0_38_to_42_ports_and_slice2_inline_fixes();
        test_muse_room_stages_per_model_and_effort_definitions_with_plain_at_medium();
        test_muse_typed_child_shows_its_own_model_and_effort();
        test_muse_instructions_name_the_staged_typed_models();
        test_muse_startup_text_names_the_staged_typed_models();
        test_v1_0_44_max_subagents_child_models_and_swap_credits();
        test_h2_person_prompt_wakes_down_driver_and_respects_holds();
        test_terminal_notice_order_and_no_prompt_replay();
        test_adapter_exception_closes_only_its_turn();
        test_throwing_queued_write_consumes_the_turn();
        test_clear_retires_busy_driver_and_leaves_nothing_waiting();
        test_h10_queue_drains_on_error_and_fifo_no_overtake();
        test_legacy_session_open_line_decodes_as_unknown();
        test_stop_blank_slate_and_stay_stopped();
        test_h10_ratelimit_drain_wake_preserve_and_peer_flag();
        test_dead_pipe_start_and_preempt_propagate_failed();
        test_stdout_framing_oversized_and_unparseable_preserves_done();
        test_vendor_line_cap_64mib_reader();
        test_vendor_line_cap_split_reads_and_skips();
        test_vendor_line_over_cap_ends_turn_and_stops_driver();
        test_vendor_line_over_cap_turn_rule_edges();
        test_vendor_reader_edges();
        test_driver_stderr_redacted_log_and_exit_cause();
        test_stderr_tail_bounds_and_quote();
        test_driver_stderr_handover_waits_for_block_end();
        test_driver_stderr_handover_inside_long_key_and_hold_deadline();
        test_codex_boot_exit_quotes_stderr();
        test_h20_corrupt_session_quarantined_without_bricking_open();
        test_driver_terminal_outcomes_project_matching_turn();
        test_pr1280_failed_open_keeps_queue_steers_and_no_phantom();
        test_direct_queued_write_requires_evidence_to_retry();
        test_a_prompt_to_a_driver_just_dead_is_kept();
        test_a_refused_message_is_not_kept();
        test_muse_waiting_steer_requires_a_recoverable_prompt_frame();
        test_pr1280_record_cap_steer_escape_and_wake();
        test_terminal_projection_persists_until_next_turn();
        test_mock_harness_gate(true);
        test_fail_closed_without_a_wall();
        test_admin_from_authority_not_record();
        test_live_driver_restarts_when_its_wall_changes();
        test_handover_refreshes_previous_wall_version();
        test_handover_keeps_only_a_matching_decision();
        test_swap_validates_session_identity_and_launch_settings();
        test_swap_recovers_lost_or_refused_driver();
        test_driver_base_env_rules();
        test_driver_env_allow_list_per_harness_and_seat();
        test_no_keychain_git_env_rules();
        test_codex_shell_gets_no_keychain_names();
        test_claude_bypass_only_behind_the_wall();
        test_claude_partial_messages_stream_through_session();
        {
            // Walled non-admin TMPDIR contract across all 5 harnesses:
            // - With account_home set: TMPDIR is <account_home>/tmp (<account_home>/.grok/tmp for Grok).
            // - With account_home empty and wall_tmp_dir set: TMPDIR is wall_tmp_dir (never /tmp).
            // - With account_home empty, wall_tmp_dir empty, and admin=false: TMPDIR is never /tmp.
            const std::map<std::string, std::string> base = {{"PATH", "/usr/bin:/bin"}};
            for (const Harness h : {Harness::Claude, Harness::Codex, Harness::Antigravity, Harness::Grok, Harness::Muse}) {
                const auto env_acct = build_process_env(h, "/srv/accounts/seat1", base, false, std::nullopt, "/srv/state/tmp/seat1");
                CHECK(env_acct.at("HOME") == "/srv/accounts/seat1");
                const std::string want_acct_tmp = (h == Harness::Grok) ? "/srv/accounts/seat1/.grok/tmp" : "/srv/accounts/seat1/tmp";
                CHECK(env_acct.at("TMPDIR") == want_acct_tmp);
                CHECK(env_acct.at("TMPPREFIX") == want_acct_tmp + "/zsh");
                CHECK(env_acct.at("PYTHONPYCACHEPREFIX") == want_acct_tmp + "/pycache");
                CHECK(env_acct.at("GOCACHE") == "/srv/accounts/seat1/.cache/go-build");
                CHECK(env_acct.at("GOPATH") == "/srv/accounts/seat1/.cache/go");
                CHECK(env_acct.at("GOMODCACHE") == "/srv/accounts/seat1/.cache/go/pkg/mod");
                CHECK(env_acct.at("GOENV") == "/srv/accounts/seat1/.cache/go/env");
                CHECK(env_acct.at("CARGO_HOME") == "/srv/accounts/seat1/.cache/cargo");
                CHECK(env_acct.at("PIP_CACHE_DIR") == "/srv/accounts/seat1/.cache/pip");
                CHECK(env_acct.at("npm_config_cache") == "/srv/accounts/seat1/.cache/npm");

                const auto env_wall_tmp = build_process_env(h, "", base, false, std::nullopt, "/srv/state/tmp/seat1");
                CHECK(env_wall_tmp.at("TMPDIR") == "/srv/state/tmp/seat1");
                CHECK(env_wall_tmp.at("TMPDIR") != "/tmp");

                const auto env_no_home = build_process_env(h, "", base, false);
                CHECK(env_no_home.find("TMPDIR") == env_no_home.end());
            }
            const auto env_admin = build_process_env(Harness::Claude, "", base, true);
            CHECK(env_admin.at("TMPDIR") == "/tmp");
            std::printf("  PASS test_walled_driver_tmpdir_contract\n");
        }
        test_h5_claude_background_agents_shells_and_monitors();
        test_claude_own_turn_is_the_wake();
        test_claude_own_turn_leaves_deferred_return_owed();
        test_claude_uncounted_bash_does_not_keep_a_tool_task();
        test_claude_nested_agent_is_not_a_child_of_the_main_ai();
        test_no_credential_sign_in_hold_clears_and_resumes();
    }
    if (run_func) {
        std::printf("Running app_drivers functional tests:\n");
        test_real_os_subprocess_cli();
        test_h3_large_prompt_and_write_failure_rollback();
        test_no_factory_fallback_scrubs_structural_secrets();
        test_a_held_word_is_matched_without_regard_to_case();
        test_sigpipe_on_exited_driver_does_not_kill_server_c3();
        test_claude_steer_emits_stream_json();
        test_posix_host_oversized_stdout_line_recovery();
        test_posix_host_stderr_megabyte_does_not_stall();
        test_posix_host_final_stderr_drain();
#if !defined(_WIN32)
        test_swap_reaps_orphaned_posix_driver();
        test_posix_spawn_does_not_keep_other_driver_stdin_open();
        test_posix_spawn_preserves_named_descriptor();
        test_posix_handover_preserves_partial_stdout();
        test_posix_handover_checks_child_ownership();
        test_posix_spawn_no_execvp_env_leak();
#endif
    }

    CHECK(g_checks.load() > 0);
    std::printf("ALL PASSED (%d assertions)\n", g_checks.load());
    return 0;
}
