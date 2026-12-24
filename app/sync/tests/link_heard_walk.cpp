// A seeded walk over the real LinkHeard (app/sync/link_heard.h) on a real WindowSync and ServerSync, whose trace TLC
// checks against models/AppLinkHeard.tla (models/AppLinkHeardTrace.tla):
//
//   app_sync_link_heard_walk <seed> <steps> <out.tla> [--faulty-unasked]
//
// The walk is the clock (units of 1500 ms), the frames of the window, and the server's turns; a server that died takes
// none. A running server answers within one unit. A pure function of its arguments. --faulty-unasked never sends the
// question: the model knows it was asked, so it cannot let the time pass, and TLC refuses the trace.
#include "link_heard.h"
#include "session_cursor.h"
#include "store.h"
#include "sync.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <vector>

using namespace nexus::app::sync;
namespace st = nexus::app::store;

namespace {

void need(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "link_heard_walk: %s\n", what);
    std::exit(1);
}

struct Record {
    std::string op;
    bool lost = false, asked = false;
};

}  // namespace

int main(int argc, char** argv) {
    const bool faulty = argc == 5 && std::string_view(argv[4]) == "--faulty-unasked";
    if (argc != 4 && !faulty) {
        std::fprintf(stderr, "usage: app_sync_link_heard_walk <seed> <steps> <out.tla> [--faulty-unasked]\n");
        return 2;
    }
    std::mt19937_64 rng(std::strtoull(argv[1], nullptr, 10));
    const long steps = std::strtol(argv[2], nullptr, 10);

    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    need(st::Store::open(fs, "heard", st::OpenOptions{}, store).is_ok(), "store");
    MemoryChannelPair link;
    ServerSync server(*store, link.server_side());
    WindowSync window(link.window_side());
    need(server.start().is_ok(), "server");
    for (int i = 0; i < 4 && !window.ready(); ++i) need(window.tick().is_ok() && server.tick().is_ok(), "hello");
    need(window.tick().is_ok() && window.ready(), "the window has its server's state");

    LinkHeard heard;
    std::uint64_t now = 1000;
    need(!heard.observe(window.ready(), window.arrivals(), now), "nothing is asked of a link just heard");
    bool alive = true, question = false, lost = false;
    int waited = 0, said = 0, losses = 0, asks = 0;
    std::vector<Record> records;
    const auto record = [&](const char* op) { records.push_back({op, lost, heard.asked()}); };
    for (long k = 0; k < steps; ++k) {
        const auto pick = rng() % 20;
        if (pick < 8 && !(alive && question && waited >= 1 && !faulty)) {
            now += 1500;
            waited = alive && question ? waited + 1 : 0;
            record("time");
        } else if (pick < 15) {
            need(window.tick().is_ok(), "window tick");
            if (heard.observe(window.ready(), window.arrivals(), now)) {
                question = true;
                ++asks;
                if (!faulty) window.ask_heard();
            }
            const bool was = lost;
            lost = link_lost(LinkPhase::Connected, heard.heard_ms_ago(now));
            losses += lost && !was;
            record("frame");
        } else if (pick < 17 && alive && question && !faulty) {
            need(server.tick().is_ok(), "server tick");
            question = false;
            waited = 0;
            record("serve");
        } else if (pick == 17 && alive && !faulty) {
            const std::string text = std::to_string(++said);
            need(store->transact([&](st::Transaction& tx) {
                          return tx.put("roster", "word", st::Bytes(text.begin(), text.end()));
                      }).is_ok() && server.tick().is_ok(), "the server says something");
            question = false;
            waited = 0;
            record("say");
        } else if (pick == 18 && alive && rng() % 3 == 0) {
            alive = false;
            waited = 0;
            record("die");
        } else if (pick == 19 && !alive && rng() % 3 == 0) {
            alive = true;
            record("go on");
        } else {
            --k;
        }
    }
    std::ofstream f(argv[3]);
    f << "---- MODULE AppLinkHeardTraceData ----\n\\* Written by app/sync/tests/link_heard_walk.cpp.\nTrace == <<\n";
    for (std::size_t i = 0; i < records.size(); ++i) {
        const Record& r = records[i];
        f << "  [op |-> \"" << r.op << "\", lost |-> " << (r.lost ? "TRUE" : "FALSE") << ", asked |-> "
          << (r.asked ? "TRUE" : "FALSE") << "]" << (i + 1 < records.size() ? ",\n" : "\n");
    }
    f << ">>\n====\n";
    f.close();
    if (!f) return 1;
    std::printf("records %zu, %d questions, %d losses\n", records.size(), asks, losses);
    if (!faulty) need(asks > 0 && losses > 0, "a walk that asks nothing or loses nothing checks too little");
    return 0;
}
