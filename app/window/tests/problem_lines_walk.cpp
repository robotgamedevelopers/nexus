// A seeded walk over the real WindowShell and its lines (problem_lines.h), for models/ProblemLinesTrace.tla: tabs selected
// and gone, the person's keys, lines written by a key and by things with no press, and commands that go with none. After
// each, the lines as the shell has them.
//
//   app_window_problem_lines_walk <seed> <steps> <out> [--faulty-sticks]     a window whose keys take no line away
#include "../window_shell.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace aw = nexus::app::window;

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    std::mt19937_64 rng(std::strtoull(argv[1], nullptr, 10));
    const int steps = std::atoi(argv[2]);
    const bool sticks = argc > 4 && std::string(argv[4]) == "--faulty-sticks";
    aw::WindowShell shell;
    std::vector<std::uint64_t> open{1, 2, 3};
    const auto tabs = [&] {
        std::vector<aw::TabState> out;
        for (const auto id : open) {
            aw::TabState tab;
            tab.tab_id = id;
            tab.session_id = id + 100u;
            tab.group = aw::TabGroup::Ai;
            tab.title = "ai" + std::to_string(id);
            out.push_back(std::move(tab));
        }
        return out;
    };
    if (!shell.tab_strip().reconcile_roster_tabs(tabs()).is_ok() || !shell.tab_strip().select_tab(1).is_ok()) return 1;
    std::ofstream out(argv[3], std::ios::binary | std::ios::trunc);
    const auto record = [&](const std::string& did) {
        std::string stand, held;
        for (const auto id : open) stand += (stand.empty() ? "" : ", ") + std::to_string(id);
        for (std::uint64_t id = 1; id <= 3; ++id) held += (id > 1 ? ", \"" : "\"") + shell.problem_lines().of(id + 100u) + "\"";
        out << "    [" << did << ", open |-> {" << stand << "}, showing |-> " << shell.tab_strip().active_tab_id() << ", held |-> <<"
            << held << ">>]";
    };
    out << "---- MODULE ProblemLinesTraceData ----\nEXTENDS Integers\nTrace == <<\n";
    record("op |-> \"start\"");
    int waited = 0, behind = 0;
    for (int i = 1; i < steps; ++i) {
        const auto showing = shell.tab_strip().active_tab_id();
        const auto tab = open[rng() % open.size()];
        const std::string of_tab = ", tab |-> " + std::to_string(tab);
        const std::string text = rng() % 2u == 0u ? "refused" : "failed";
        std::string did;
        const auto roll = rng() % 40u;
        if (roll < 12) {
            if (!shell.tab_strip().select_tab(tab).is_ok()) return 1;
            waited += tab != showing && !shell.problem_lines().of(tab + 100u).empty() ? 1 : 0;
            did = "op |-> \"select\"" + of_tab;
        } else if (roll < 24) {
            const bool writes = rng() % 2u == 0u;
            if (!sticks) shell.problem_lines().person_acted(showing + 100u);
            if (writes) shell.problem_lines().say(showing + 100u, text);
            did = "op |-> \"key\", text |-> \"" + (writes ? text : std::string()) + "\"";
        } else if (roll < 32) {
            shell.problem_lines().say(tab + 100u, text);
            did = "op |-> \"write\"" + of_tab + ", text |-> \"" + text + "\"";
        } else if (roll < 39 || open.size() < 2 || tab == showing || i < steps / 2) {
            // A command that waited: the shell is told a prompt went, and nothing of the line.
            shell.press_prompt(tab + 100u, static_cast<std::uint64_t>(i));
            behind += !shell.problem_lines().of(tab + 100u).empty() ? 1 : 0;
            did = "op |-> \"behind\"" + of_tab;
        } else {
            open.erase(std::find(open.begin(), open.end(), tab));
            if (!shell.tab_strip().reconcile_roster_tabs(tabs()).is_ok()) return 1;
            shell.keep_problem_lines();
            did = "op |-> \"close\"" + of_tab;
        }
        out << ",\n";
        record(did);
    }
    out << "\n>>\n====\n";
    out.close();
    std::printf("app_window_problem_lines_walk seed=%s records %d, %d lines waited for their tab, %d stood behind a send\n", argv[1],
                steps, waited, behind);
    return out.good() && waited > 0 && behind > 0 ? 0 : 1;
}
