// Trace walk binding app/engine/models/ImportedMemory.tla to the real imported_memory_dir: a seeded walk on a state
// directory of its own. After every step it records what is on disk (the two homes' working-memory, the state's own
// directory, the mark's text) and what the call answered; TLC checks the record (ImportedMemoryTrace).
//
// --faulty-lost records the moved memory's place as empty at one step: Matches must be violated.
#include "app/engine/imported_memory.h"
#include "walk.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace engine = nexus::app::engine;
namespace fs = std::filesystem;

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    std::error_code ec;
    const fs::path base = fs::absolute("imported-memory-walk-" + std::to_string(args.seed) + args.faulty);
    fs::remove_all(base, ec);
    const fs::path ours = base / "state/ais/ivy", staged = ours / "memory", mark = ours / engine::kImportedMemoryMark;
    const auto place = [&](const std::string& h) { return base / h / "working-memory"; };
    const auto put = [](const fs::path& p, const char* text) { std::ofstream(p, std::ios::binary) << text; };
    for (const char* h : {"a", "b"}) fs::create_directories(base / h);
    fs::create_directories(staged);
    put(staged / "MEMORY.md", "notes");
    put(mark, "");

    std::string home = "-", used = "-";
    bool faulted = false;
    std::vector<std::string> records;
    const auto name_of = [&](const std::string& dir) -> std::string {
        if (dir.empty()) return "-";
        if (dir == staged.string()) return "staged";
        for (const char* h : {"a", "b"}) {
            if (dir == place(h).string()) return h;
        }
        return "unknown: " + dir;
    };
    const auto what = [&](const fs::path& p) -> std::string {
        if (!fs::is_directory(fs::symlink_status(p, ec))) return "none";
        if (fs::exists(p / "MEMORY.md")) return "notes";
        return fs::is_empty(p) ? "empty" : "other";
    };
    const auto record = [&](const char* op, const std::string& arg) {
        std::ifstream in(mark, std::ios::binary);
        std::string at((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        while (!at.empty() && at.back() == '\n') at.pop_back();
        std::string a = what(place("a"));
        const std::string b = what(place("b"));
        if (args.faulty == "lost" && !faulted && a == "notes") {
            a = "empty";
            faulted = true;
        }
        records.push_back(std::string("[op |-> \"") + op + "\", arg |-> \"" + arg + "\", staged |-> \"" + what(staged) +
                          "\", place |-> [a |-> \"" + a + "\", b |-> \"" + b + "\"], record |-> \"" + name_of(at) +
                          "\", used |-> \"" + used + "\"]");
    };
    const auto set_home = [&](const std::string& h) {
        home = h;
        record("home", h);
    };
    // A stop between the record and the rename is one only where the call comes to the record.
    const auto open = [&](bool cut) {
        const std::string h = home == "-" ? "" : (base / home).string();
        const std::string was = what(staged);
        const std::string there = home == "-" ? "other" : what(place(home));
        cut = cut && was == "notes" && (there == "none" || there == "empty");
        used = name_of(engine::imported_memory_dir((base / "state").string(), "ivy", h, true, nullptr,
                                                   cut ? engine::ImportedMemoryStop::Recorded
                                                       : engine::ImportedMemoryStop::None));
        record("open", cut ? "recorded" : "end");
    };
    const auto remove = [&]() {
        const fs::path at = used == "staged" ? staged : used == "-" ? fs::path() : place(used);
        if (at.empty() || what(at) != "notes") return;
        fs::remove_all(at);
        record("remove", "-");
    };
    const auto other = [&](const std::string& h) {
        if (what(place(h)) != "none") return;
        fs::create_directories(place(h));
        put(place(h) / "theirs.md", "x");
        record("other", h);
    };
    const auto remake = [&]() {
        if (what(staged) != "none") return;
        fs::create_directories(staged);
        record("remake", "-");
    };

    record("init", "-");
    walk::Random rnd(args.seed);
    // By seed, one opening always played: (0) a stop between the two steps, the move, then another home; (1) somebody
    // else's directory there, then a free home; (2) moved, removed by the AI, opened again.
    switch (args.seed % 3) {
        case 0:
            set_home("a");
            open(true);
            open(false);
            remake();
            set_home("b");
            open(false);
            break;
        case 1:
            other("a");
            set_home("a");
            open(false);
            set_home("b");
            open(false);
            set_home("-");
            open(false);
            break;
        default:
            set_home("a");
            open(false);
            remove();
            open(false);
            break;
    }
    while (static_cast<int>(records.size()) - 1 < args.steps) {
        switch (rnd.below(10)) {
            case 0: set_home("a"); break;
            case 1: set_home("b"); break;
            case 2: set_home("-"); break;
            case 3: other(rnd.below(2) == 0 ? "a" : "b"); break;
            case 4: remake(); break;
            case 5: if (rnd.below(4) == 0) remove(); break;
            case 6: open(true); break;
            default: open(false); break;
        }
    }
    fs::remove_all(base, ec);
    return walk::write(args.out, "ImportedMemoryTraceData", records, "") ? 0 : 1;
}
