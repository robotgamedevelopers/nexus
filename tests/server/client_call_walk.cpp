// Two live preference endpoints with an in-memory transport. The work promise
// replaces the window's disk write. No timers, threads or network are needed.
// The seed chooses which window issues the first call. Both orders run in CI.
#include "link/client_call.h"
#include "server/window_relay.h"

#include <array>
#include <fstream>
#include <future>
#include <string>

namespace {
using namespace nexus;

struct Link {
    std::uint64_t id;
    std::string client;
    bool takesCalls = true;
    bool takesTemplate = false;
    server::WindowCall call{};
};

struct Walk {
    std::array<Link, 2> links{{{11, "a"}, {22, "b"}}};
    std::array<link::ClientCalls, 2> windows;
    std::array<std::promise<std::string>, 2> jobs;
    std::uint64_t next = 1;
    std::uint64_t started = 0, replied = 0, finished = 0;
    bool error = false;
    int rows = 0;
    std::ofstream out;

    sync::Sessions state(int w) const {
        sync::Sessions s;
        server::publishUi(links[w], s);
        return s;
    }

    void record(const char* op, int w, std::uint64_t id = 0) {
        if (rows++) out << ",\n";
        out << "  [op |-> \"" << op << "\", win |-> \"" << links[w].client << "\", id |-> " << id
            << ", a |-> " << state(0).clientCallId() << ", b |-> " << state(1).clientCallId()
            << ", started |-> " << started << ", replied |-> " << replied
            << ", finished |-> " << finished << ", error |-> " << (error ? "TRUE" : "FALSE") << "]";
        started = replied = finished = 0;
        error = false;
    }

    void issue(int w, std::uint64_t id) {
        driver::House h;
        h.verb = "check";
        h.value = R"({"version":1,"settings":{}})";
        h.turn = id;
        h.nonce = std::to_string(id);
        const auto why = server::beginUi(links, next, 100, 7, 8, links[w].id, "ada", h, "now");
        if (!why.empty()) error = true;
        record("issue", w, id);
    }

    // Use the actual reply after the worker completes. A repeated snapshot
    // must never start another edit even after the first worker has finished.
    sync::Action poll(int w, bool complete = false) {
        if (complete) jobs[w].set_value(R"({"ok":true})");
        const auto s = state(w);
        auto reply = windows[w].step(s.clientCallId(), s.clientCall(), [&](const std::string& request) {
            started = s.clientCallId();
            if (request != R"({"verb":"check","config":{"version":1,"settings":{}}})") error = true;
            jobs[w] = std::promise<std::string>{};
            return jobs[w].get_future();
        });
        if (reply) {
            replied = reply->request;
            if (reply->kind != sync::ActionKind::ClientReply || reply->text != R"({"ok":true})") error = true;
        }
        record(complete ? "complete" : "poll", w);
        return reply.value_or(sync::Action{});
    }

    auto finish() {
        return [this](const server::WindowCall::Target& target, const driver::BusResult& result) {
            finished = target.turn;
            error = !result.error.empty();
            if (result.nonce != std::to_string(target.turn) || (!error && result.receipt.empty())) finished = 99;
        };
    }
};
} // namespace

int main(int argc, char** argv) {
    if (argc < 4 || argc > 5 || std::string(argv[2]) != "17") return 2;
    const std::string seed = argv[1];
    if (seed != "1" && seed != "2") return 2;
    const int a = seed == "1" ? 0 : 1;
    const int b = 1 - a;
    const std::string fault = argc == 5 ? argv[4] : "";
    if (!fault.empty() && fault != "--faulty-wrong-link" && fault != "--faulty-repeat" &&
            fault != "--faulty-reconnect" && fault != "--faulty-early") return 2;
    Walk walk;
    walk.out.open(argv[3]);
    if (!walk.out) return 2;
    walk.out << "---- MODULE ClientCallTraceData ----\nTrace == <<\n";
    walk.issue(a, 1);
    walk.issue(b, 2);
    walk.poll(a);
    walk.poll(b);
    const auto reply = walk.poll(a, true);
    if (fault == "--faulty-repeat") walk.windows[a].connected();
    walk.poll(a);
    server::receiveUi(walk.links[fault == "--faulty-wrong-link" ? a : b], reply, walk.finish());
    walk.record("receive", b, reply.request);
    server::receiveUi(walk.links[a], reply, walk.finish());
    walk.record("receive", a, reply.request);
    server::expireUi(walk.links[b], fault == "--faulty-early" ? 15100 : 15099, walk.finish());
    walk.record("early", b);
    server::expireUi(walk.links[b], 15100, walk.finish());
    walk.record("timeout", b);
    walk.poll(b, true);
    walk.issue(b, 3);
    walk.poll(b);
    auto stale = reply;
    stale.request = 2;   // a previously queued answer from this link
    server::receiveUi(walk.links[b], stale, walk.finish());
    walk.record("receive", b, stale.request);
    if (fault != "--faulty-reconnect")
        server::endUi(walk.links[b], {}, "Window reconnected.", walk.finish());
    walk.windows[b].connected();
    walk.record("disconnect", b);
    walk.poll(b, true);
    server::receiveUi(walk.links[a], reply, walk.finish());
    walk.record("receive", a, reply.request);
    walk.out << "\n>>\n====\n";
    walk.out.close();
    return walk.rows == 17 && walk.out ? 0 : 1;
}
