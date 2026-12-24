// Offline status parity with v1.0.80. Each case has a separate mock process and room.
#include "sessions.h"
#include "json.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace nexus::app::drivers;
namespace st = nexus::app::store;

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

struct Rig {
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    std::vector<JsonValue> writes;
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;

    Rig(Harness h, const std::string& name) {
        host.set_reply_handler([this](std::string_view line) {
            JsonValue msg;
            CHECK(parse_json(line, msg).is_ok());
            writes.push_back(std::move(msg));
            return std::vector<std::string>{};
        });
        const auto home = std::filesystem::absolute("status-" + name).string();
        std::filesystem::create_directories(home);
        CHECK(st::Store::open(fs, "status", st::OpenOptions{}, store).is_ok());
        CHECK(DriverSessionManager::open(*store, host, "srv", home, mgr).is_ok());
        mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>&,
                                 std::vector<int>&) { return Status::ok(); });
        SessionConfig cfg;
        cfg.session_id = "1";
        cfg.ai_name = "demo";
        cfg.account = "sample";
        cfg.binary = "mock-vendor";
        cfg.account_home = home;
        cfg.project_dir = home;
        cfg.harness = h;
        cfg.model = "A";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        CHECK(mgr->start_driver("1").is_ok());
        receive(R"({"jsonrpc":"2.0","id":1,"result":{}})", 100);
    }

    void receive(std::string_view line, std::uint64_t now) {
        host.enqueue_stdout_all(line);
        CHECK(mgr->poll_session("1", 0, now).is_ok());
    }
    const SessionSnapshot& snap() const { return *mgr->session("1"); }
};

// Hub::answerPendingUsage. Supply the late reading through the adapter, independent of the lookup transport.
void usage() {
    Rig r(Harness::Codex, "usage");
    r.receive(R"({"id":2,"result":{"thread":{"id":"thread"}}})", 200);
    CHECK(r.mgr->usage_report("1").empty());
    CHECK(r.mgr->submit_user_command("1", "/usage").is_ok());
    const auto before = r.snap().transcript.size();
    r.receive(R"({"method":"account/rateLimits/updated","params":{"rateLimits":{"primary":{"windowDurationMins":300,"usedPercent":72}}}})", 2200);
    const auto card = r.mgr->usage_report("1");
    CHECK(card.find("72% used") != std::string::npos);
    bool displayed = false;
    for (auto i = before; i < r.snap().transcript.size(); ++i) {
        const auto& item = r.snap().transcript[i];
        if (item.kind == SessionSnapshot::TranscriptItem::Kind::Notice && item.text == card) displayed = true;
    }
    CHECK(displayed);
}

// backends.py acp_select. The session offers A and B through a model config option.
void switch_model(Harness h, const std::string& name) {
    Rig r(h, name);
    r.receive(R"({"jsonrpc":"2.0","id":2,"result":{"sessionId":"root","configOptions":[{"id":"model","category":"model","name":"Model","type":"select","currentValue":"A","options":[{"value":"A","name":"A"},{"value":"B","name":"B"}]}]}})", 200);
    CHECK(r.snap().vendor_session_id == "root");
    CHECK(r.mgr->submit_prompt("1", "Start", nullptr, false, 300).is_ok());
    CHECK(r.writes.back().get_str("method") == "session/prompt");
    const auto prompt = r.writes.back().get_u64("id");
    CHECK(prompt && r.snap().open_turn != 0);
    const auto start = r.writes.size();
    CHECK(r.mgr->apply_model_effort_command("1", true, "B", "").is_ok());
    CHECK(r.snap().config.model == "B");
    r.receive(R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Ready"}}}})", 400);
    r.receive(R"({"jsonrpc":"2.0","id":)" + std::to_string(*prompt) + R"(,"result":{"stopReason":"end_turn"}})", 500);
    CHECK(r.snap().open_turn == 0);
    CHECK(r.mgr->submit_prompt("1", "Continue", nullptr, false, 600).is_ok());
    bool selected_b_before_prompt = false;
    for (auto i = start; i < r.writes.size(); ++i) {
        const auto method = r.writes[i].get_str("method");
        if (method == "session/prompt") break;
        if (method != "session/set_config_option") continue;
        const auto* p = r.writes[i].get("params");
        CHECK(p && p->get_str("sessionId") == "root" && p->get_str("configId") == "model");
        selected_b_before_prompt = p->get_str("value") == "B";
    }
    CHECK(selected_b_before_prompt);
}
} // namespace

int main(int argc, char** argv) {
    CHECK(argc == 2);
    const std::string name = argv[1];
    if (name == "usage") usage();
    else if (name == "grok") switch_model(Harness::Grok, name);
    else if (name == "antigravity") switch_model(Harness::Antigravity, name);
    else return 2;
}
