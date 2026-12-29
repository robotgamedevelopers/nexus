// Seeded trace walk of the real store over MemFs for TLC's check against app/store/models/StoreAsideTrace.tla: it saves,
// snapshots and tells, the disk damages what it holds, and the power goes at any step of a save, a snapshot or an open. Each
// record is read back from the disk (look), never from what the walk believes.
//
//   app_store_aside_walk SEED STEPS OUT.tla [--faulty-note]
//
// --faulty-note: one record leaves out a note that is on the disk.
#include "store.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::store;

const std::string kDir = "a";
using Numbers = std::set<std::uint64_t>;

struct Batch {
    std::uint64_t seq = 0;
    bool ok = false;
};
struct Disk {
    std::vector<Batch> log;
    std::uint64_t snap = 0;
    long long floor = 0;
    int notes = 0;
    bool operator==(const Disk& o) const { return text() == o.text(); }
    std::string text() const {
        std::ostringstream out;
        out << "log |-> <<";
        for (std::size_t i = 0; i < log.size(); ++i)
            out << (i ? ", " : "") << "[seq |-> " << log[i].seq << ", ok |-> " << (log[i].ok ? "TRUE" : "FALSE") << "]";
        out << ">>, snap |-> " << snap << ", floor |-> " << floor << ", notes |-> " << notes;
        return out.str();
    }
};

Disk look(MemFs& mem) {
    Disk d;
    Bytes b;
    if (mem.read_whole(kDir + "/log", b).is_ok()) {
        for (std::size_t at = 0; b.size() - at >= Journal::kBatchHeaderBytes;) {
            const std::uint8_t* p = b.data() + at;
            const std::size_t n = get_u32(p + 20), left = b.size() - at - Journal::kBatchHeaderBytes;
            const bool whole = n <= left && crc32c(ByteSpan(p + Journal::kBatchHeaderBytes, n)) == get_u32(p + 24);
            d.log.push_back({get_u64(p + 8), whole});
            at += Journal::kBatchHeaderBytes + std::min(n, left);
        }
    }
    if (mem.read_whole(kDir + "/snapshot", b).is_ok()) d.snap = get_u64(b.data() + 8);
    if (mem.read_whole(kDir + "/log.floor", b).is_ok())
        d.floor = crc32c(ByteSpan(b.data(), 20)) == get_u32(b.data() + 20) ? static_cast<long long>(get_u64(b.data() + 4)) : -1;
    std::vector<std::string> names;
    if (mem.list(kDir, names).is_ok())
        for (const auto& name : names) d.notes += name.rfind("aside-note-", 0) == 0;
    return d;
}

OpenOptions options() {
    OpenOptions o;
    o.auto_compact_bytes = 0;
    return o;
}

std::vector<std::string> records;

[[noreturn]] void stop(const std::string& why) {
    for (std::size_t i = records.size() > 12 ? records.size() - 12 : 0; i < records.size(); ++i)
        std::fprintf(stderr, "%s\n", records[i].c_str());
    std::fprintf(stderr, "store_aside_walk: %s\n", why.c_str());
    std::exit(1);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) stop("SEED STEPS OUT.tla");
    Rng rng(std::strtoull(argv[1], nullptr, 10));
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    const bool faulty = argc > 4;
    bool hidden = false;

    MemFs mem;
    std::unique_ptr<Store> store;
    // written: every number a save was begun with. saved: acknowledged, or found whole by an open. missing: saved, and not in the
    // store when it last opened.
    Numbers written, saved, noted, told, missing;
    const auto have = [&](Store& s) {
        Numbers out;
        for (const auto n : written)
            if (s.get("made", std::to_string(n))) out.insert(n);
        return out;
    };
    const auto put = [&](const char* op, const Disk* d, const char* pc, std::uint64_t arg = 0) {
        std::ostringstream r;
        r << "[op |-> \"" << op << "\", arg |-> " << arg << ", observed |-> " << (d ? "TRUE" : "FALSE") << ", pc |-> \"" << pc << "\", ";
        Disk seen = d ? *d : Disk{};
        if (faulty && !hidden && seen.notes > 0 && std::string(op) == "note") {
            --seen.notes;
            hidden = true;
        }
        r << seen.text() << ", seq |-> " << (store ? store->seq() : 0) << ", has |-> {";
        if (store) {
            bool first = true;
            for (const auto n : have(*store)) {
                r << (first ? "" : ", ") << n;
                first = false;
            }
        }
        r << "}]";
        records.push_back(r.str());
    };
    // What the disk holds should the power go at each step of `work`, each once, with the image itself.
    const auto cuts = [&](const auto& work, MemFs::CrashPlan plan) {
        std::vector<std::pair<Disk, MemFs>> out;
        for (int step = 0; step < 400; ++step) {
            MemFs image = mem;
            int n = 0;
            image.set_step_observer([&](const char*, const std::string&) {
                if (n++ == step) image.kill();
            });
            work(image);
            image.set_step_observer(nullptr);
            image.crash(plan);
            const Disk d = look(image);
            if (out.empty() || !(out.back().first == d)) out.emplace_back(d, image);
            else out.back().second = image;
            if (n <= step) return out;
        }
        stop("a piece of work with no end");
    };

    if (!Store::open(mem, kDir, options(), store).is_ok()) stop("the first open");
    records.push_back("[op |-> \"start\", arg |-> 0, observed |-> FALSE, pc |-> \"open\", " + Disk{}.text() + ", seq |-> 0, has |-> {}]");

    const auto opened_with = [&] {
        const Numbers has = have(*store);
        saved.insert(has.begin(), has.end());
    };
    const auto down = [&](MemFs image) {
        store.reset();
        mem = std::move(image);
        const Disk d = look(mem);
        put("powercut", &d, "down");
    };
    const auto save = [&](MemFs& on, std::uint64_t& seq) {
        std::unique_ptr<Store> s;
        if (!Store::open(on, kDir, options(), s).is_ok()) return false;
        const std::string key = std::to_string(s->seq() + 1);
        return s->transact([&](Transaction& tx) { return tx.put("made", key, Bytes(48, 1)); }, &seq).is_ok();
    };

    while (records.size() < steps + 12) {
        if (store) {
            const auto what = rng.below(100);
            if (what < 45) {
                const std::uint64_t n = store->seq() + 1;
                put("write", nullptr, "open");
                written.insert(n);
                if (!store->transact([&](Transaction& tx) { return tx.put("made", std::to_string(n), Bytes(48, 1)); }).is_ok()) stop("a save");
                saved.insert(n);
                const Disk d = look(mem);
                put("ack", &d, "open");
            } else if (what < 55) {
                // The power goes in the middle of a save. The copies open the store first, which changes nothing: it is whole.
                if (!store->close().is_ok()) stop("a close");
                store.reset();
                MemFs::CrashPlan plan;
                if (rng.below(2) == 0) {
                    plan.tail_fate = MemFs::TailFate::KeepTornPrefix;
                    plan.keep_unsynced_bytes = 40;
                }
                std::uint64_t unused = 0;
                const auto images = cuts([&](MemFs& on) { (void)save(on, unused); }, plan);
                if (const Status st = Store::open(mem, kDir, options(), store); !st.is_ok()) stop("an open of a whole store: " + st.message());
                put("write", nullptr, "open");
                written.insert(store->seq() + 1);
                // The last one is a save that ended: the model's own acknowledgement comes with it, so it is not a cut.
                down(images[rng.below(images.size() > 1 ? images.size() - 1 : 1)].second);
            } else if (what < 67) {
                const Disk was = look(mem);
                if (was.log.empty()) continue;
                if (rng.below(3) == 0) {
                    if (!store->close().is_ok()) stop("a close");
                    store.reset();
                    const auto images = cuts([&](MemFs& on) {
                        std::unique_ptr<Store> s;
                        if (Store::open(on, kDir, options(), s).is_ok()) (void)s->compact();
                    }, {});
                    if (const Status st = Store::open(mem, kDir, options(), store); !st.is_ok()) stop("an open of a whole store: " + st.message());
                    const auto& [d, image] = images[rng.below(images.size())];
                    if (d.snap != was.snap) put("compact", nullptr, "compacted");
                    if (d.log.empty()) put("compacted", nullptr, "open");
                    down(image);
                    continue;
                }
                put("compact", nullptr, "compacted");
                if (rng.below(4) == 0) {
                    // The log can be neither replaced nor cut: nothing more is saved, and the store is opened again.
                    mem.set_fail([](const char* what, const std::string& path) {
                        return std::string(what) == "truncate" || (std::string(what) == "write" && path == kDir + "/log.new");
                    });
                    if (store->compact().is_ok()) stop("a snapshot whose log stayed was no failure");
                    mem.set_fail({});
                    if (store->transact([](Transaction& tx) { return tx.put("made", "none", Bytes(1, 1)); }).is_ok())
                        stop("a save behind what the snapshot has");
                    store.reset();
                    const Disk d = look(mem);
                    put("emptyfails", &d, "down");
                    continue;
                }
                if (!store->compact().is_ok()) stop("a snapshot");
                const Disk d = look(mem);
                put("compacted", &d, "open");
            } else if (what < 77) {
                if (look(mem).notes == 0) continue;
                if (!std::includes(told.begin(), told.end(), noted.begin(), noted.end())) put("tell", nullptr, "open");
                told.insert(noted.begin(), noted.end());
                if (!store->notice_told().is_ok()) stop("notice_told");
                noted.clear();
                const Disk d = look(mem);
                put("putaway", &d, "open");
            } else {
                MemFs image = mem;
                image.crash({});
                down(std::move(image));
            }
            continue;
        }
        // Down: the disk may be damaged, and then the store is opened, whole or cut short.
        Disk now = look(mem);
        const auto what = rng.below(100);
        // Damage that leaves nothing to open from ends the walk, so it comes last.
        const auto spared = [&](MemFs& hurt) {
            std::unique_ptr<Store> s;
            MemFs image = hurt;
            return records.size() < steps && !Store::open(image, kDir, options(), s).is_ok();
        };
        MemFs was = mem;
        if (what < 25 && !now.log.empty()) {
            const std::size_t i = rng.below(now.log.size());
            if (now.log[i].ok) {
                Bytes log;
                (void)mem.read_whole(kDir + "/log", log);
                std::size_t at = 0;
                for (std::size_t j = 0; j < i; ++j) at += Journal::kBatchHeaderBytes + get_u32(log.data() + at + 20);
                mem.corrupt_durable(kDir + "/log", at + Journal::kBatchHeaderBytes + 2);
                if (spared(mem)) {
                    mem = was;
                    continue;
                }
                now = look(mem);
                put("hurtbatch", &now, "down", i + 1);
            }
        } else if (what < 35 && !now.log.empty()) {
            const std::size_t keep = rng.below(now.log.size());
            Bytes log;
            (void)mem.read_whole(kDir + "/log", log);
            std::size_t at = 0;
            for (std::size_t j = 0; j < keep; ++j) at += Journal::kBatchHeaderBytes + get_u32(log.data() + at + 20);
            if (!mem.truncate_and_sync(kDir + "/log", at).is_ok()) stop("a cut");
            if (spared(mem)) {
                mem = was;
                continue;
            }
            now = look(mem);
            put("hurtend", &now, "down", keep);
        } else if (what < 42 && now.floor > 0) {
            mem.corrupt_durable(kDir + "/log.floor", 6);
            if (spared(mem)) {
                mem = was;
                continue;
            }
            now = look(mem);
            put("hurtfloor", &now, "down");
        } else {
            const auto images = cuts([&](MemFs& on) {
                std::unique_ptr<Store> s;
                (void)Store::open(on, kDir, options(), s);
            }, {});
            const bool cut = rng.below(3) == 0;
            // What the whole open comes to, on a copy.
            MemFs whole = mem;
            std::unique_ptr<Store> s;
            const Status opened = Store::open(whole, kDir, options(), s);
            const Disk end = look(whole);
            if (!opened.is_ok()) {
                if (!(end == now)) stop("a refused open wrote to the disk");
                put("find", &now, "refused");
                // A person puts a store back: the walk ends here, as the model does.
                break;
            }
            const bool lost = end.snap != now.snap;
            if (!lost) {
                if (cut && images.size() > 1) {
                    // Cut before anything it does is on the disk: the open might never have been.
                    if (!(images.front().first == now)) stop("the first cut of an open changed the disk");
                    continue;
                }
                mem.set_step_observer(nullptr);
                if (!Store::open(mem, kDir, options(), store).is_ok()) stop("an open");
                opened_with();
                const Disk d = look(mem);
                put("find", &d, "open");
                continue;
            }
            const Numbers has = have(*s);
            Numbers lack;
            std::set_difference(saved.begin(), saved.end(), has.begin(), has.end(), std::inserter(lack, lack.end()));
            Numbers fresh;
            std::set_difference(lack.begin(), lack.end(), missing.begin(), missing.end(), std::inserter(fresh, fresh.end()));
            put("find", &now, "found");
            const auto at = cut ? rng.below(images.size()) : images.size();
            // The stage each cut stands at: nothing yet, copied and noted, past, emptied.
            const auto stage = [&](const Disk& d) {
                return d.snap != now.snap ? (d.log.empty() && d.floor != -1 ? 3 : 2) : d.notes != now.notes ? 1 : 0;
            };
            const Disk* noted_disk = nullptr;
            const Disk* past_disk = nullptr;
            for (const auto& [d, image] : images) {
                (void)image;
                if (stage(d) <= 1) noted_disk = &d;
                if (stage(d) == 2 && past_disk == nullptr) past_disk = &d;
            }
            const int reached = cut ? stage(images[at].first) : 3;
            if (reached >= 1) {
                put("note", noted_disk, "noted");
                noted.insert(fresh.begin(), fresh.end());
            }
            if (reached == 2) put("past", &images[at].first, "snapped");
            if (reached == 3) put("past", past_disk, "snapped");
            if (cut) {
                if (reached == 3) {
                    put("empty", nullptr, "open");
                    missing = lack;
                    saved.insert(has.begin(), has.end());
                }
                down(images[at].second);
                continue;
            }
            if (!Store::open(mem, kDir, options(), store).is_ok()) stop("an open");
            missing = lack;
            opened_with();
            const Disk d = look(mem);
            put("empty", &d, "open");
        }
    }

    std::FILE* out = std::fopen(argv[3], "w");
    if (out == nullptr) stop("cannot write the trace");
    std::fprintf(out, "---- MODULE StoreAsideTraceData ----\nEXTENDS Integers, Sequences\nTrace == <<\n");
    for (std::size_t i = 0; i < records.size(); ++i) std::fprintf(out, "  %s%s\n", records[i].c_str(), i + 1 < records.size() ? "," : "");
    std::fprintf(out, ">>\n====\n");
    std::fclose(out);
    std::printf("records %zu\n", records.size());
    return 0;
}
