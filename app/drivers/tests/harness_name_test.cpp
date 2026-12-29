// Codex names its thread when the thread starts and when that thread's name changes.
// v1 drivers/rpc/nexus_rpc/harness_name.py. HarnessAdapter alone: no process, clock or file.

#include "adapters.h"
#include "harness_name.h"
#include "json.h"
#include "protocol.h"

#include <cstdio>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

using namespace nexus::app::drivers;

#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(std::string(#expr) + " at line " + std::to_string(__LINE__)); } while (false)

namespace {

std::vector<std::string> names_of(const std::vector<proto::DriverMessage>& events) {
    std::vector<std::string> out;
    for (const auto& event : events) {
        if (const auto* name = std::get_if<proto::HarnessName>(&event)) out.push_back(name->text);
    }
    return out;
}

std::string tab_gap() { return std::string(1, static_cast<char>(9)); }

void test_collapse_and_codec() {
    CHECK(collapse_harness_name("  Ship" + tab_gap() + "the  build  ") == "Ship the build");
    std::string linesep = "A";
    linesep.push_back(static_cast<char>(0xE2));
    linesep.push_back(static_cast<char>(0x80));
    linesep.push_back(static_cast<char>(0xA8));
    linesep += "B";
    CHECK(collapse_harness_name(linesep) == "A B");
    CHECK(collapse_harness_name(std::string("Ship") + static_cast<char>(1) + "it") == "Shipit");
    CHECK(collapse_harness_name("   ").empty());
    CHECK(!codex_thread_name(JsonValue::object()));
    JsonValue thread;
    CHECK(parse_json(R"({"id":"thr-1"})", thread).is_ok());
    CHECK(!codex_thread_name(thread));
    CHECK(parse_json(R"({"id":"thr-1","name":null})", thread).is_ok());
    CHECK(!codex_thread_name(thread));
    CHECK(parse_json(R"({"id":"thr-1","name":"  Ship the build  "})", thread).is_ok());
    CHECK(codex_thread_name(thread) == std::optional<std::string>("Ship the build"));

    JsonValue params;
    CHECK(parse_json(R"({"threadId":"thr-1","threadName":"Other"})", params).is_ok());
    CHECK(!codex_name_of("thread/name/updated", &params, "thr-2"));
    CHECK(codex_name_of("thread/name/updated", &params, "thr-1") == std::optional<std::string>("Other"));
    CHECK(parse_json(R"({"threadId":"thr-1","threadName":null})", params).is_ok());
    CHECK(codex_name_of("thread/name/updated", &params, "thr-1") == std::optional<std::string>(""));
    CHECK(parse_json(R"({"threadId":"thr-1"})", params).is_ok());
    CHECK(codex_name_of("thread/name/updated", &params, "thr-1") == std::optional<std::string>(""));
    CHECK(!codex_name_of("session/update", &params, "thr-1"));
    CHECK(!muse_name_of("session/nameChanged", &params, ""));
    CHECK(parse_json(R"({"sessionId":"ses-1","name":"  Field work  "})", params).is_ok());
    CHECK(!muse_name_of("session/nameChanged", &params, "ses-2"));
    CHECK(muse_name_of("session/nameChanged", &params, "ses-1") == std::optional<std::string>("Field work"));
    CHECK(parse_json(R"({"sessionId":"ses-1"})", params).is_ok());
    CHECK(muse_name_of("session/nameChanged", &params, "ses-1") == std::optional<std::string>(""));
    CHECK(!muse_name_of("turn/started", &params, "ses-1"));
    CHECK(parse_json(R"({"sessionId":"ses-1","update":{"sessionUpdate":"session_info_update","title":"  Plot the bed  "}})", params).is_ok());
    CHECK(acp_title_of("session/update", &params, "ses-1") == std::optional<std::string>("Plot the bed"));
    CHECK(!acp_title_of("session/update", &params, "ses-2"));
    CHECK(parse_json(R"({"sessionId":"ses-1","update":{"sessionUpdate":"session_info_update"}})", params).is_ok());
    CHECK(!acp_title_of("session/update", &params, "ses-1"));
    CHECK(parse_json(R"({"sessionId":"ses-1","update":{"sessionUpdate":"session_info_update","title":null}})", params).is_ok());
    CHECK(acp_title_of("session/update", &params, "ses-1") == std::optional<std::string>(""));

    const std::string line = proto::encode_driver_message(proto::HarnessName{"Ship the build"});
    proto::DriverMessage back;
    CHECK(proto::decode_driver_message(line, back).is_ok());
    const auto* named = std::get_if<proto::HarnessName>(&back);
    CHECK(named && named->text == "Ship the build");
    CHECK(proto::decode_driver_message(R"({"kind":"name"})", back).is_ok());
    named = std::get_if<proto::HarnessName>(&back);
    CHECK(named && named->text.empty());
    CHECK(proto::decode_driver_message(R"({"kind":"thinking"})", back).is_ok());
    CHECK(std::holds_alternative<proto::Unknown>(back));
}

void test_codex_lines() {
    HarnessAdapter adapter(Harness::Codex);
    adapter.bind_codex_thread("thr-1");
    std::vector<proto::DriverMessage> events;
    // A JSON string holds the two characters backslash and t. A raw tab is not JSON.
    const char* started =
        R"({"id":1,"result":{"thread":{"id":"thr-1","name":"  Ship\tthe build  "}}})";
    CHECK(adapter.feed_vendor_line(started, 0, events).is_ok());
    CHECK(names_of(events) == std::vector<std::string>({"Ship the build"}));
    CHECK(adapter.feed_vendor_line(
              R"({"jsonrpc":"2.0","method":"thread/name/updated","params":{"threadId":"thr-1","threadName":"Ship the build"}})",
              0, events)
              .is_ok());
    CHECK(names_of(events).empty());
    CHECK(adapter.feed_vendor_line(
              R"({"jsonrpc":"2.0","method":"thread/name/updated","params":{"threadId":"thr-2","threadName":"Other"}})",
              0, events)
              .is_ok());
    CHECK(names_of(events).empty());
    CHECK(adapter.feed_vendor_line(
              R"({"id":9,"result":{"thread":{"id":"thr-9","name":"Beta"}}})",
              0, events)
              .is_ok());
    CHECK(names_of(events).empty());
    CHECK(adapter.feed_vendor_line(
              R"({"jsonrpc":"2.0","method":"thread/name/updated","params":{"threadId":"thr-1","threadName":null}})",
              0, events)
              .is_ok());
    CHECK(names_of(events) == std::vector<std::string>({""}));
    CHECK(adapter.feed_vendor_line(R"({"id":2,"result":{"thread":{"id":"thr-1"}}})", 0, events).is_ok());
    CHECK(names_of(events).empty());
    CHECK(adapter.feed_vendor_line(
              R"({"jsonrpc":"2.0","method":"thread/name/updated","params":{"threadId":"thr-1","threadName":""}})",
              0, events)
              .is_ok());
    CHECK(names_of(events).empty());
    CHECK(adapter.feed_vendor_line(
              R"({"jsonrpc":"2.0","method":"thread/name/updated","params":{"threadId":"thr-1","threadName":"Again"}})",
              0, events)
              .is_ok());
    CHECK(names_of(events) == std::vector<std::string>({"Again"}));
}


void test_muse_lines() {
    HarnessAdapter adapter(Harness::Muse);
    std::vector<proto::DriverMessage> events;
    CHECK(adapter.feed_vendor_line(
              R"({"jsonrpc":"2.0","method":"session/nameChanged","params":{"sessionId":"ses-1","name":"Early"}})",
              0, events)
              .is_ok());
    CHECK(names_of(events).empty());
    CHECK(adapter.feed_vendor_line(R"({"id":1,"result":{"session":{"sessionId":"ses-1"}}})", 0, events).is_ok());
    CHECK(names_of(events).empty());
    CHECK(adapter.feed_vendor_line(
              R"({"jsonrpc":"2.0","method":"session/nameChanged","params":{"sessionId":"ses-1","name":"  Field work  "}})",
              0, events)
              .is_ok());
    CHECK(names_of(events) == std::vector<std::string>({"Field work"}));
    CHECK(adapter.feed_vendor_line(
              R"({"jsonrpc":"2.0","method":"session/nameChanged","params":{"sessionId":"ses-1","name":"Field work"}})",
              0, events)
              .is_ok());
    CHECK(names_of(events).empty());
    CHECK(adapter.feed_vendor_line(
              R"({"jsonrpc":"2.0","method":"session/nameChanged","params":{"sessionId":"ses-9","name":"Other"}})",
              0, events)
              .is_ok());
    CHECK(names_of(events).empty());
    CHECK(adapter.feed_vendor_line(
              R"({"jsonrpc":"2.0","method":"session/nameChanged","params":{"sessionId":"ses-1","name":null}})",
              0, events)
              .is_ok());
    CHECK(names_of(events) == std::vector<std::string>({""}));
    CHECK(adapter.feed_vendor_line(
              R"({"jsonrpc":"2.0","method":"session/nameChanged","params":{"sessionId":"ses-1","name":""}})",
              0, events)
              .is_ok());
    CHECK(names_of(events).empty());
    CHECK(adapter.feed_vendor_line(
              R"({"jsonrpc":"2.0","method":"session/nameChanged","params":{"sessionId":"ses-1","name":"Again"}})",
              0, events)
              .is_ok());
    CHECK(names_of(events) == std::vector<std::string>({"Again"}));
}


void test_acp_titles() {
    HarnessAdapter adapter(Harness::Grok);
    std::vector<proto::DriverMessage> events;
    const char* titled =
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"ses-1","update":{"sessionUpdate":"session_info_update","title":"  Plot the bed  "}}})";
    CHECK(adapter.feed_vendor_line(titled, 0, events).is_ok());
    CHECK(names_of(events).empty());
    adapter.bind_loaded_session("ses-1");
    CHECK(adapter.feed_vendor_line(titled, 0, events).is_ok());
    CHECK(names_of(events) == std::vector<std::string>({"Plot the bed"}));
    CHECK(adapter.feed_vendor_line(
              R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"ses-1","update":{"sessionUpdate":"agent_message_chunk","content":"hi"}}})",
              0, events)
              .is_ok());
    CHECK(names_of(events).empty());
    CHECK(adapter.feed_vendor_line(
              R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"ses-9","update":{"sessionUpdate":"session_info_update","title":"Other"}}})",
              0, events)
              .is_ok());
    CHECK(names_of(events).empty());
    CHECK(adapter.feed_vendor_line(
              R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"ses-1","update":{"sessionUpdate":"session_info_update","title":null}}})",
              0, events)
              .is_ok());
    CHECK(names_of(events) == std::vector<std::string>({""}));

    HarnessAdapter anti(Harness::Antigravity);
    CHECK(anti.feed_vendor_line(
              R"({"id":1,"result":{"sessionId":"ses-1"}})",
              0, events)
              .is_ok());
    CHECK(names_of(events).empty());
    CHECK(anti.feed_vendor_line(titled, 0, events).is_ok());
    CHECK(names_of(events) == std::vector<std::string>({"Plot the bed"}));
    CHECK(anti.feed_vendor_line(
              R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"ses-9","update":{"sessionUpdate":"session_info_update","title":"Other"}}})",
              0, events)
              .is_ok());
    CHECK(names_of(events).empty());
}

}  // namespace

int main() {
    try {
        test_collapse_and_codec();
        test_codex_lines();
        test_muse_lines();
        test_acp_titles();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "app_drivers_harness_name_test: %s\n", error.what());
        return 1;
    }
    std::printf("app_drivers_harness_name_test passed\n");
    return 0;
}
