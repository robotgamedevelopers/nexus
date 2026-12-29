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
#include <optional>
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

// An entry says 1 or 2 by its length, so that text put on its end makes one of the other.
SessionSnapshot::TranscriptItem item(int x) {
    SessionSnapshot::TranscriptItem out;
    out.kind = SessionSnapshot::TranscriptItem::Kind::AiText;
    out.text = std::string(static_cast<std::size_t>(x), 'a');
    return out;
}

std::string says(const SessionSnapshot& snap) {
    std::string out = "<<";
    for (std::size_t i = 0; i < snap.transcript.size(); ++i) out += (i ? ", " : "") + std::to_string(snap.transcript[i].text.size());
    return out + ">>";
}

// One server's life: a disk, the store on it, and the session as it holds it.
struct World {
    st::MemFs disk;
    std::unique_ptr<st::Store> store;
    std::unique_ptr<SessionRecords> records;
    SessionSnapshot snap;
    bool small = true;      // every entry a piece of its own, so that a change of one is more than goes in one transaction

    void open(bool sweep) {
        records.reset();
        store.reset();
        disk.clean_reboot();
        ok(st::Store::open(disk, "walk", st::OpenOptions{}, store), "store");
        records = std::make_unique<SessionRecords>(*store, small ? 1 : SessionRecords::kPieceBytes);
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
    std::string aside = "<<>>";     // what a session set aside still says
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
    for (const auto& rec : w.store->list(kTranscriptAsideKind)) {
        st::Reader r(st::ByteSpan(rec.value));
        (void)r.str();
        const st::Bytes log = r.bytes();
        st::Reader l{st::ByteSpan(log)};
        (void)l.u8();
        char prefix[40];
        std::snprintf(prefix, sizeof prefix, "7/%016llx/", static_cast<unsigned long long>(l.u64()));
        SessionSnapshot kept;
        for (const auto& e : w.store->list(kTranscriptEntryKind, prefix)) {
            SessionSnapshot::TranscriptItem i;
            ok(decode_transcript_item(st::ByteSpan(e.value), i), "an entry set aside");
            kept.transcript.push_back(i);
        }
        out.aside = says(kept);
    }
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
    std::size_t whole = 0, cut_whole = 0, joined = 0, refused_whole = 0;
    bool aside = false, knows_older = false;    // knows_older: the session's record has an older build's transcript in it
    std::vector<std::string> trace;
    // The list says how much of it is the store's once the commit is over: in the middle of one, what it said before.
    std::optional<std::size_t> during;
    const auto record = [&](const std::string& op, std::size_t k = 0, int x = 0) {
        trace.push_back("[op |-> \"" + op + "\", k |-> " + std::to_string(k) + ", x |-> " + std::to_string(x) + ", mem |-> " +
                        says(w.snap) + ", same |-> " + std::to_string(during.value_or(w.snap.transcript.same())) + ", aside |-> " + now.aside + ", reads |-> " + now.reads + ", gen |-> " + std::to_string(now.generation) + "]");
    };
    const auto enough = [&] { return faulty || (whole >= 5 && cut_whole != 0 && joined != 0 && refused_whole != 0 && aside); };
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
        } else if (pick < 8 && k != 0 && list[k - 1].text.size() != static_cast<std::size_t>(x)) {
            const auto as = list.stored_as();
            const bool stores = list.same() == len;
            if (x == 2) {
                list.append_text(k - 1, "a");
            } else {    // the list has no way to shorten an entry: it goes, and another comes in its place
                list.erase(list.begin() + static_cast<std::ptrdiff_t>(k - 1));
                list.insert(list.begin() + static_cast<std::ptrdiff_t>(k - 1), item(x));
            }
            if (faulty && stores) list.stored(as);
            record("edit", k, x);
        } else if (pick < 10 && len != 0) {
            list.resize(k - 1);
            record("cut", k - 1);
        } else if (pick == 10) {
            list = {};
            record("fresh");
        } else if (pick == 11) {
            // The last transaction is refused: whatever went before it, the server goes on with what it holds.
            const auto refuse = [](st::Transaction&) { return Status::refused("not now"); };
            // What was seen in between is what is seen after: the pieces are nobody's.
            const bool is_whole = list.stored_as() == 0 || (w.small && list.same() < len);
            if (w.records->commit(w.snap, refuse).is_ok()) fail("a refused commit is not kept");
            now = look(w.disk);
            if (is_whole) {
                record("begin");
                for (std::size_t i = 0; w.small && i < len; ++i) record("piece");
                ++refused_whole;
            }
            record("refused");
        } else if (pick == 12 && now.generation != 0 && !aside && !knows_older) {
            aside = true;
            ok(w.store->transact([&](st::Transaction& tx) {
                   if (Status s = w.records->set_aside(tx, "7", "7@1#1"); !s.is_ok()) return s;
                   return tx.erase(std::string(DriverSessionManager::kSessionKind), "7");
               }), "set aside");
            const SessionConfig config = w.snap.config;
            w.snap = SessionSnapshot{};
            w.snap.config = config;
            now = look(w.disk);
            record("aside");
        } else if (pick < 17) {
            // The commit, seen after each of its transactions, and cut after one of them now and then.
            std::vector<Seen> after;
            const std::size_t same_before = list.same();
            const bool knows_older_before = knows_older;
            const auto watcher = w.store->watch({}, [&](const st::WatchBatch&) { after.push_back(look(w.disk)); });
            ok(w.records->commit(w.snap), "commit");
            knows_older = false;
            w.store->unwatch(watcher);
            const std::uint64_t was = now.generation, is = after.back().generation;
            most = std::max(most, is);
            const std::size_t stop = rng() % 3 == 0 ? rng() % after.size() : after.size();
            if (was != is) {
                during = same_before;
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
                    during.reset();
                    record(named ? "tidy" : "name");
                    named = true;
                }
            }
            // An old generation with nothing in it leaves nothing to erase, and no transaction to see.
            if (was != is && was != 0 && stop >= after.size() && trace.back().find("\"tidy\"") == std::string::npos) record("tidy");
            during.reset();
            if (stop < after.size()) {
                cut_whole += was != is && !named;
                w.disk = now.disk;
                knows_older = knows_older_before && !named && was != is;
                w.open(true);
                now = look(w.disk);
                record("open");
            }
        } else if (pick == 17) {
            w.small = rng() % 2 == 0;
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
            knows_older = true;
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
