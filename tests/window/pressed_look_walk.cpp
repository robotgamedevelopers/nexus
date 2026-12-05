// Trace walk: drives what the window shows for a press (src/frame_host.cpp: submit for a prompt and for `/goal <text>`,
// the stop, pollLink with settlePressed, FrameHost::cursorShown through View::cursor, View::goal) with a seeded random
// walk, and writes the trace as PressedLookTraceData.tla for models/PressedLookTrace.tla, under which TLC checks it is a
// behaviour of models/PressedLook.tla.
//
//   pressed_look_walk <seed> <steps> <out.tla> [--faulty-stop-grey]
//
// The walk plays the person (a prompt sent, a goal set, a stop), the server (the window's actions applied one at a time
// in order: a prompt or a goal taken, the AI at work, a text goal held at once, or refused with an answer; a stop that
// leaves the turn stopping or ends it; the AI's turn ending or new work starting; a native goal's harness reporting it
// held, cleared, or not taken) and the link (FakeLink: the server's state handed over whole when the walk chooses, with
// pollLink). After each step it records the server's state, the state the window last heard, the window's sent bubbles,
// the look of its cursor and its goal. --faulty-stop-grey records the look the first version of PR 721 showed (a stop
// pressed shows the idle cell while the server still has the AI at work, until the server applied it and it stopped):
// TLC rejects it. Command-N (View::newSession), pressed with nothing else outstanding, is an action too: the walk's
// server answers its create in order, making a new session of the AI (which the tab then shows, its turn as the walk
// chooses) or refusing it; until the window hears that answer the record says the tab is pending (Mirror::pending)
// and its look must be the AI at work. No clock, no socket, no process.

#include "test_link_port.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace nexus;

constexpr sync::SessionId kSession = 41;
const std::vector<std::string> kGoals = {"g1", "g2"};

struct Walk {
    std::mt19937_64 rng;
    bool faultyStopGrey = false;
    std::ostringstream rows;
    std::size_t records = 0;
    Model model{{}};
    View view;
    test::FakeLink link;
    FrameHost host;
    // The server.
    bool turn = false;
    std::string goal = "none";
    std::uint64_t applied = 0, answers = 0;
    std::vector<sync::EntryRef> entries;
    struct Act { std::string kind, text; };
    std::vector<Act> acts;              // each action the person pressed, in order: its kind, and a goal's text
    // What the window last heard.
    bool hTurn = false;
    std::string hGoal = "none";
    std::uint64_t hApplied = 0, hAnswers = 0;
    std::uint64_t base = 0;             // the Ensure actions the first state made the window send: applied, not the model's
    std::set<std::uint64_t> stops;      // --faulty-stop-grey: the stops the old window would show as idle
    // The AI's sessions: the one the walk's server plays (the tab's), and those Command-N left behind, idle.
    sync::SessionId current = kSession;
    // The goal pressed and not yet settled, as the spec's pgoal (its action, the answers heard at the press): Command-N
    // waits for it (a guard only; the window's own is FrameHost::pressedGoals_).
    std::uint64_t pressedGoal = 0, pressedAnswers = 0;
    std::vector<sync::SessionId> left;

    explicit Walk(std::uint64_t seed, bool faulty) : rng(seed), faultyStopGrey(faulty) {
        view.model = &model;
        host.model = &model;
        host.view = &view;
        host.strip = sync::AIStrip({}, "chat", {});
        host.connect(&link, "studio");
        publish(0);
        if (model.tab_count() == 0 || model.tab(model.active()).name != "chat")
            throw std::runtime_error("the conversation's tab is not the one shown");
        for (const auto& a : link.sent)
            if (a.kind != sync::ActionKind::Ensure)
                throw std::runtime_error("the first state made the window send an action other than Ensure");
        base = link.sent.size();
        publish(0);
        if (link.sent.size() != base) throw std::runtime_error("the first state, applied, made the window send again");
        record("init", "");
    }

    std::uint64_t pick(std::uint64_t n) { return std::uniform_int_distribution<std::uint64_t>(0, n - 1)(rng); }
    std::size_t tab() const { return model.tab(model.active()).id; }

    void entry(EntryKind kind, const std::string& text, bool answer) {
        entries.push_back(std::make_shared<const sync::SessionEntry>(sync::SessionEntry{kind, text, true, 0, 0, answer}));
    }

    // The server's state as the window hears it.
    void publish(std::uint64_t applies) {
        std::vector<sync::SessionRef> views;
        for (const auto id : left) {
            auto old = std::make_shared<sync::SessionView>();
            old->id = id;
            old->info = {"chat", "claude", "a", "", ""};
            views.push_back(old);
        }
        auto chat = std::make_shared<sync::SessionView>();
        chat->id = current;
        chat->info = {"chat", "claude", "a", "", ""};
        chat->info.goal = goal == "none" ? "" : goal;
        chat->activity = turn ? sync::Activity::Busy : sync::Activity::Idle;
        chat->entries = entries;
        link.state.phase = sync::LinkPhase::Connected;
        link.state.cut.clear();
        views.push_back(chat);
        link.state.sessions = sync::Sessions(views);
        link.state.sessions.setAIs({{"chat", {}}});
        link.state.sessions.setNextAction(base + applies + 1);
        link.changed = true;
        host.pollLink();
        hTurn = turn;
        hGoal = goal;
        hApplied = applies;
        hAnswers = answers;
        if (pressedGoal != 0 && pressedGoal <= applies &&
                (goal == acts[pressedGoal - 1].text || !turn || answers > pressedAnswers))
            pressedGoal = 0;
    }

    void press(const std::string& kind, const std::string& text) {
        const auto before = link.sent.size();
        if (kind == "stop") {
            view.stop();
        } else if (kind == "new") {
            view.newSession();
        } else {
            model.set_draft(model.active(), kind == "goal" ? "/goal " + text : "a prompt");
            view.submit(model.active(), false);
        }
        if (link.sent.size() != before + 1) throw std::runtime_error("a press sent other than one action");
        const auto& a = link.sent.back();
        const auto want = kind == "stop" ? sync::ActionKind::Stop
            : kind == "new" ? sync::ActionKind::Create : sync::ActionKind::Send;
        if (a.kind != want) throw std::runtime_error("a press sent an action of another kind");
        acts.push_back({kind, text});
        if (kind == "goal") {
            pressedGoal = acts.size();
            pressedAnswers = hAnswers;
        }
        if (kind == "stop" && faultyStopGrey) stops.insert(acts.size());
    }

    void step() {
        const bool room = acts.size() < 12;
        const bool page = host.mirror.pending(tab());     // nothing is pressed on a new session's page here
        switch (pick(12)) {
            case 0:
                if (room && !page) { press("send", ""); return record("send", ""); }
                break;
            case 1:
                if (room && !page) {
                    const auto& g = kGoals[pick(2)];
                    press("goal", g);
                    return record("goal", g);
                }
                break;
            case 2:
                if (room && !page) { press("stop", ""); return record("stop", ""); }
                break;
            case 9:
            case 10:
            case 11:
                // Command-N with nothing outstanding: everything sent applied and heard, no bubble, no pressed goal.
                if (room && !page && applied == acts.size() && hApplied == applied && pressedGoal == 0 &&
                        std::none_of(view.outgoing.begin(), view.outgoing.end(),
                                     [&](const auto& b) { return b.tab == tab(); })) {
                    press("new", "");
                    return record("new", "");
                }
                break;
            case 3:
                if (applied < acts.size()) {
                    const auto act = acts[applied++];
                    const auto& kind = act.kind;
                    const auto choice = pick(3);
                    if (kind == "stop") {
                        if (choice == 0) turn = false;
                    } else if (kind == "new") {
                        if (choice != 0) {      // made: the tab's session is the new one, the old one left idle
                            left.push_back(current);
                            current = current + 1;
                            turn = pick(2) == 0;
                            goal = "none";
                            entries.clear();
                        }
                    } else if (choice == 2) {
                        ++answers;
                        entry(EntryKind::Notice, "refused", true);
                    } else {
                        turn = true;
                        entry(EntryKind::Person, kind == "goal" ? "/goal" : "a prompt", false);
                        // A text goal is held at once; a native one waits for its harness.
                        if (kind == "goal" && choice == 0) goal = act.text;
                    }
                    return record("apply", "");
                }
                break;
            case 4:
                if (turn) { turn = false; return record("ends", ""); }
                break;
            case 5:
                if (!turn) { turn = true; entry(EntryKind::Bus, "work", false); return record("work", ""); }
                break;
            case 6: {
                const auto choice = pick(4);
                if (choice < 2) goal = kGoals[choice];
                else if (choice == 2) goal = "none";
                else { ++answers; entry(EntryKind::Notice, "not taken", true); }
                return record("report", "");
            }
            default:
                publish(applied);
                if (faultyStopGrey)
                    for (auto it = stops.begin(); it != stops.end();)
                        it = *it <= applied && !turn ? stops.erase(it) : std::next(it);
                return record("hear", "");
        }
        publish(applied);
        record("hear", "");
    }

    std::string look() const {
        const auto c = view.cursor(tab());
        if (faultyStopGrey && !stops.empty() && (c == CursorState::Busy || c == CursorState::Working)) return "grey";
        if (c == CursorState::Idle) return "grey";
        if (c == CursorState::Busy || c == CursorState::Working) return "pulse";
        throw std::runtime_error("the cursor is neither idle nor at work");
    }

    void record(const std::string& op, const std::string& x) {
        std::ostringstream r;
        r << "[op |-> \"" << op << "\", x |-> \"" << x << "\", sTurn |-> " << (turn ? "TRUE" : "FALSE")
          << ", sGoal |-> \"" << goal << "\", applied |-> " << applied << ", answers |-> " << answers
          << ", n |-> " << acts.size() << ", hTurn |-> " << (hTurn ? "TRUE" : "FALSE") << ", hGoal |-> \"" << hGoal
          << "\", hApplied |-> " << hApplied << ", hAnswers |-> " << hAnswers
          << ", pending |-> " << (host.mirror.pending(tab()) ? "TRUE" : "FALSE") << ", outgoing |-> {";
        bool first = true;
        for (const auto& b : view.outgoing) {
            if (b.tab != tab()) continue;
            r << (first ? "" : ", ") << (b.action - base);
            first = false;
        }
        const auto shown = view.goal(tab());
        r << "}, look |-> \"" << look() << "\", overlay |-> \"" << (shown.empty() ? "none" : shown) << "\"]";
        rows << (records++ ? ",\n" : "") << r.str();
    }
};

}  // namespace

int main(int argc, char** argv) {
    if (argc != 4 && !(argc == 5 && std::strcmp(argv[4], "--faulty-stop-grey") == 0)) {
        std::fprintf(stderr, "usage: pressed_look_walk <seed> <steps> <out.tla> [--faulty-stop-grey]\n");
        return 2;
    }
    try {
        Walk walk(std::strtoull(argv[1], nullptr, 10), argc == 5);
        const auto steps = std::strtoull(argv[2], nullptr, 10);
        for (std::uint64_t i = 0; i < steps; ++i) walk.step();
        std::ofstream out(argv[3]);
        out << "---- MODULE PressedLookTraceData ----\nEXTENDS Integers\n"
            << "TraceMaxAct == " << std::max<std::size_t>(walk.acts.size(), 1) << "\n"
            << "TraceMaxAns == " << std::max<std::uint64_t>(walk.answers, 1) << "\n"
            << "Trace == <<\n" << walk.rows.str() << "\n>>\n====\n";
        std::printf("pressed_look_walk: %zu records, %zu actions, %llu answers\n", walk.records, walk.acts.size(),
                    static_cast<unsigned long long>(walk.answers));
        return out ? 0 : 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "pressed_look_walk: %s\n", e.what());
        return 1;
    }
}
