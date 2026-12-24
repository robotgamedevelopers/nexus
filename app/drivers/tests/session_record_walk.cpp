// Trace walk: a seeded random walk of the real SessionRecords (session_record.h) over a real store on a file system in
// memory, for TLC to check against models/AppSessionRecord.tla (models/AppSessionRecordTrace.tla). After each of its
// transactions the disk is copied, and what a server would read that found it so is the step's record; now and then the
// walk goes on from such a copy, as after a server that died there. No process, clock or file of its own but the trace.
//
//   app_drivers_session_record_walk <seed> <steps> <out.tla> [--faulty-forgot]
//
// --faulty-forgot: a change to an entry the store has is hidden from the list's count of what is the store's.
#include "sessions.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

constexpr std::size_t kMaxLen = 3;

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "session_record_walk: %s\n", why.c_str());
    std::exit(1);
}

void ok(const Status& s, const char* what) {
    if (!s.is_ok()) fail(std::string(what) + ": " + s.message());
}

SessionSnapshot::TranscriptItem item(int x) {
    SessionSnapshot::TranscriptItem out;
    out.kind = SessionSnapshot::TranscriptItem::Kind::AiText;
    out.text = std::to_string(x);
    return out;
}

std::string says(const SessionSnapshot& snap) {
    std::string out = "<<";
    for (std::size_t i = 0; i < snap.transcript.size(); ++i) out += (i ? ", " : "") + snap.transcript[i].text;
    return out + ">>";
}

// One server's life: a disk, the store on it, and the session as it holds it.
struct World {
    st::MemFs disk;
    std::unique_ptr<st::Store> store;
    std::unique_ptr<SessionRecords> records;
    SessionSnapshot snap;

    void open(bool sweep) {
        records.reset();
        store.reset();
        disk.clean_reboot();
        ok(st::Store::open(disk, "walk", st::OpenOptions{}, store), "store");
        records = std::make_unique<SessionRecords>(*store, 1);      // every entry a piece of its own
        const auto rec = store->get(DriverSessionManager::kSessionKind, "7");
        snap = SessionSnapshot{};
        snap.config.session_id = "7";
        snap.config.ai_name = "ada";
        bool move_over = false;
        if (rec) ok(records->load(*rec, snap, move_over), "load");
        if (sweep) ok(records->sweep(), "sweep");
    }
    std::uint64_t generation() const {
        const auto rec = store->get(kTranscriptLogKind, "7");
        if (!rec) return 0;
        st::Reader r(st::ByteSpan(rec->value));
        (void)r.u8();
        return r.u64();
    }
};

struct Seen {
    st::MemFs disk;
    std::string reads;
    std::uint64_t generation = 0;
};

Seen look(const st::MemFs& disk) {
    Seen out;
    out.disk = disk;
    World w;
    w.disk = disk;
    w.open(false);
    out.reads = says(w.snap);
    out.generation = w.generation();
    return out;
}

}  // namespace

int main(int argc, char** argv) {
    const bool faulty = argc == 5 && std::string_view(argv[4]) == "--faulty-forgot";
    if (argc != 4 && !faulty) {
        std::fprintf(stderr, "usage: app_drivers_session_record_walk <seed> <steps> <out.tla> [--faulty-forgot]\n");
        return 2;
    }
    std::mt19937_64 rng(std::strtoull(argv[1], nullptr, 10));
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    World w;
    w.open(false);
    Seen now = look(w.disk);
    std::uint64_t most = 1;
    std::size_t whole = 0, cut_whole = 0, joined = 0;
    std::vector<std::string> trace;
    const auto record = [&](const std::string& op, std::size_t k = 0, int x = 0) {
        trace.push_back("[op |-> \"" + op + "\", k |-> " + std::to_string(k) + ", x |-> " + std::to_string(x) + ", mem |-> " +
                        says(w.snap) + ", reads |-> " + now.reads + ", gen |-> " + std::to_string(now.generation) + "]");
    };
    const auto enough = [&] { return faulty || (whole >= 5 && cut_whole != 0 && joined != 0); };
    // Longer than asked when it has not yet done what its check is about.
    while (trace.size() < steps || (!enough() && trace.size() < 20 * steps)) {
        auto& list = w.snap.transcript;
        const std::size_t len = list.size();
        const int x = 1 + static_cast<int>(rng() % 2);
        const std::size_t k = len == 0 ? 0 : 1 + rng() % len;
        const auto pick = rng() % 20;
        if (pick < 5 && len < kMaxLen) {
            list.push_back(item(x));
            record("push", 0, x);
        } else if (pick == 5 && k != 0 && len < kMaxLen) {
            list.insert(list.begin() + static_cast<std::ptrdiff_t>(k - 1), item(x));
            record("insert", k, x);
        } else if (pick < 8 && k != 0 && list[k - 1].text != std::to_string(x)) {
            const auto as = list.stored_as();
            const bool stores = list.same() == len;
            // The list has no way to set an entry: it goes and comes back changed, and what follows it with it.
            std::vector<SessionSnapshot::TranscriptItem> rest(list.begin() + static_cast<std::ptrdiff_t>(k), list.end());
            list.resize(k - 1);
            list.push_back(item(x));
            for (auto& r : rest) list.push_back(std::move(r));
            if (faulty && stores) list.stored(as);
            record("edit", k, x);
        } else if (pick < 10 && len != 0) {
            list.resize(k - 1);
            record("cut", k - 1);
        } else if (pick == 10) {
            list = {};
            record("fresh");
        } else if (pick < 17) {
            // The commit, seen after each of its transactions, and cut after one of them now and then.
            std::vector<Seen> after;
            const auto watcher = w.store->watch({}, [&](const st::WatchBatch&) { after.push_back(look(w.disk)); });
            ok(w.records->commit(w.snap), "commit");
            w.store->unwatch(watcher);
            const std::uint64_t was = now.generation, is = after.back().generation;
            most = std::max(most, is);
            const std::size_t stop = rng() % 3 == 0 ? rng() % after.size() : after.size();
            if (was != is) {
                ++whole;
                record("begin");
            }
            bool named = false;
            for (std::size_t i = 0; i < after.size() && i <= stop; ++i) {
                now = after[i];
                if (was == is) {
                    record("commit");
                } else if (now.generation != is) {
                    record("piece");
                } else {
                    record(named ? "tidy" : "name");
                    named = true;
                }
            }
            // An old generation with nothing in it leaves nothing to erase, and no transaction to see.
            if (was != is && was != 0 && stop >= after.size() && trace.back().find("\"tidy\"") == std::string::npos) record("tidy");
            if (stop < after.size()) {
                cut_whole += was != is && !named;
                w.disk = now.disk;
                w.open(true);
                now = look(w.disk);
                record("open");
            }
        } else if (pick == 17) {
            w.open(true);
            now = look(w.disk);
            record("open");
        } else if (pick >= 18 && now.reads != "<<>>") {
            // An older build's server: it knows the session's record alone, and keeps the whole in it.
            const auto rec = w.store->get(DriverSessionManager::kSessionKind, "7");
            SessionSnapshot old;
            if (!rec) fail("no record");
            ok(decode_session_record(st::ByteSpan(rec->value), old), "the older build reads it");
            World check;
            check.disk = w.disk;
            check.open(false);
            if (check.snap.transcript.size() >= kMaxLen) continue;
            joined += now.generation != 0;
            old.transcript.push_back(item(x));
            ok(w.store->transact([&](st::Transaction& tx) {
                   return tx.put(std::string(DriverSessionManager::kSessionKind), "7", encode_session_record(old), st::SchemaVersion{1, 1, 1});
               }), "the older build writes it");
            w.open(true);
            now = look(w.disk);
            record("older", 0, x);
        }
    }
    if (!enough()) fail("a walk that writes nothing whole, cuts none or meets no older build checks too little");
    std::ofstream out(argv[3]);
    out << "---- MODULE AppSessionRecordTraceData ----\n\\* Written by app/drivers/tests/session_record_walk.cpp.\nEXTENDS Naturals, Sequences\n"
        << "TraceMaxGen == " << most + 1 << "\nTrace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) out << "  " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    out << ">>\n====\n";
    out.close();
    if (!out) fail("cannot write the trace");
    std::printf("records %zu, %zu written whole, %zu of them cut, %zu after an older build\n", trace.size(), whole, cut_whole, joined);
    return 0;
}
