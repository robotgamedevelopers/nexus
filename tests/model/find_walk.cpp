// The find bar's cursor (src/transcript_find.h) driven through a seeded walk: a transcript that grows at its end and,
// as history, at its front, loses entries, and changes its query, with next and previous between, each step recorded
// for FindCursorTrace.tla, which checks it against FindCursor.tla. No time, no sockets, no files but the trace.
//
//   find_walk <seed> <steps> <out.tla> [--faulty-ordinal]

#include "transcript_find.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace nexus;

constexpr std::size_t kEntries = 8;
constexpr int kPer = 2;
constexpr std::uint64_t kStart = 200;

struct Row {
    int x, y;   // how many times each query's word stands in the entry
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: find_walk <seed> <steps> <out.tla> [--faulty-ordinal]\n");
        return 2;
    }
    std::mt19937 rng(static_cast<unsigned>(std::stoul(argv[1])));
    const int steps = std::stoi(argv[2]);
    std::ofstream out(argv[3]);
    TranscriptFind find;
    const auto seed = std::stoul(argv[1]);
    const FindOptions options{seed == 2, seed != 1, seed != 2};
    find.configure(options);
    for (int i = 4; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--faulty-ordinal")) find.keepOrdinal = true;
        else return 2;
    }
    std::vector<Entry> entries;
    std::vector<Row> rows;
    std::uint64_t lo = kStart, hi = kStart - 1, generation = 0;
    bool queryX = true;
    find.setQuery("x");
    const auto text = [](const Row& r) {
        std::string t;
        for (int k = 0; k < r.x; ++k) t += (k == 0 ? "x " : "X ");
        for (int k = 0; k < r.y; ++k) t += (k == 0 ? "y " : "Y ");
        return t + ".";
    };
    const auto units = [&](std::size_t i) { return std::vector<std::string>{entries[i].text}; };
    const auto count = [&](const Row& r) { return queryX ? r.x : r.y; };
    const std::uint64_t maxId = kStart + static_cast<std::uint64_t>(steps);
    out << "---- MODULE FindCursorTraceData ----\nTraceEntries == " << kEntries << "\nTraceStart == " << kStart
        << "\nTraceOldest == " << (options.oldestFirst ? "TRUE" : "FALSE")
        << "\nTraceWrap == " << (options.wrap ? "TRUE" : "FALSE")
        << "\nTraceExact == " << (options.caseSensitive ? "TRUE" : "FALSE")
        << "\nTraceMaxId == " << maxId << "\nTrace == <<\n";
    bool first = true;
    const auto record = [&](const char* op, int n, std::size_t i) {
        find.refresh(entries, generation, units);
        out << (first ? "" : ",\n") << "[op |-> \"" << op << "\", n |-> " << n << ", i |-> " << i << ", counts |-> <<";
        for (std::size_t k = 0; k < rows.size(); ++k) out << (k ? ", " : "") << count(rows[k]);
        out << ">>, trans |-> <<";
        for (std::size_t k = 0; k < rows.size(); ++k)
            out << (k ? ", " : "") << "[id |-> " << entries[k].origin << ", n |-> " << find.matchesIn(k) << "]";
        const auto* c = find.current();
        out << ">>, cursor |-> [has |-> " << (c ? "TRUE" : "FALSE") << ", id |-> " << (c ? c->origin : 0)
            << ", ord |-> " << (c ? c->ordinal : 0) << "]]";
        first = false;
    };
    record("init", 0, 0);
    std::uniform_int_distribution<int> per(0, kPer);
    for (int step = 0; step < steps; ++step) {
        const int pick = std::uniform_int_distribution<int>(0, 11)(rng);
        if (pick < 3) {
            if (entries.size() >= kEntries) continue;
            Row r{per(rng), per(rng)};
            rows.push_back(r);
            entries.push_back(Entry{EntryKind::AI, text(r), 0, ++hi});
            record("arrive", count(r), 0);
        } else if (pick < 5) {
            if (entries.size() >= kEntries || lo <= 1) continue;
            Row r{per(rng), per(rng)};
            rows.insert(rows.begin(), r);
            entries.insert(entries.begin(), Entry{EntryKind::AI, text(r), 0, --lo});
            ++generation;   // the mirror rebuilds the transcript when history arrives
            record("backfill", count(r), 0);
        } else if (pick < 6) {
            if (entries.empty()) continue;
            const auto i = std::uniform_int_distribution<std::size_t>(0, entries.size() - 1)(rng);
            rows.erase(rows.begin() + static_cast<std::ptrdiff_t>(i));
            entries.erase(entries.begin() + static_cast<std::ptrdiff_t>(i));
            ++generation;
            record("remove", 0, i + 1);
        } else if (pick < 7) {
            queryX = !queryX;
            find.setQuery(queryX ? "x" : "y");
            record("requery", 0, 0);
        } else if (pick < 10) {
            find.next();
            record("next", 0, 0);
        } else {
            find.previous();
            record("previous", 0, 0);
        }
    }
    out << "\n>>\n====\n";
    return out ? 0 : 1;
}
