// Trace walk: drives the real session manager (sessions.h, model_limit.cpp) with a seeded random walk of the person, other
// AIs and a driver whose turns end at the model's limit, and writes what the manager holds after each step for TLC to
// check against models/AppModelLimit.tla (models/AppModelLimitTrace.tla). No process, clock, socket or file of its own but
// the trace.
//
//   app_drivers_model_limit_walk <seed> <steps> <out.tla> [--faulty-unchosen]
//
// --faulty-unchosen: the person's choice of another model never reaches the manager, and TLC refuses the trace.
#include "sessions.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

constexpr std::size_t kMaxQueue = 3;

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "model_limit_walk: %s\n", why.c_str());
    std::exit(1);
}

void ok(const Status& s, const char* what) {
    if (!s.is_ok()) fail(std::string(what) + ": " + s.message());
}

const char* tla(bool b) { return b ? "TRUE" : "FALSE"; }

}  // namespace

int main(int argc, char** argv) {
    const bool faulty = argc == 5 && std::string_view(argv[4]) == "--faulty-unchosen";
    if (argc != 4 && !faulty) {
        std::fprintf(stderr, "usage: app_drivers_model_limit_walk <seed> <steps> <out.tla> [--faulty-unchosen]\n");
        return 2;
    }
    std::mt19937_64 rng(std::strtoull(argv[1], nullptr, 10));
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);

    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    if (!st::Store::open(mem, "walk", st::OpenOptions{}, store).is_ok()) fail("cannot open the store");
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    ok(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr), "open");
    mgr->set_admin_authority([](const std::string&) { return true; });
    SessionConfig cfg;
    cfg.session_id = "s1";
    cfg.ai_name = "ada";
    cfg.harness = Harness::Mock;
    cfg.account = "main";
    cfg.model = "m0";
    cfg.binary = "/bin/driver";
    cfg.auto_account = true;
    mgr->set_auto_moves(true);
    ok(mgr->create_or_update_session(cfg), "create");
    const auto snap = [&]() -> const SessionSnapshot& { return *mgr->session("s1"); };
    const auto say = [&](const proto::DriverMessage& m) {
        host.enqueue_stdout_all(proto::encode_driver_message(m));
        ok(mgr->poll_session("s1", 0, 1000), "poll");
    };

    std::vector<std::string> trace;
    std::size_t words = 0, moves = 0, moved = 0, kept = 0, left = 0, models = 0, held = 0, chosen = 0, stopped_waiting = 0;
    while (trace.size() < steps) {
        const auto pick = rng() % 20;
        std::string op;
        if (pick < 7 && snap().queue.size() < kMaxQueue) {
            const bool peer = pick % 2 == 0;
            op = peer ? "peer" : "person";
            held += awaits_choice(snap());
            ok(mgr->submit_prompt("s1", op + " " + std::to_string(++words), nullptr, peer, 1000), "prompt");
        } else if (pick < 9 && snap().open_turn != 0) {
            op = "answer";
            proto::Done done;
            done.turn = snap().open_turn;
            done.outcome = proto::Outcome::Ok;
            say(done);
        } else if (pick < 12 && pick >= 9 && snap().open_turn != 0) {
            op = "limit";
            proto::Error error;
            error.turn = snap().open_turn;
            error.code = proto::ErrorCode::ModelLimit;
            error.cause = "at its limit";
            say(error);
        } else if (pick >= 12 && pick < 14) {
            op = "choose";
            chosen += awaits_choice(snap()) && !snap().queue.empty();
            if (!faulty) ok(mgr->set_model_or_effort("s1", true, "m" + std::to_string(++models)), "model");
        } else if (pick == 14) {
            op = "stop";
            stopped_waiting += awaits_choice(snap());
            ok(mgr->blank_slate("s1", nullptr), "stop");
        } else if (pick == 16 && snap().open_turn != 0) {
            op = "alimit";
            proto::Error error;
            error.turn = snap().open_turn;
            error.code = proto::ErrorCode::UsageLimit;
            error.cause = "the account's";
            say(error);
        } else if (pick >= 17 && pick < 19 && snap().open_turn == 0) {
            op = "move";
            moved += limit_holds(snap());
            SessionConfig other = snap().config;
            other.account = "a" + std::to_string(++moves);
            ok(mgr->create_or_update_session(other), "another account");
            ok(mgr->poll_session("s1", 0, 1000), "poll");
        } else if (pick == 19 && snap().model_limit.moving) {
            op = "left";
            ++left;
            kept += !snap().queue.empty();
            ok(mgr->limit_left("s1", 1000), "left");
        } else if (pick == 15 && snap().stopped_by_person) {
            op = "endstop";
            ok(mgr->end_stop_by_person("s1", 1000), "end of the stop");
        } else {
            continue;
        }
        const SessionSnapshot& s = snap();
        std::string q = "<<";
        for (std::size_t i = 0; i < s.queue.size(); ++i) q += std::string(i ? ", " : "") + (s.queue[i].is_wake ? "\"go\"" : s.queue[i].is_peer ? "\"peer\"" : "\"person\"");
        trace.push_back("[op |-> \"" + op + "\", open |-> " + tla(s.open_turn != 0) + ", waiting |-> \"" + (awaits_choice(s) ? "model" : limit_holds(s) ? "account" : "no") + "\"" +
                        ", stopped |-> " + tla(s.stopped_by_person) + ", down |-> " + tla(s.driver_down) + ", req |-> \"" +
                        (s.request.text.empty() ? "no" : s.request.is_peer ? "peer" : "person") + "\"" + ", q |-> " + q + ">>]");
    }
    if (!faulty && (held == 0 || moved == 0 || left == 0 || kept == 0 || chosen == 0 || stopped_waiting == 0)) fail("a walk that holds, chooses or stops nothing checks too little");
    std::ofstream out(argv[3]);
    out << "---- MODULE AppModelLimitTraceData ----\n\\* Written by app/drivers/tests/model_limit_walk.cpp.\nTrace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) out << "  " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    out << ">>\n====\n";
    out.close();
    if (!out) fail("cannot write the trace");
    std::printf("records %zu, %zu held, %zu chosen, %zu stopped\n", trace.size(), held, chosen, stopped_waiting);
    return 0;
}
