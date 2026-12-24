// v1.0.80 src/server/supervisor.cpp:1307-1318,1543-1552.
#include "sessions.h"
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using namespace nexus::app::drivers;
namespace st = nexus::app::store;
#define REQUIRE(x) do { if (!(x)) { std::fprintf(stderr, "failed: %s\n", #x); return 2; } } while (false)

int main(int argc, char** argv) {
    REQUIRE(argc == 2);
    const bool cumulative = std::string_view(argv[1]) == "cumulative";
    REQUIRE(cumulative || std::string_view(argv[1]) == "done");
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    MockProcessHost host;
    host.set_reply_handler([](std::string_view) { return std::vector<std::string>{}; });
    std::unique_ptr<DriverSessionManager> mgr;
    REQUIRE(st::Store::open(mem, "meter", st::OpenOptions{}, store).is_ok());
    REQUIRE(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok());
    mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&,
                             std::vector<std::string>&, std::vector<int>&) { return Status::ok(); });
    mgr->set_admin_authority([](const std::string&) { return true; });
    SessionConfig cfg;
    cfg.session_id = cfg.ai_name = "meter";
    cfg.harness = Harness::Mock;
    cfg.account = "acct";
    cfg.binary = "/bin/driver";
    REQUIRE(mgr->create_or_update_session(cfg).is_ok());
    REQUIRE(mgr->start_driver("meter").is_ok());
    std::uint64_t now = 1000;
    for (int input : {10, 0, 7}) {
        proto::Done done;
        REQUIRE(mgr->submit_prompt("meter", "work", &done.turn, false, now++).is_ok());
        REQUIRE(done.turn != 0);
        if (input) {
            proto::Usage usage;
            usage.input = input;
            if (cumulative) host.enqueue_stdout_all(proto::encode_driver_message(usage));
            else done.usage = usage;
        }
        done.session_cost_usd = static_cast<double>(done.turn);
        host.enqueue_stdout_all(proto::encode_driver_message(done));
        REQUIRE(mgr->poll_session("meter", 0, now++).is_ok());
        const auto* s = mgr->session("meter");
        REQUIRE(s && s->meter && s->meter->tokens);
        REQUIRE(s->meter->cost_usd == done.session_cost_usd);
        const std::uint64_t expected = input == 7 ? (cumulative ? 7 : 17) : 10;
        const auto actual = s->meter->tokens->input;
        std::fprintf(stderr, "%s input %llu expected %llu\n", argv[1],
                     static_cast<unsigned long long>(actual), static_cast<unsigned long long>(expected));
        REQUIRE(actual == expected);
    }
}
