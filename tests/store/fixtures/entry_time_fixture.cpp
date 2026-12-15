// Writes entry_time_store.h: one record and one snapshot of a store whose entries carry the time each was stored
// (store::Entry::at_ms, docs/formats.md "An entry's time"), each the bytes the build that added the time wrote, so that
// store_test's entry_time group checks every later build reads them. Not part of the build: it compiles against the
// tree it is run in, and its output is committed.
//
//   c++ -std=c++20 -Isrc tests/store/fixtures/entry_time_fixture.cpp src/store/store.cpp src/store/journal.cpp \
//       src/store/codec.cpp src/store/mem_fs.cpp -o entry_time_fixture
//   ./entry_time_fixture > tests/store/fixtures/entry_time_store.h
//
// The step: session 1 made for ada, then an entry of each kind with a tail, each with its time: the person's (kind 0)
// at 1000, the AI's (1, continues) at 2000, a compaction notice (2) at 3000, a tool line (3, peer) at 4000, a bus
// message (5, its envelope) at 5000, and an AI entry with no time (0).

#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "store/fs.h"
#include "store/journal.h"
#include "store/store.h"

using namespace nexus::store;

namespace {

Change timed(std::uint8_t kind, const std::string& text, std::uint64_t ms) {
    Change c;
    c.kind = Change::Kind::Append;
    c.entry = Entry{kind, text, true};
    c.entry.at_ms = ms;
    return c;
}

bool steps(Store& s) {
    Change info;
    info.kind = Change::Kind::SetInfo;
    info.info = Info{"ada", "claude", "work", "opus", "high"};
    Change ai = timed(1, "Looking.", 2000);
    ai.entry.continues = true;
    Change notice = timed(2, "Context compacted.", 3000);
    notice.entry.compaction = true;
    Change tool = timed(3, "Bash: ls", 4000);
    tool.entry.peer = true;
    Change bus = timed(5, "bo\nhello", 5000);
    bus.entry.bus_prompt = "Message from bo";
    const std::vector<Change> first = {info, timed(0, "Why?", 1000), ai, notice, tool, bus, timed(1, "untimed", 0)};
    return s.commit(1, first, "w1", 1).is_ok();
}

void print(const char* name, const Bytes& bytes) {
    std::printf("const std::uint8_t %s[] = {", name);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        std::printf("%s%s0x%02x", i == 0 ? "" : ",", i % 16 == 0 ? "\n    " : " ", bytes[i]);
    }
    std::printf("\n};\n");
}

} // namespace

int main() {
    MemFs logs;
    MemFs compacted;
    {
        std::unique_ptr<Store> s;
        if (!Store::open(logs, "store", StoreOptions{}, s).is_ok() || !steps(*s)) return 1;
        StoreOptions small;
        small.compact_bytes = 1;
        std::unique_ptr<Store> c;
        if (!Store::open(compacted, "store", small, c).is_ok() || !steps(*c)) return 1;
    }
    Journal j(logs, "store");
    Journal::Recovery rec;
    Journal k(compacted, "store");
    Journal::Recovery snap;
    if (!j.open(rec).is_ok() || rec.records.size() != 1 || !k.open(snap).is_ok() || snap.snapshot.empty()) return 1;
    std::printf("// Written by entry_time_fixture.cpp from the build that added the entry's time: do not edit.\n"
                "#pragma once\n\n#include <cstdint>\n\n");
    print("kEntryTimeRecord", rec.records[0]);
    print("kEntryTimeSnapshot", snap.snapshot);
    return 0;
}
