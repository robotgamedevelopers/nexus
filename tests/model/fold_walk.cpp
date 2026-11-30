// Bus message folds across windows (src/sync/folds.h) driven through a seeded walk: two windows' FoldView and the
// server's FoldTable, with the link between them a fake that carries each window's SetFold actions in order and the
// server's folds back, each step recorded for FoldsTrace.tla, which checks it against Folds.tla. No time, no sockets.
//
//   fold_walk <seed> <steps> <out.tla> [--faulty-drop-early]

#include "sync/folds.h"

#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <random>
#include <string>
#include <utility>

namespace {

using namespace nexus::sync;

constexpr int kEntries = 3;
constexpr std::size_t kCap = 2;
constexpr bool kDefault = true;

struct Window {
    FoldView view;
    std::deque<std::pair<int, bool>> sent;   // every action sent, in order; the server applies from `applied`
    std::size_t applied = 0;
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: fold_walk <seed> <steps> <out.tla> [--faulty-drop-early]\n");
        return 2;
    }
    std::mt19937 rng(static_cast<unsigned>(std::stoul(argv[1])));
    const int steps = std::stoi(argv[2]);
    std::ofstream out(argv[3]);
    Window windows[2];
    for (int i = 4; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--faulty-drop-early")) windows[0].view.dropEarly = windows[1].view.dropEarly = true;
        else return 2;
    }
    FoldTable table(kCap);
    const auto over = [&](int e) {
        for (const auto& f : table.folds())
            if (f.index == static_cast<std::uint64_t>(e)) return f.collapsed ? "\"c\"" : "\"e\"";
        return "\"none\"";
    };
    out << "---- MODULE FoldsTraceData ----\nEntryCount == " << kEntries << "\nTraceFolds == " << kCap
        << "\nTraceChoices == " << steps << "\nTrace == <<\n";
    bool first = true;
    const auto record = [&](const char* op, int w, int e) {
        out << (first ? "" : ",\n") << "[op |-> \"" << op << "\", w |-> \"w" << (w + 1) << "\", e |-> " << e
            << ", shown |-> [";
        for (int v = 0; v < 2; ++v) {
            out << (v ? ", " : "") << "w" << (v + 1) << " |-> <<";
            for (int x = 1; x <= kEntries; ++x)
                out << (x > 1 ? ", " : "") << (windows[v].view.collapsed(static_cast<std::uint64_t>(x), kDefault) ? "TRUE" : "FALSE");
            out << ">>";
        }
        out << "], over |-> <<";
        for (int x = 1; x <= kEntries; ++x) out << (x > 1 ? ", " : "") << over(x);
        out << ">>]";
        first = false;
    };
    record("init", 0, 1);
    for (int step = 0; step < steps; ++step) {
        const int w = std::uniform_int_distribution<int>(0, 1)(rng);
        auto& win = windows[w];
        const int pick = std::uniform_int_distribution<int>(0, 9)(rng);
        if (pick < 3) {
            const int e = std::uniform_int_distribution<int>(1, kEntries)(rng);
            const auto key = static_cast<std::uint64_t>(e);
            const bool c = !win.view.collapsed(key, kDefault);
            win.sent.emplace_back(e, c);
            win.view.choose(key, c, win.sent.size());
            record("choose", w, e);
        } else if (pick < 6) {
            if (win.applied >= win.sent.size()) continue;
            const auto [e, c] = win.sent[win.applied++];
            table.set(static_cast<std::uint64_t>(e), c);
            record("apply", w, e);
        } else {
            win.view.server(table.folds(), win.applied + 1);
            record("deliver", w, 1);
        }
    }
    out << "\n>>\n====\n";
    return out ? 0 : 1;
}
