// The made-up states the window's reference pictures are drawn from, as v1.0.80 keeps one in a file (its
// src/sync/sessions.h stateFile), written by v1.0.80's own code: record.sh compiles this in v1.0.80's tree, never v2's.
//
//   window_reference_states <directory>      writes <name>.state for each, and <name>.json: the same facts as v2's
//                                            window state has them (app/engine/window_state.h)
//
// Every name, word and address here is made up.
#include "sync/sessions.h"

#include <cstdio>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace nexus;
using namespace nexus::sync;

namespace {

EntryRef entry(EntryKind kind, std::string text) {
    auto e = std::make_shared<SessionEntry>();
    e->kind = kind;
    e->text = std::move(text);
    return e;
}

SessionRef session(SessionId id, const std::string& ai, const std::string& name, std::vector<EntryRef> entries,
                   Activity activity = Activity::Idle, std::uint32_t agents = 0) {
    auto s = std::make_shared<SessionView>();
    s->id = id;
    s->info.aiName = ai;
    s->info.harness = "claude";
    s->info.name = name;
    s->entries = std::move(entries);
    s->activity = activity;
    s->activeAgents = agents;
    return s;
}

const char* const kReply = "Yes. The build is green: every check passed, and the page is up.";

std::vector<EntryRef> talk() {
    return {entry(EntryKind::Person, "Is the build green?"), entry(EntryKind::AI, kReply)};
}

// `frames`: how many v1.0.80 draws before it takes the picture (src/main.cpp screenshot), 60 a second from 1000 s on.
void write(const std::string& dir, const std::string& name, std::vector<SessionRef> sessions,
           const std::vector<std::string>& ais, int frames = 4, std::size_t selected = 1) {
    Sessions state(std::move(sessions));
    std::vector<ServerAI> known;
    for (const auto& ai : ais) {
        ServerAI one;
        one.name = ai;
        one.readiness = Readiness::Ready;
        known.push_back(one);
    }
    state.setAIs(std::move(known));
    std::ofstream(dir + "/" + name + ".state", std::ios::binary) << stateFile(state);
    std::ofstream json(dir + "/" + name + ".json", std::ios::binary);
    json << "{\"frames\": " << frames << ", \"tabs\": {\"tabs\": [";
    for (std::size_t i = 0; i < ais.size(); ++i) {
        json << (i == 0 ? "" : ", ") << "{\"id\": \"" << i + 1 << "\", \"kind\": \"ai\", \"ai\": \"" << ais[i]
             << "\", \"title\": \"" << ais[i] << "\"}";
    }
    json << "], \"selected\": \"" << (ais.empty() ? std::string() : std::to_string(selected)) << "\"}}\n";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::string dir = argv[1];
    const std::vector<std::string> ais{"ada", "brook", "cleo"};
    write(dir, "empty", {}, {});
    write(dir, "one-reply", {session(1, "ada", "", talk())}, ais);
    write(dir, "table-code",
          {session(1, "ada", "",
                   {entry(EntryKind::Person, "Compare the three caches, and show me the call."),
                    entry(EntryKind::AI,
                          "Here they are:\n\n"
                          "| Cache | Hits | Misses | Size | What it holds |\n"
                          "|---|---:|---:|---:|---|\n"
                          "| glyphs | 98,211 | 402 | 12 MB | one bitmap for each face, size and subpixel place |\n"
                          "| layouts | 40,090 | 1,877 | 3 MB | the lines of a paragraph at the width it was last set at |\n"
                          "| pictures | 512 | 64 | 210 MB | the decoded pixels of an image that shows |\n\n"
                          "And the call:\n\n"
                          "```cpp\n"
                          "for (const auto& cache : caches) {\n"
                          "    if (cache.misses * 20 > cache.hits) report(cache.name, cache.hits, cache.misses);\n"
                          "}\n"
                          "```\n\n"
                          "Only `pictures` is near the line.")})},
          ais);
    write(dir, "busy-9", {session(1, "ada", "", {entry(EntryKind::Person, "Read all nine parts, please.")}, Activity::Working, 9)},
          ais);
    write(dir, "session-menu",
          {session(1, "ada", "the nightly build", talk()), session(2, "ada", "a second look", talk()),
           session(3, "ada", "release notes", talk(), Activity::Busy)},
          ais, 8);
    // Another tab selected, and names of other widths: the rest of the header is where that puts it.
    const std::vector<std::string> others{"ada", "margaret-the-second", "io"};
    write(dir, "other-tab", {session(1, "ada", "", talk()), session(2, "margaret-the-second", "", talk())}, others, 4, 2);
    write(dir, "help-sheet", {session(1, "ada", "", talk())}, ais);
    return 0;
}
