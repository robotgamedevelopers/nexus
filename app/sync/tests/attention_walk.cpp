// The attention walk (models/AppAttentionTrace.tla): app/sync/attention.h's AttentionDesk as the server and one
// AttentionReporter per window, over a fake link that holds each window's unapplied View actions in order (kept across
// a drop, as the window's link sends them again), driven by a seeded random walk of the person (select a tab, show or
// hide: what the window views), the AIs (a question), the link (deliver, drop, relink), the server
// (restart) and the window's AttentionNotifier stepping on the server's state (sync). Each step is written as a record
// of AppAttentionTraceData.tla with the code's state after it.
//
//   app_sync_attention_walk <seed> <steps> <out.tla>
//                   [--faulty-local | --faulty-nomend | --faulty-postviewed | --faulty-keepseen]
//
// The faults break the code as its witnesses break the model, and TLC must reject their traces: local, a window that
// does not report what it views; nomend, a window that never asks its reporter on a new link; postviewed, the record of
// a viewed session's event written as marked; keepseen, a window that never tells its notifier of a new server run.

#include <cstdint>
#include <cstdio>
#include <deque>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "attention.h"

namespace {

using namespace nexus::app::sync;

constexpr int kWindows = 2;
constexpr int kSessions = 3;

struct Window {
    AttentionReporter reporter;
    AttentionNotifier notifier;
    std::uint64_t run = 0;          // the run the window last stepped its notifier in (the walk's own count)
    std::deque<std::pair<SessionId, std::uint64_t>> inbox;  // unapplied Views and their action numbers
    std::uint64_t next = 1;         // the next action number
    std::uint64_t applied = 0;      // the server's counter for this window (durable: kept across a restart)
    SessionId want = 0;
    bool linked = true;
};

std::string clientOf(int w) { return "w" + std::to_string(w); }

const char* levelName(AttentionLevel l) {
    return l == AttentionLevel::None ? "none" : "needs";
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: app_sync_attention_walk <seed> <steps> <out.tla> [--faulty-...]\n");
        return 2;
    }
    const unsigned seed = static_cast<unsigned>(std::stoul(argv[1]));
    const int steps = std::stoi(argv[2]);
    const std::string fault = argc > 4 ? std::string(argv[4]) : std::string();
    std::mt19937 rng(seed);
    const auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };

    AttentionDesk desk;
    std::uint64_t run = 1;                      // the server's run: a restart starts the next
    std::vector<Window> all(kWindows + 1);      // 1-based, as the model's windows
    const auto window = [&](int w) -> Window& { return all[static_cast<std::size_t>(w)]; };
    std::vector<std::string> records;
    bool viewedMarked = false;                  // --faulty-postviewed: a viewed session's event recorded as marked

    const auto ask = [&](int w) {
        Window& win = window(w);
        const auto send = win.reporter.step(win.want, desk.viewing(clientOf(w)), win.applied + 1, win.linked);
        if (send) {
            win.inbox.push_back({*send, win.next});
            win.reporter.sent(*send, win.next);
            ++win.next;
        }
    };
    const auto record = [&](const std::string& event) {
        std::ostringstream o;
        o << "[" << event << ", mark |-> <<";
        for (int s = 1; s <= kSessions; ++s) {
            const char* level = levelName(desk.mark(static_cast<SessionId>(s)).level);
            if (viewedMarked && s == 1) level = "needs";
            o << (s > 1 ? ", " : "") << '"' << level << '"';
        }
        o << ">>, viewer |-> <<";
        for (int w = 1; w <= kWindows; ++w) o << (w > 1 ? ", " : "") << desk.viewing(clientOf(w));
        o << ">>, want |-> <<";
        for (int w = 1; w <= kWindows; ++w) o << (w > 1 ? ", " : "") << window(w).want;
        o << ">>, asked |-> <<";
        for (int w = 1; w <= kWindows; ++w) o << (w > 1 ? ", " : "") << window(w).reporter.lastSent().value_or(0);
        o << ">>, inbox |-> <<";
        for (int w = 1; w <= kWindows; ++w) {
            o << (w > 1 ? ", " : "") << "<<";
            bool first = true;
            for (const auto& [s, num] : window(w).inbox) {
                o << (first ? "" : ", ") << s;
                first = false;
            }
            o << ">>";
        }
        o << ">>, linked |-> <<";
        for (int w = 1; w <= kWindows; ++w) o << (w > 1 ? ", " : "") << (window(w).linked ? "TRUE" : "FALSE");
        o << ">>, mseq |-> <<";
        for (int s = 1; s <= kSessions; ++s) o << (s > 1 ? ", " : "") << desk.mark(static_cast<SessionId>(s)).seq;
        // keepseen's notifier never takes a run: the walk's count stands for it, so that only seen tells.
        o << ">>, wrun |-> <<";
        for (int w = 1; w <= kWindows; ++w)
            o << (w > 1 ? ", " : "") << (fault == "--faulty-keepseen" ? window(w).run : window(w).notifier.run());
        o << ">>, seen |-> <<";
        for (int w = 1; w <= kWindows; ++w) {
            o << (w > 1 ? ", " : "") << "<<";
            for (int s = 1; s <= kSessions; ++s)
                o << (s > 1 ? ", " : "") << window(w).notifier.seen(static_cast<SessionId>(s));
            o << ">>";
        }
        o << ">>]";
        records.push_back(o.str());
    };

    record("op |-> \"init\"");
    // One record a step that did something, `steps` of them after the start.
    while (records.size() <= static_cast<std::size_t>(steps)) {
        const int w = 1 + pick(kWindows);
        Window& win = window(w);
        switch (pick(13)) {
            case 0: case 1: case 2: {     // the person selects a tab, or shows or hides the window
                SessionId v = static_cast<SessionId>(pick(kSessions + 1));
                if (v == win.want) v = (v + 1) % (kSessions + 1);
                win.want = v;
                if (fault != "--faulty-local") ask(w);
                record("op |-> \"select\", w |-> " + std::to_string(w) + ", v |-> " + std::to_string(v));
                break;
            }
            case 3: case 4: case 5: {     // the server applies the window's oldest View
                if (!win.linked || win.inbox.empty()) break;
                const auto [v, num] = win.inbox.front();
                win.inbox.pop_front();
                desk.view(clientOf(w), v);
                win.applied = num;
                record("op |-> \"deliver\", w |-> " + std::to_string(w));
                break;
            }
            case 6: case 7: {             // an AI asks the person something, or a long turn ends, or it errors
                const SessionId s = static_cast<SessionId>(1 + pick(kSessions));
                if (fault == "--faulty-postviewed" && s == 1 && desk.viewed(1) &&
                        desk.mark(1).level == AttentionLevel::None) viewedMarked = true;
                desk.event(s, AttentionReason::Question, "?");
                record("op |-> \"event\", s |-> " + std::to_string(s));
                break;
            }
            case 8: {                     // the window's link ends
                if (!win.linked) break;
                win.linked = false;
                desk.gone(clientOf(w));
                ask(w);                   // the reporter sees the link lost
                record("op |-> \"drop\", w |-> " + std::to_string(w));
                break;
            }
            case 9: {                     // a new link
                if (win.linked) break;
                win.linked = true;
                if (fault != "--faulty-nomend") ask(w);
                record("op |-> \"relink\", w |-> " + std::to_string(w));
                break;
            }
            case 10: {                    // the server restarts: no marks, no viewers, every link ended
                if (pick(4) != 0) break;
                desk = AttentionDesk{};
                ++run;
                for (int x = 1; x <= kWindows; ++x) {
                    window(x).linked = false;
                    ask(x);
                }
                record("op |-> \"restart\"");
                break;
            }
            case 11: {                    // the window steps its notifier on the server's state
                if (!win.linked) break;
                std::vector<NotifySession> state;
                for (int s = 1; s <= kSessions; ++s) {
                    const AttentionMark m = desk.mark(static_cast<SessionId>(s));
                    if (m.level != AttentionLevel::None) state.push_back({static_cast<SessionId>(s), "ai", m});
                }
                if (fault != "--faulty-keepseen") win.notifier.serverRun(run);
                win.run = run;
                win.notifier.step(state, win.want, 0, NotifyRules{});
                record("op |-> \"sync\", w |-> " + std::to_string(w));
                break;
            }
            default: {                    // a frame: the window asks its reporter with nothing changed
                if (fault == "--faulty-local") break;
                ask(w);
                record("op |-> \"frame\", w |-> " + std::to_string(w));
                break;
            }
        }
    }

    std::ofstream out(argv[3]);
    out << "---- MODULE AppAttentionTraceData ----\nEXTENDS Sequences\nTrace == <<\n";
    for (std::size_t i = 0; i < records.size(); ++i) out << (i ? ",\n" : "") << records[i];
    out << "\n>>\n====\n";
    std::printf("records %zu\n", records.size());
    return out ? 0 : 2;
}
