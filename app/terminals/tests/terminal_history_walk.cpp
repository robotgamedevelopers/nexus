// Drives the real code of the lines that left a terminal's screen with a seeded random walk, and writes
// AppTerminalHistoryTraceData.tla for models/AppTerminalHistoryTrace.tla: KeptLines over a scripted emulator that keeps
// three lines, the link's own diff and its decoding, and paint_terminal, whose bytes a small emulator of the walk's reads.
// A line's text is its revision.
//
//   app_terminal_history_walk SEED STEPS OUT.tla [--faulty-paint]
//
// --faulty-paint paints every state as if the emulator kept no most, so a cleared history is not seen: refused.
#include "terminal_history.h"
#include "terminal_link.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::terminals;
namespace sync_ns = nexus::app::sync;

constexpr std::size_t kCap = 3;
constexpr int kMaxTake = 3;
constexpr std::uint32_t kRows = 2;

class Script final : public TerminalScreen {
public:
    void write(const char*, std::size_t) override {}
    void resize(std::uint32_t, std::uint32_t) override {}
    void take_answer(std::string&) override {}
    std::uint64_t revision() const override { return static_cast<std::uint64_t>(next); }
    Extent extent() const override { return {10, kRows}; }
    Cursor cursor() const override { return {}; }
    std::string title() const override { return {}; }
    std::uint64_t row_revision(std::uint32_t) const override { return 1; }
    std::string row(std::uint32_t) const override { return "row"; }
    bool alternate() const override { return alt; }
    History history() const override { return {first, static_cast<std::uint32_t>(lines.size())}; }
    std::uint64_t history_revision(std::uint32_t i) const override { return static_cast<std::uint64_t>(lines[i]); }
    std::string history_row(std::uint32_t i) const override { return std::to_string(lines[i]); }

    std::uint64_t first = 0;
    std::vector<int> lines;
    int next = 1;
    bool alt = false;
};

// What a window's emulator makes of a paint: its scrollback alone, which takes no line behind the alternate screen.
struct Emulator {
    std::vector<std::string> lines;
    bool alternate = false;
    void take(const std::string& bytes) {
        static const std::string top = "\x1b[H\x1b[2K", off = "\x1b[0m\x1b[2;1H\n", clear = "\x1b[3J";
        static const std::string enter = "\x1b[?1049h", leave = "\x1b[?1049l";
        for (std::size_t i = 0; i < bytes.size();) {
            if (bytes.compare(i, clear.size(), clear) == 0) {
                lines.clear();
                i += clear.size();
            } else if (bytes.compare(i, enter.size(), enter) == 0 || bytes.compare(i, leave.size(), leave) == 0) {
                alternate = bytes[i + enter.size() - 1] == 'h';
                i += enter.size();
            } else if (bytes.compare(i, top.size(), top) == 0) {
                const std::size_t end = bytes.find(off, i);
                if (end == std::string::npos) return;
                if (!alternate) lines.push_back(bytes.substr(i + top.size(), end - i - top.size()));
                if (lines.size() > kCap) lines.erase(lines.begin());
                i = end + off.size();
            } else {
                ++i;
            }
        }
    }
};

struct Screens {
    TerminalRef view;
    bool changed = false;
};

class Host final : public TerminalHost {
public:
    explicit Host(Screens& s) : s_(s) {}
    void post(TerminalEffect e) override {
        if (e.kind != TerminalEffect::Kind::Spawn) return;
        auto v = std::make_shared<TerminalView>();
        v->id = e.id;
        v->opener = e.opener;
        v->columns = 10;
        v->rows = kRows;
        v->lines.assign(kRows, std::make_shared<const std::string>("row"));
        s_.view = v;
        s_.changed = true;
    }
    bool pull(TerminalReport& out) override {
        if (!s_.changed) return false;
        s_.changed = false;
        out.views.push_back(s_.view);
        return true;
    }

private:
    Screens& s_;
};

std::string of(std::uint64_t first, const std::vector<std::string>& lines) {
    std::string out = "[first |-> " + std::to_string(first) + ", lines |-> <<";
    for (std::size_t i = 0; i < lines.size(); ++i) out += (i ? ", " : "") + lines[i];
    return out + ">>]";
}

std::string of(const TerminalView& v) {
    std::vector<std::string> lines;
    for (std::size_t i = 0; i < v.history_size(); ++i) lines.push_back(*(*v.history)[i]);
    return of(v.history_first, lines);
}

}  // namespace

int main(int argc, char** argv) {
    const bool faulty = argc == 5 && std::strcmp(argv[4], "--faulty-paint") == 0;
    if (argc < 4 || argc > 5 || (argc == 5 && !faulty)) {
        std::fprintf(stderr, "usage: app_terminal_history_walk SEED STEPS OUT.tla [--faulty-paint]\n");
        return 2;
    }
    std::mt19937 rng(static_cast<unsigned>(std::strtoul(argv[1], nullptr, 10)));
    const auto below = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
    const auto steps = static_cast<std::size_t>(std::strtoul(argv[2], nullptr, 10));

    Script server;
    KeptLines kept;
    Emulator emulator;
    Screens screens;
    sync_ns::MemoryChannelPair pair;
    TerminalCentre centre(1, [&] { return std::make_unique<Host>(screens); }, [] { return std::uint64_t{0}; });
    TerminalServerLink link(centre, pair.server_side(), true);
    TerminalWindowLink window(pair.window_side(), "w");
    const auto settle = [&] {
        for (int i = 0; i < 6; ++i) {
            window.tick();
            link.tick();
        }
        window.tick();
    };
    window.create("o", "", 10, kRows);
    settle();
    if (window.terminals().size() != 1) return 1;
    TerminalRef painted = window.terminals()[0];

    std::vector<std::string> trace;
    const auto record = [&](const char* op, int n) {
        std::vector<std::string> lines;
        for (const int line : server.lines) lines.push_back(std::to_string(line));
        std::vector<std::string> mine;
        for (const LineRef& line : *kept.lines()) mine.push_back(*line);
        const std::string emu = of(0, emulator.lines);
        const auto at = emu.find("<<");
        trace.push_back(std::string("[op |-> \"") + op + "\", n |-> " + std::to_string(n) + ", srv |-> " +
                        of(server.first, lines) + ", kept |-> " + of(kept.first(), mine) + ", win |-> " +
                        of(*window.terminals()[0]) + ", emu |-> " + emu.substr(at, emu.size() - at - 1) + "]");
    };
    record("init", 0);
    while (trace.size() < steps) {
        const int n = below(kMaxTake) + 1;
        switch (below(10)) {
            case 0: case 1: case 2:
                if (server.alt) break;
                for (int i = 0; i < n; ++i) server.lines.push_back(server.next++);
                while (server.lines.size() > kCap) {
                    server.lines.erase(server.lines.begin());
                    ++server.first;
                }
                record("scroll", n);
                break;
            case 3:
                if (static_cast<std::size_t>(n) > server.lines.size()) break;
                server.lines.resize(server.lines.size() - static_cast<std::size_t>(n));
                record("take", n);
                break;
            case 4: {
                const int anew = n - 1;
                if (server.lines.empty() && anew == 0) break;
                server.first += server.lines.size();
                server.lines.clear();
                for (int i = 0; i < anew; ++i) server.lines.push_back(server.next++);
                record("clear", anew);
                break;
            }
            case 5:
                server.alt = !server.alt;
                record("switch", 0);
                break;
            case 6: case 7: {
                const std::uint64_t first = kept.first();
                const HistoryRef had = kept.lines();
                kept.follow(server);
                if (kept.first() != first || kept.lines() != had) record("follow", 0);
                break;
            }
            case 8: {
                auto v = std::make_shared<TerminalView>(*screens.view);
                v->history_first = kept.first();
                v->history = kept.lines();
                const std::string before = of(*window.terminals()[0]);
                screens.view = v;
                screens.changed = true;
                settle();
                if (window.terminals().size() != 1 || *window.terminals()[0] != *v) return 1;
                if (of(*window.terminals()[0]) != before) record("send", 0);
                break;
            }
            default: {
                // The screen is the server's at once: which one shows is not what this model is about.
                auto now = std::make_shared<TerminalView>(*window.terminals()[0]);
                now->alternate = server.alt;
                if (of(*now) == of(*painted) && now->alternate == painted->alternate) break;
                emulator.take(paint_terminal(painted.get(), *now, 10, kRows, faulty ? 0 : kCap));
                painted = now;
                record("paint", 0);
            }
        }
    }
    std::ofstream out(argv[3]);
    out << "--------------------- MODULE AppTerminalHistoryTraceData ---------------------\n"
        << "\\* Written by app_terminal_history_walk; do not edit.\nEXTENDS Integers, Sequences\n\nTraceCap == " << kCap
        << "\nTraceMaxLine == " << server.next << "\nTraceMaxTake == " << kMaxTake << "\n\nTrace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) out << "  " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    out << ">>\n=============================================================================\n";
    if (!out) return 1;
    std::printf("app_terminal_history_walk: records %zu\n", trace.size());
    return 0;
}
