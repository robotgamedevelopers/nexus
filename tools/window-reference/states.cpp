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

// Entries that carry a mark (v1.0.80 SessionEntry).
EntryRef marked(std::string text, void (*mark)(SessionEntry&)) {
    auto e = std::make_shared<SessionEntry>();
    e->kind = EntryKind::Notice;
    e->text = std::move(text);
    mark(*e);
    return e;
}

std::string quoted(const std::string& text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '\n') out += "\\n";
        else if (c == '"' || c == '\\') out += std::string("\\") + c;
        else out += c;
    }
    return out + "\"";
}

const char* kind_name(EntryKind kind) {
    switch (kind) {
        case EntryKind::Person: return "person";
        case EntryKind::AI: return "ai";
        case EntryKind::Tool: return "tool";
        case EntryKind::Bus: return "bus";
        case EntryKind::Notice: break;
    }
    return "notice";
}

// The first session's facts: its entries as v2's sync has them, and what its state says beside them.
std::string facts_of(const SessionView& s, bool hide) {
    std::string out = "\"session\": {\"id\": \"" + std::to_string(s.id) + "\", \"hide\": " + (hide ? "true" : "false") +
                      ", \"compacting\": " + (s.compacting ? "true" : "false");
    if (!s.info.goal.empty()) out += ", \"goal\": " + quoted(s.info.goal);
    if (s.credits.out) {
        out += ", \"credits\": {\"account\": " + quoted(s.credits.account) +
               ", \"reset_at\": " + std::to_string(s.credits.resetAt) + "}";
    }
    // The state's lights, as v2's state says them (app/engine/window_sections/cursor.cpp).
    out += "}, \"cursor\": {\"session\": \"" + std::to_string(s.id) + "\", \"look\": \"" +
           (s.activity == Activity::Idle ? "grey" : "pulse") + "\", \"agents\": " + std::to_string(std::max(1u, s.activeAgents)) +
           ", \"nudges\": 0, \"others\": []}, \"entries\": [";
    for (std::size_t i = 0; i < s.entries.size(); ++i) {
        const auto& e = *s.entries[i];
        out += std::string(i == 0 ? "" : ", ") + "{\"kind\": \"" + kind_name(e.kind) + "\", \"text\": " + quoted(e.text) +
               ", \"account_email_end\": " + std::to_string(e.accountEmailEnd) + ", \"detail_start\": " +
               std::to_string(e.detailStart) + ", \"compaction\": " + (e.compaction ? "true" : "false") + "}";
    }
    return out + "], ";
}

const char* const kReply = "Yes. The build is green: every check passed, and the page is up.";

std::vector<EntryRef> talk() {
    return {entry(EntryKind::Person, "Is the build green?"), entry(EntryKind::AI, kReply)};
}

// `frames`: how many v1.0.80 draws before it takes the picture (src/main.cpp screenshot), 60 a second from 1000 s on.
void write(const std::string& dir, const std::string& name, std::vector<SessionRef> sessions,
           const std::vector<std::string>& ais, int frames = 4, bool hide = false) {
    const std::string facts = sessions.empty() ? std::string() : facts_of(*sessions.front(), hide);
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
    json << "{\"frames\": " << frames << ", " << facts << "\"tabs\": {\"tabs\": [";
    for (std::size_t i = 0; i < ais.size(); ++i) {
        json << (i == 0 ? "" : ", ") << "{\"id\": \"" << i + 1 << "\", \"kind\": \"ai\", \"ai\": \"" << ais[i]
             << "\", \"title\": \"" << ais[i] << "\"}";
    }
    json << "], \"selected\": \"" << (ais.empty() ? "" : "1") << "\"}}\n";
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
    // Every kind of entry, and what stands under them.
    const auto account = [](SessionEntry& e) { e.accountEmailEnd = std::uint32_t(e.text.find(" (")); };
    const auto compacted = [](SessionEntry& e) { e.compaction = true; };
    const auto detailed = [](SessionEntry& e) { e.detailStart = std::uint32_t(e.text.find('\n') + 1); };
    write(dir, "messages",
          {session(1, "ada", "",
                   {entry(EntryKind::Person, "Please look at the ring test on the second machine and tell me what you find there "
                                             "when you have the time today."),
                    entry(EntryKind::Bus, "emma\nThe ring test **passes** here. See https://example.com/run/7 for the log."),
                    entry(EntryKind::Notice, "The model is now opus.")})},
          ais);
    write(dir, "work",
          {session(1, "ada", "",
                   {entry(EntryKind::Tool, "Bash: ls"), entry(EntryKind::Tool, "Read: /src/window/view.cpp"),
                    entry(EntryKind::Tool, "Bash: curl https://example.com/a/long/path/that/goes/on/past/the/edge/of/the/group"),
                    entry(EntryKind::Tool, "Edit: /src/window/window_app.h"),
                    marked("Switched to ada@example.com (work)", account), entry(EntryKind::Person, "carry on"),
                    marked("Compacted.", compacted)})},
          ais);
    write(dir, "details",
          {session(1, "ada", "",
                   {marked("The harness stopped before it answered.\nexit status 7", detailed),
                    entry(EntryKind::Notice, "**Usage**\nWeekly 12% used\nFable 7% used")})},
          ais);
    write(dir, "info",
          {session(1, "ada", "",
                   {entry(EntryKind::Notice, "**Session info**\n- **AI:** ada\n- **Model:** `opus`\n- **Session:** 1\n\n"
                                             "**Working directories**\n- `/work/ada`\n- `/work/shared`")})},
          ais);
    {
        auto out = std::make_shared<SessionView>(*session(1, "ada", "", talk()));
        out->credits = Credits{true, 1764561600, "ada@example.com"};   // 1 December 2025, 04:00 UTC
        write(dir, "credits", {out}, ais);
    }
    write(dir, "hidden",
          {session(1, "ada", "",
                   {entry(EntryKind::Person, "Is the build green?"), entry(EntryKind::AI, "I will ask emma."),
                    entry(EntryKind::Tool, "Bash: make"), entry(EntryKind::Bus, "emma\nIt is green."),
                    entry(EntryKind::AI, "It is, emma says.")})},
          ais, 4, true);
    // A goal over the conversation: one that fits a line, and one cut at a third of the area's height.
    const auto aimed = [&](const std::string& goal) {
        auto out = std::make_shared<SessionView>(*session(1, "ada", "", talk()));
        out->info.goal = goal;
        return SessionRef(out);
    };
    write(dir, "goal", {aimed("Keep the build green")}, ais);
    std::string long_goal = "Read every part of the window";
    for (int i = 0; i < 40; ++i) long_goal += ", then the next one after it";
    write(dir, "goal-long", {aimed(long_goal)}, ais);
    // As many agents as do not fit, under a reply: the strip has a line of its own, and a number.
    write(dir, "busy-90", {session(1, "ada", "", talk(), Activity::Working, 90)}, ais);
    write(dir, "help-sheet", {session(1, "ada", "", talk())}, ais);
    return 0;
}
