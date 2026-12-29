// A seeded walk over the real LinkHeard (app/sync/link_heard.h) on a real WindowSync and ServerSync, whose trace TLC
// checks against models/AppLinkHeard.tla (models/AppLinkHeardTrace.tla):
//
//   app_sync_link_heard_walk <seed> <steps> <out.tla> [--faulty-unasked]
//
// The walk is the clock (units of 1000 ms), the frames of the window, its own pauses, and the server's turns; a server
// that died takes none. A running server answers within one unit, and one pause may come before that. A pure function of
// its arguments. --faulty-unasked never sends the question, and is the same walk otherwise: the server's turn answers
// nothing, so the window still waits where the model's has its answer, and TLC refuses the trace.
#include "link_heard.h"
#include "session_cursor.h"
#include "store.h"
#include "sync.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <optional>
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
    std::uint64_t silent = 0;   // units, at most kQuietMs of them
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
    need(!heard.read(std::nullopt, window.ready(), window.arrivals(), now).ask, "nothing is asked of a link just heard");
    bool alive = true, question = false, paused = false, lost = false;
    int waited = 0, said = 0, losses = 0, asks = 0, pauses = 0;
    std::vector<Record> records;
    const auto record = [&](const char* op) {
        records.push_back({op, lost, heard.asked(), std::min<std::uint64_t>(heard.heard_ms_ago(), kQuietMs) / 1000});
    };
    const auto answered = [&] {
        question = paused = false;
        waited = 0;
    };
    for (long k = 0; k < steps; ++k) {
        const auto pick = rng() % 24;
        if (pick < 8 && !(alive && question && waited >= 1)) {
            now += 1000;
            waited = alive && question ? waited + 1 : 0;
            record("time");
        } else if (pick < 17 && pick >= 8) {
            need(window.tick().is_ok(), "window tick");
            const auto found = heard.read(std::nullopt, window.ready(), window.arrivals(), now);
            if (found.ask) {
                question = true;
                ++asks;
                if (!faulty) window.ask_heard();
            }
            losses += found.lost() && !lost;
            lost = found.lost();
            record("frame");
        } else if (pick == 17 && !(alive && question && paused)) {
            now += 3600 * 1000;
            paused = question;
            ++pauses;
            record("pause");
        } else if (pick < 21 && pick >= 18 && alive && question) {
            need(server.tick().is_ok(), "server tick");
            answered();
            record("serve");
        } else if (pick == 21 && alive && rng() % 3 == 0) {
            const std::string text = std::to_string(++said);
            need(store->transact([&](st::Transaction& tx) {
                          return tx.put("roster", "word", st::Bytes(text.begin(), text.end()));
                      }).is_ok() && server.tick().is_ok(), "the server says something");
            answered();
            record("say");
        } else if (pick == 22 && alive && rng() % 3 == 0) {
            alive = false;
            waited = 0;
            record("die");
        } else if (pick == 23 && !alive && rng() % 6 == 0) {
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
          << (r.asked ? "TRUE" : "FALSE") << ", silent |-> " << r.silent << "]" << (i + 1 < records.size() ? ",\n" : "\n");
    }
    f << ">>\n====\n";
    f.close();
    if (!f) return 1;
    std::printf("records %zu, %d questions, %d pauses, %d losses\n", records.size(), asks, pauses, losses);
    if (!faulty) need(asks > 0 && pauses > 0 && losses > 0, "a walk that asks, pauses or loses nothing checks too little");
    return 0;
}
