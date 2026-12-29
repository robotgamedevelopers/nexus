// Trace walk binding app/engine/models/ImportedMemory.tla to the real imported_memory_dir: a seeded walk on a state
// directory of its own. After every step it records what is on disk (the three homes and their working-memory, there
// or away, the state's own directory, the mark's places) and what the call answered; TLC checks the record (ImportedMemoryTrace).
//
// --faulty-lost records the moved memory's place as empty at one step: Matches must be violated.
#include "app/engine/imported_memory.h"
#include "walk.h"

#include <algorithm>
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
    for (const char* h : {"a", "b", "c"}) fs::create_directories(base / h);
    fs::create_directories(staged);
    put(staged / "MEMORY.md", "notes");
    put(mark, "");

    std::string home = "-", used = "-";
    bool said = false, faulted = false;
    std::vector<std::string> records;
    const auto name_of = [&](const std::string& dir) -> std::string {
        if (dir.empty()) return "-";
        if (dir == staged.string()) return "staged";
        for (const char* h : {"a", "b", "c"}) {
            if (dir == place(h).string()) return h;
        }
        return "unknown: " + dir;
    };
    // MEMORY.md says whose the memory is: v1's notes, or what the AI wrote since.
    const auto what = [&](const fs::path& p) -> std::string {
        if (!fs::is_directory(fs::symlink_status(p, ec))) return "none";
        std::ifstream in(p / "MEMORY.md", std::ios::binary);
        std::string text;
        if (std::getline(in, text)) return text;
        return fs::is_empty(p) ? "empty" : "other";
    };
    // Another AI for each home it may be given, whose mark has its memory there.
    const auto jan = [&](const std::string& h) {
        return base / "state/ais" / ("jan-" + h) / engine::kImportedMemoryMark;
    };
    const auto gone_to = [&](const std::string& h) { return base / (h + ".away"); };
    const auto holds = [&](const std::string& w) { return w == "notes" || w == "own" || w == "other"; };
    const auto marked = [&]() {
        std::vector<std::string> out;
        std::ifstream in(mark, std::ios::binary);
        for (std::string line; std::getline(in, line);) out.push_back(name_of(line));
        return out;
    };
    const auto record = [&](const char* op, const std::string& arg, const std::string& to = "-") {
        std::string there, places, away, recorded, theirs;
        for (const char* h : {"a", "b", "c"}) {
            if (fs::is_directory(base / h)) there += std::string(there.empty() ? "\"" : ", \"") + h + "\"";
            if (fs::exists(jan(h))) theirs += std::string(theirs.empty() ? "\"" : ", \"") + h + "\"";
            std::string holding = what(place(h));
            if (args.faulty == "lost" && !faulted && holding == "notes") {
                holding = "empty";
                faulted = true;
            }
            places += std::string(places.empty() ? "" : ", ") + h + " |-> \"" + holding + "\"";
            away += std::string(away.empty() ? "" : ", ") + h + " |-> \"" +
                    (fs::is_directory(gone_to(h)) ? what(gone_to(h) / "working-memory") : "-") + "\"";
        }
        for (const std::string& m : marked()) recorded += std::string(recorded.empty() ? "\"" : ", \"") + m + "\"";
        records.push_back(std::string("[op |-> \"") + op + "\", arg |-> \"" + arg + "\", to |-> \"" + to + "\", there |-> {" +
                          there + "}, staged |-> \"" + what(staged) + "\", place |-> [" + places + "], away |-> [" + away +
                          "], theirs |-> {" + theirs + "}, mark |-> <<" + recorded + ">>, used |-> \"" + used + "\", said |-> " +
                          (said ? "TRUE" : "FALSE") + "]");
    };
    const auto changed = [&]() {
        used = "-";
        said = false;
    };
    const auto set_home = [&](const std::string& h) {
        home = h;
        changed();
        record("home", h);
    };
    // The home moved whole, or (left) only what is in it.
    const auto carry = [&](const std::string& h, const std::string& g, bool left) {
        const std::string was = what(place(h));
        if (h == g || (was != "notes" && was != "own" && was != "empty") || what(place(g)) != "none") return;
        if (fs::exists(jan(g))) return;
        fs::create_directories(base / g);
        fs::rename(place(h), place(g));
        if (!left) fs::remove_all(base / h);
        changed();
        record(left ? "empty-out" : "carry", h, g);
    };
    const auto away = [&](const std::string& h) {
        if (!fs::is_directory(base / h) || fs::exists(gone_to(h))) return;
        fs::rename(base / h, gone_to(h));
        changed();
        record("away", h);
    };
    const auto back = [&](const std::string& h) {
        if (fs::is_directory(base / h) || !fs::exists(gone_to(h))) return;
        fs::rename(gone_to(h), base / h);
        changed();
        record("back", h);
    };
    const auto make = [&](const std::string& h) {
        if (fs::is_directory(base / h)) return;
        fs::create_directories(base / h);
        record("make", h);
    };
    // A stop between the record and the rename is one only where the call comes to the record.
    const auto open = [&](bool cut) {
        const std::string h = home == "-" ? "" : (base / home).string();
        const std::string there = home == "-" ? "other" : what(place(home));
        cut = cut && holds(what(staged)) && !fs::exists(jan(home)) && (there == "none" || there == "empty");
        std::vector<std::string> notes;
        used = name_of(engine::imported_memory_dir((base / "state").string(), "ivy", h, true, &notes,
                                                   cut ? engine::ImportedMemoryStop::Recorded
                                                       : engine::ImportedMemoryStop::None));
        said = false;
        for (const std::string& n : notes) said = said || n.find(" has files too") != std::string::npos;
        record("open", cut ? "recorded" : "end");
    };
    const auto given = [&]() { return used == "staged" ? staged : used == "-" ? fs::path() : place(used); };
    const auto write = [&]() {
        if (given().empty() || what(given()) != "empty") return;
        put(given() / "MEMORY.md", "own");
        record("write", "-");
    };
    const auto remove = [&]() {
        if (given().empty() || (what(given()) != "notes" && what(given()) != "own")) return;
        fs::remove_all(given());
        changed();
        record("remove", "-");
    };
    const auto other = [&](const std::string& h) {
        const std::vector<std::string> m = marked();
        if (!fs::is_directory(base / h) || std::find(m.begin(), m.end(), h) != m.end() || what(place(h)) != "none") return;
        fs::create_directories(place(h));
        put(place(h) / "theirs.md", "x");
        changed();
        record("other", h);
    };
    const auto give = [&](const std::string& h) {
        const std::vector<std::string> m = marked();
        const std::string here = what(place(h)), off = what(gone_to(h) / "working-memory");
        if (fs::exists(jan(h)) || used == h || (!m.empty() && m.front() == h) || here == "notes" || here == "own" ||
            off == "notes" || off == "own") {
            return;
        }
        fs::create_directories(jan(h).parent_path());
        put(jan(h), (place(h).string() + "\n").c_str());
        changed();
        record("give", h);
    };
    const auto remake = [&]() {
        if (what(staged) != "none") return;
        fs::create_directories(staged);
        record("remake", "-");
    };

    record("init", "-");
    walk::Random rnd(args.seed);
    // By seed, one opening always played: (0) a stop between the two steps, the move, then another home; (1) somebody
    // else's directory there, then a free home; (2) moved, removed by the AI, opened again; (3) the home moved with the
    // memory, opened before ais.json names it and after; (4) both homes gone; (5) a disk away, a memory written elsewhere, the
    // disk back; (6) the same with nothing written; (7) the first home another AI's, and the next one gone.
    switch (args.seed % 8) {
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
        case 2:
            set_home("a");
            open(false);
            remove();
            open(false);
            write();
            open(false);
            break;
        case 3:
            set_home("a");
            open(false);
            carry("a", "b", args.seed % 2 == 0);
            open(false);
            set_home("b");
            open(false);
            break;
        case 4:
            set_home("a");
            open(false);
            carry("a", "b", false);
            set_home("c");
            open(false);
            break;
        case 7:
            set_home("a");
            open(false);
            carry("a", "b", true);
            set_home("b");
            open(false);
            other("a");
            give("a");
            remove();
            open(false);
            remove();
            give("a");
            set_home("a");
            open(false);
            break;
        default:
            set_home("a");
            open(false);
            away("a");
            set_home(args.seed % 2 == 0 ? "b" : "-");
            open(false);
            if (args.seed % 8 == 5) write();
            back("a");
            open(false);
            break;
    }
    while (static_cast<int>(records.size()) - 1 < args.steps) {
        const auto any = [&rnd]() { return std::string(1, static_cast<char>('a' + rnd.below(3))); };
        switch (rnd.below(17)) {
            case 0:
            case 1: set_home(any()); break;
            case 2: set_home("-"); break;
            case 3: other(any()); break;
            case 4: remake(); break;
            case 5: if (rnd.below(4) == 0) remove(); break;
            case 6: open(true); break;
            case 7: {
                const std::string h = any();
                carry(h, any(), rnd.below(2) == 0);
                break;
            }
            case 8: make(any()); break;
            case 9: away(any()); break;
            case 10:
            case 11: back(any()); break;
            case 12: write(); break;
            case 13: if (rnd.below(4) == 0) give(any()); break;
            default: open(false); break;
        }
    }
    fs::remove_all(base, ec);
    return walk::write(args.out, "ImportedMemoryTraceData", records, "") ? 0 : 1;
}
