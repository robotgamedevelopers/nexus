// Trace walk binding app/engine/models/BoardFiles.tla to the real board: begin_board's jobs (work, then finish) over
// BusBoardHost, the A9 bus, the engine's A2 backend and a store on MemFs, with the notes' files in a real directory of
// the walk's own. After every step it records what is really there: each note's state in the bus, its directory's
// files against the bytes posted, the store's file records, and the taker's work directory. TLC checks the record
// against the model (BoardFilesTrace).
//
// A server that ends inside a step cannot be stopped at a chosen write from here, so a cut puts back on disk what the
// ended process had there: the directories as they were when it ended, without the clean-up its destructors did.
//
//   app_engine_board_files_walk SEED STEPS OUT.tla [--faulty-disk]
//
// --faulty-disk records one directory as gone that is there, so Matches must fail (the walk binds).
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/broker/board_bus_host.h"
#include "app/engine/engine.h"
#include "app/store/schema.h"
#include "core/crypto/pq_sign.h"
#include "walk.h"

namespace broker = nexus::app::broker;
namespace bus = nexus::app::bus;
namespace engine = nexus::app::engine;
namespace store = nexus::app::store;
namespace fs = std::filesystem;

namespace {

constexpr int kNotes = 6;
constexpr int kImported = 2;
constexpr std::size_t kFiles = 2;
const std::atomic<bool> kGoOn{false};

std::string get(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}
void put(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary | std::ios::trunc) << text;
}

class DirSyncFaultFs final : public store::MemFs {
public:
    bool fail = false;
    store::Status sync_dir(const std::string& dir) override {
        return fail ? store::Status::failed("injected directory sync failure") : store::MemFs::sync_dir(dir);
    }
};

struct Note {
    std::string id;       // once posted
    std::string place;    // of its directory, once known
    std::optional<broker::BoardFileJob> job;
    bool staged = false;  // the job is a post's
    std::string record;   // its bus record, while it is set aside
    bool got = false;
};

struct Walk {
    fs::path root;
    DirSyncFaultFs mfs;
    bus::ManualClock clock{1796000000000ULL};
    bus::BuiltinSecretScanner scanner;
    bus::NullWakeSink sink;
    std::unique_ptr<store::Store> st;
    std::unique_ptr<engine::A2StoreBusBackend> backend;
    std::unique_ptr<bus::BusEngine> b;
    std::unique_ptr<broker::BusBoardHost> host;
    broker::BrokerDirectory dir;
    std::array<Note, kNotes + 1> notes;  // from 1
    std::string phase = "starting";
    std::vector<std::string> records;
    std::string faulty;
    bool faulted = false;
    bool broken = false;

    void expect(bool ok, const char* what) {
        if (ok || broken) return;
        broken = true;
        std::fprintf(stderr, "engine_board_files_walk: %s\n", what);
    }

    fs::path files() const { return root / "notes" / "files"; }
    fs::path work(const char* ai) const { return root / "work" / ai; }
    static std::string name(int n, std::size_t f) { return "n" + std::to_string(n) + "-" + std::to_string(f) + ".txt"; }
    static std::string bytes(int n, std::size_t f) {
        return "note " + std::to_string(n) + " file " + std::to_string(f) + std::string(100, static_cast<char>('a' + n));
    }

    void open_store() {
        mfs.fail = false;
        expect(store::Store::open(mfs, "/store", store::OpenOptions{}, st).is_ok() && st != nullptr, "store open");
        if (broken) return;
        backend = std::make_unique<engine::A2StoreBusBackend>(*st);
        bus::BusOptions opts;
        opts.strict_quarantine = false;  // as the engine has it: a record that does not read is set aside
        b = std::make_unique<bus::BusEngine>(*backend, clock, scanner, sink, opts);
        host = std::make_unique<broker::BusBoardHost>(*b, *st);
        // The id an uncertain post's note has, if it was durable.
        for (int n = 1; n <= kNotes; ++n)
            if (notes[n].id.empty() && !notes[n].place.empty()) find_id(n);
    }

    // A home with two notes as the importer writes them, their files still in the store.
    void begin() {
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(work("ann"));
        fs::create_directories(work("ben"));
        dir.owner = "pat";
        dir.ai_work_root_base = (root / "work").string();
        expect(mfs.make_dir("/store").is_ok(), "make dir");
        open_store();
        expect(b->init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok && b->add_ai("ann").ok && b->add_ai("ben").ok,
               "home");
        for (int n = 1; n <= kNotes; ++n)
            for (std::size_t f = 0; f < kFiles; ++f) put(work("ann") / name(n, f), bytes(n, f));
        for (int n = 1; n <= kImported; ++n) {
            bus::BoardPostRequest req{"ann", {}, "imported", {}};
            for (std::size_t f = 0; f < kFiles; ++f) {
                const std::string t = bytes(n, f);
                req.files.push_back(bus::NoteAttachment{name(n, f), {}, t.size(), nexus::core::crypto::sha256_hex(
                    reinterpret_cast<const std::uint8_t*>(t.data()), t.size())});
            }
            const auto rc = b->board_post(req);
            expect(rc.status.ok, "import");
            notes[n].id = rc.id;
            notes[n].place = rc.id;
            expect(st->transact([&](store::Transaction& tx) {
                for (std::size_t f = 0; f < kFiles; ++f) {
                    const std::string t = bytes(n, f);
                    store::AdditiveRecordBuilder rec(store::SchemaVersion{1, 0, 1});
                    rec.add_str(rc.id).add_str(name(n, f)).add_u64(t.size()).add_str(req.files[f].sha256_hex).add_bytes(
                        store::ByteSpan(reinterpret_cast<const std::uint8_t*>(t.data()), t.size()));
                    if (auto s = tx.put("bus.board_attachment", rc.id + "/" + name(n, f), rec.finish(),
                                        store::SchemaVersion{1, 0, 1}); !s.is_ok())
                        return s;
                }
                return store::Status::ok();
            }).is_ok(), "import files");
        }
    }

    std::string note_state(const bus::BusState& s, int n) const {
        if (notes[n].id.empty()) return "none";
        for (const bus::BoardNote& x : s.board)
            if (x.id == notes[n].id) return x.taken_by.empty() ? "open" : "taken";
        for (const bus::QuarantinedRecord& q : s.quarantined)
            if (q.kind == "board" && q.key == notes[n].id) return "aside";
        return "gone";
    }
    std::string state(int n) {
        bus::BusState s;
        expect(b->snapshot_checked(s).ok, "snapshot");
        return note_state(s, n);
    }
    std::string disk_state(int n) const {
        if (notes[n].place.empty() || !fs::exists(files() / notes[n].place)) return "none";
        for (std::size_t f = 0; f < kFiles; ++f)
            if (get(files() / notes[n].place / name(n, f)) != bytes(n, f)) return "partial";
        return "whole";
    }
    bool in_store(int n) const {
        return !notes[n].id.empty() && !st->list("bus.board_attachment", notes[n].id + "/").empty();
    }

    void record(const char* op, int n, bool seen = true) {
        std::string note, disk, rec, got;
        bus::BusState s;
        if (b != nullptr) expect(b->snapshot_checked(s).ok, "snapshot");
        else seen = false;
        for (int k = 1; k <= kNotes; ++k) {
            const char* sep = k == 1 ? "" : ", ";
            std::string d = disk_state(k);
            if (seen && faulty == "disk" && !faulted && d == "whole" && records.size() > 5) {
                d = "none";
                faulted = true;
            }
            bool all = true;
            for (std::size_t f = 0; f < kFiles; ++f) all = all && get(work("ben") / name(k, f)) == bytes(k, f);
            notes[k].got = notes[k].got || all;
            note += sep + ("\"" + (seen ? note_state(s, k) : std::string("none")) + "\"");
            disk += sep + ("\"" + d + "\"");
            rec += sep + walk::boolean(seen && in_store(k));
            got += sep + walk::boolean(notes[k].got);
        }
        records.push_back(std::string("[op |-> \"") + op + "\", n |-> " + std::to_string(n) + ", seen |-> " +
                          walk::boolean(seen) + ", note |-> <<" + note + ">>, disk |-> <<" + disk + ">>, rec |-> <<" +
                          rec + ">>, got |-> <<" + got + ">>]");
    }

    // The process ends with the directories as they are now.
    void end_process() {
        const fs::path aside = root / "as-it-was";
        std::error_code ec;
        fs::remove_all(aside, ec);
        if (fs::exists(files())) fs::copy(files(), aside, fs::copy_options::recursive);
        for (Note& n : notes) n.job.reset();
        host.reset();
        b.reset();
        backend.reset();
        st.reset();
        if (fs::exists(aside)) {
            fs::remove_all(files(), ec);
            fs::rename(aside, files());
        }
        phase = "down";
    }
    // A cut is seen through a store opened again, before anything reads or settles it.
    void cut(const char* op, int n, bool seen = true) {
        end_process();
        open_store();
        if (!broken) record(op, n, seen);
        host.reset();
        b.reset();
        backend.reset();
        st.reset();
    }

    std::optional<broker::BrokerInfraResult> call(const char* ai, const std::string& json, broker::BoardFileJob& job) {
        broker::CallerContext c;
        c.ai_name = ai;
        c.owner = "pat";
        c.session_id = std::string("s-") + ai;
        broker::JsonValue args;
        std::string why, action;
        expect(broker::parse_json(json, args, why), "json");
        args.get_string("action", action);
        return broker::begin_board(c, action, args, dir, host.get(), job);
    }
    // Begins a post of note n and runs its work.
    void stage(int n, bool secret) {
        std::string json = "{\"action\":\"board post\",\"text\":\"";
        json += secret ? "token=ghp_1234567890abcdef1234567890abcdef" : "a note";
        json += "\",\"attach\":[";
        for (std::size_t f = 0; f < kFiles; ++f) json += (f == 0 ? "\"" : ",\"") + name(n, f) + "\"";
        std::vector<std::string> before;
        for (const auto& e : fs::directory_iterator(files())) before.push_back(e.path().filename().string());
        broker::BoardFileJob job;
        expect(!call("ann", json + "]}", job), "a post with files answered at once");
        if (broken) return;
        job.work(kGoOn);
        for (const auto& e : fs::directory_iterator(files())) {
            const std::string d = e.path().filename().string();
            if (std::find(before.begin(), before.end(), d) == before.end()) notes[n].place = d;
        }
        notes[n].job = std::move(job);
        notes[n].staged = true;
    }
    void clear_taker(int n) {
        for (std::size_t f = 0; f < kFiles; ++f) fs::remove(work("ben") / name(n, f));
    }
    void begin_copy(const char* action, int n) {
        broker::BoardFileJob job;
        const auto now = call("ben", std::string("{\"action\":\"") + action + "\",\"id\":\"" + notes[n].id + "\"}", job);
        if (now) std::fprintf(stderr, "%s: %s\n", action, now->text.c_str());
        expect(!now, "a take or save with files answered at once");
        notes[n].job = std::move(job);
        notes[n].staged = false;
    }

    bool step(walk::Random& rnd) {
        // At a start, one of the imported notes: only they have files in the store.
        const int n = 1 + static_cast<int>(rnd.below(phase == "starting" ? kImported : kNotes));
        Note& x = notes[n];
        if (phase == "down") {
            open_store();
            // Its record damaged while no server ran, or put back as it was.
            const std::string now = state(n);
            if (rnd.below(4) == 0 && (now == "open" || now == "aside")) {
                const std::string key = x.id;
                expect(st->transact([&](store::Transaction& tx) {
                    if (now == "aside") {
                        (void)tx.erase("bus.quarantine", "board/" + key);
                        (void)tx.erase("bus.aside_owed", "board/" + key);
                        return tx.put("bus.board", key, store::Bytes(x.record.begin(), x.record.end()));
                    }
                    store::Record rec;
                    if (!st->get_into("bus.board", key, rec)) return store::Status::failed("no record");
                    x.record.assign(rec.value.begin(), rec.value.end());
                    const std::string bad = "not a note";
                    return tx.put("bus.board", key, store::Bytes(bad.begin(), bad.end()));
                }).is_ok(), "a record set aside or put back");
                record(now == "open" ? "aside" : "revive", n);
                host.reset();
                b.reset();
                backend.reset();
                st.reset();
                return true;
            }
            phase = "starting";
            record("restart", 0);
            return true;
        }
        if (phase == "starting") {
            const unsigned r = rnd.below(8);
            const std::string id = notes[n].id;
            if (r < 2 && in_store(n) && state(n) != "aside" && disk_state(n) != "whole") {
                // Cut inside or just after put: the first file whole and the second short, or both whole.
                for (std::size_t f = 0; f < kFiles; ++f)
                    put(files() / id / name(n, f), r == 0 && f == 1 ? "cut" : bytes(n, f));
                if (r == 0) cut("movecut", n);
                else record("moveput", n), cut("cut", 0);
                return true;
            }
            // Three times in eight: this one's place on disk is a plain file, so its files cannot be moved there.
            const bool blocked = r >= 2 && r < 5 && in_store(n) && state(n) != "aside" && disk_state(n) == "none";
            if (blocked) put(files() / id, "in the way");
            for (int k = 1; k <= kNotes; ++k)
                if (in_store(k) && state(k) != "aside") {
                    if (blocked && k == n) {
                        record("movefail", k, false);
                        continue;
                    }
                    if (disk_state(k) != "whole") record("moveput", k, false);
                    record("moveerase", k, false);
                }
            std::string why;
            expect(host->open_files(files().string(), why) && why.empty() != blocked, "open_files");
            if (blocked) fs::remove(files() / id);
            phase = "up";
            record("started", 0);
            return true;
        }
        const unsigned r = rnd.below(16);
        if (r == 0) return cut("cut", 0), true;
        if (r == 1) {
            bool idle = true, some = false;
            for (int k = 1; k <= kNotes; ++k) {
                idle = idle && !notes[k].job;
                some = some || state(k) == "taken";
            }
            if (!idle || !some) return false;
            clock.advance(bus::kTakenKeptMs + 1);
            (void)b->tick();
            if (rnd.below(3) == 0) return cut("purgecut", 0), true;
            (void)host->doom_outdated();
            record("purge", 0);
            return true;
        }
        if (r == 8 || (host->files()->has_doomed() && r > 12)) {
            if (!host->files()->has_doomed()) return false;
            host->files()->remove_doomed();
            record("cleanup", 0);
            return true;
        }
        const std::string s = state(n);
        if (x.job && x.staged) {
            broker::BoardFileJob job = std::move(*x.job);
            x.job.reset();
            if (secret_[n] || r == 2) {
                if (secret_[n]) expect(!job.finish().ok, "a note with a secret was posted");
                job = {};
                secret_[n] = false;
                record("refused", n);
                return true;
            }
            if (r == 3) {
                mfs.fail = true;
                const auto a = job.finish();
                expect(a.text.find("It is not known whether") != std::string::npos, "an uncertain post was not said so");
                end_process();
                record("uncertain", n, false);
                return true;
            }
            const auto a = job.finish();
            expect(a.ok, a.text.c_str());
            const std::size_t at = a.text.find("nb-");
            x.id = a.text.substr(at, a.text.find(' ', at) - at);
            record("posted", n);
            return true;
        }
        if (x.job) {
            broker::BoardFileJob job = std::move(*x.job);
            x.job.reset();
            if (r == 4) {  // a name taken meanwhile in the taker's directory
                put(work("ben") / name(n, 1), "ben's own");
                job.work(kGoOn);
                expect(job.finish().text.find("could not be copied") != std::string::npos, "a blocked copy went on");
                clear_taker(n);
                record("copyfailed", n);
                return true;
            }
            const fs::path mine = files() / x.place, aside = root / "one";
            if (r == 5) {
                std::error_code ec;
                fs::remove_all(aside, ec);
                fs::copy(mine, aside, fs::copy_options::recursive);
            }
            job.work(kGoOn);
            if (r == 5) {
                fs::rename(aside, mine);
                job = {};
                cut("copiedcut", n);
                return true;
            }
            expect(job.finish().ok, "the copy");
            record("copied", n);
            return true;
        }
        if (s == "none") {
            // A post's directory is the walk's one for this note, so the last one is gone first.
            if (host->files()->has_doomed()) return false;
            secret_[n] = r == 6;
            stage(n, secret_[n]);
            if (broken) return false;
            if (r == 7) {
                put(files() / x.place / name(n, 1), "cut");
                secret_[n] = false;
                cut("stagecut", n);
            } else {
                record("stage", n);
            }
            return true;
        }
        if (s == "open") {
            if (in_store(n)) {
                broker::BoardFileJob job;
                const auto no = call("ben", "{\"action\":\"board take\",\"id\":\"" + x.id + "\"}", job);
                expect(no && !no->ok && no->text.find("could not move it out") != std::string::npos,
                       "a note whose files stayed in the store was taken");
                return false;
            }
            begin_copy("board take", n);
            record("take", n);
            return true;
        }
        if (s == "taken" && disk_state(n) == "whole") {
            clear_taker(n);
            begin_copy("board save", n);
            record("save", n);
            return true;
        }
        return false;
    }

    // The id an uncertain post's note has, found in the store when it is opened again.
    void find_id(int n) {
        for (const store::Record& rec : st->list("bus.board")) {
            bus::BoardNote note;
            if (!bus::decode_board_note(std::string(rec.value.begin(), rec.value.end()), note).ok) continue;
            if (!note.files.empty() && note.files.front().name == name(n, 0)) notes[n].id = note.id;
        }
    }

    std::array<bool, kNotes + 1> secret_{};
};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    Walk w;
    w.root = fs::absolute("board-files-walk-" + std::to_string(args.seed) + args.faulty);
    w.faulty = args.faulty;
    w.begin();
    if (!w.broken) w.record("init", 0);
    walk::Random rnd(args.seed);
    for (int tries = 0; !w.broken && w.records.size() <= static_cast<std::size_t>(args.steps) && tries < args.steps * 50; ++tries) {
        (void)w.step(rnd);
    }
    if (w.broken) return 1;
    std::error_code ec;
    fs::remove_all(w.root, ec);
    return walk::write(args.out, "BoardFilesTraceData", w.records, "") ? 0 : 1;
}
