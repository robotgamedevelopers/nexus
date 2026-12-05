// The prompt's history (src/prompt_history.h: PromptHistory over promptHistoryOf) driven through a seeded walk: an AI
// tab's prompt that the person types into, edits, deletes, moves the caret in, sends, escapes and switches between two
// sessions, each session's transcript holding what was sent in it, with Up and Down between, as view.cpp
// routePromptHistory feeds them (the Place of the prompt before each key; every other act observed as the next key
// would). Each step is recorded for PromptHistoryTrace.tla, which checks it against PromptHistory.tla. No time, no
// sockets, no files but the trace.
//
//   prompt_history_walk <seed> <steps> <out.tla> [--faulty-overwrite]
//
// --faulty-overwrite is a host that tells the history the prompt is empty when it holds a draft, so Up recalls over it.

#include "prompt_history.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace nexus;

constexpr std::size_t kMaxHist = 4;
// The model's texts and the code's: "m" is the entry of two lines.
const std::array<std::pair<const char*, const char*>, 3> kTexts{{{"a", "alpha"}, {"b", "beta"}, {"m", "multi\nline"}}};

std::string modelName(const std::string& text) {
    if (text.empty()) return "";
    for (const auto& [name, code] : kTexts)
        if (text == code) return name;
    return "?";
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: prompt_history_walk <seed> <steps> <out.tla> [--faulty-overwrite]\n");
        return 2;
    }
    std::mt19937 rng(static_cast<unsigned>(std::stoul(argv[1])));
    const int steps = std::stoi(argv[2]);
    std::ofstream out(argv[3]);
    bool faultyOverwrite = false;
    for (int i = 4; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--faulty-overwrite")) faultyOverwrite = true;
        else return 2;
    }
    PromptHistory history;
    PromptCommands commands;
    std::array<std::vector<Entry>, 3> transcripts;  // by session, 1 and 2
    Tab tab{};
    tab.id = 7;
    std::uint64_t session = 1 + (rng() & 1);
    std::string draft;
    bool caretAtEnd = true;
    const auto place = [&] { return PromptHistory::Place{tab.id, session, draft, caretAtEnd}; };
    out << "---- MODULE PromptHistoryTraceData ----\nTraceMaxHist == " << kMaxHist << "\nTrace == <<\n";
    bool first = true;
    const auto record = [&](const char* op, const std::string& text, std::uint64_t to) {
        tab.transcript = transcripts[session];
        const auto list = commands.entries(tab, session);
        out << (first ? "" : ",\n") << "[op |-> \"" << op << "\", text |-> \"" << modelName(text) << "\", session |-> "
            << to << ", draft |-> \"" << modelName(draft) << "\", hist |-> <<";
        for (std::size_t k = 0; k < list.size(); ++k) out << (k ? ", " : "") << '"' << modelName(list[k]) << '"';
        out << ">>, browsing |-> " << (history.browsing() ? "TRUE" : "FALSE") << ", idx |-> "
            << (history.browsing() ? history.index() + 1 : 0) << "]";
        first = false;
    };
    record("init", "", session);
    for (int step = 0; step < steps; ++step) {
        tab.transcript = transcripts[session];
        const int pick = std::uniform_int_distribution<int>(0, 99)(rng);
        if (pick < 50) {
            const bool older = pick < 30;
            auto at = place();
            if (faultyOverwrite && !history.browsing()) at.draft = {};
            const auto s = history.key(older ? PromptHistory::Key::Older : PromptHistory::Key::Newer, at,
                                       commands.entries(tab, session));
            if (s.changed) {
                draft = s.draft;
                caretAtEnd = true;
            }
            record(older ? "older" : "newer", "", session);
        } else if (pick < 60) {
            // An edit to any other text; "" is deleting to empty.
            std::string to;
            do {
                const auto k = std::uniform_int_distribution<int>(0, 3)(rng);
                to = k == 3 ? std::string() : std::string(kTexts[std::size_t(k)].second);
            } while (to == draft);
            draft = to;
            caretAtEnd = true;
            history.observe(place());
            record("type", draft, session);
        } else if (pick < 68) {
            caretAtEnd = false;
            history.observe(place());
            record("move", "", session);
        } else if (pick < 75) {
            caretAtEnd = true;
            history.observe(place());
            record("end", "", session);
        } else if (pick < 88) {
            const auto list = commands.entries(tab, session);
            if (draft.empty() || (list.size() >= kMaxHist && list.front() != draft)) continue;
            // A submitted command and a Person entry are both the model's Send. Exercise both histories.
            if (draft == kTexts[1].second)
                commands.add(tab.id, session, PromptCommands::position(tab, 0), draft);
            else
                transcripts[session].push_back(Entry{EntryKind::Person, draft});
            draft.clear();
            caretAtEnd = true;
            history.observe(place());
            record("send", "", session);
        } else if (pick < 93) {
            history.end();      // Escape (routePromptHistory: the dismiss key)
            record("escape", "", session);
        } else {
            session = session == 1 ? 2 : 1;
            history.observe(place());
            record("switch", "", session);
        }
    }
    out << "\n>>\n====\n";
    return out ? 0 : 1;
}
