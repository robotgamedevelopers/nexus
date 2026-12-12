// Drives the real nexus::store::Journal on MemFs with a seeded random walk and writes the trace as a TLA+ module
// (JournalTraceData.tla) for models/store/JournalTrace.tla, under which TLC checks that the trace is a behaviour of
// models/store/Journal.tla.
//
//   journal_walk <seed> <steps> [--fault accept-torn | cut-too-far | no-truncate | no-sync | no-open-sync |
//                                no-fail-cut | no-keep-aside] <out.tla>
//
// The walk is a pure function of its arguments: its random numbers come from the seed (splitmix64), never from the
// clock or the OS. Each step appends a record (1 to 8 bytes of payload), syncs and acknowledges what is durable,
// compacts (a snapshot of 0 to 8 bytes), crashes at once, or arms a crash at one of the next few filesystem calls and
// then appends and syncs or compacts, so that crashes land between every pair of calls, compaction's included; or
// ends the process with no crash (MemFs::exit), or makes a batch's flush fail with an I/O error the process survives
// (MemFs::fail_sync_at: the step syncfail; the journal cuts the batch off and refuses, and the process then ends or
// crashes). A crash takes a plan drawn from the seed (MemFs::plan: each pending directory change kept or not, each
// changed file reverted, cut short or damaged); the journal is then opened again, and a crash is sometimes armed
// inside that open too. Every filesystem call the journal makes that succeeds is a record of the trace, with its file and byte count
// (a write to the log, which holds every record appended since the last sync, also with each record's length: the
// spec's AppendRec once per record, bound to the one write); so are the recovery's decision (from Journal::Observer), each crash with its plan, and each acknowledgement. Each
// record carries the size of every file in the directory after it, and the highest number acknowledged.
//
// --fault walks the journal with a test-only fault (Journal::Fault); TLC must reject its trace. --rot also damages a
// byte of the log's durable bytes now and then (the spec's Rot); a walk that meets a disk its open refuses stops there.
// --cut-fails makes the cut after each failed flush fail too (MemFs::fail_next_truncate: the step cutfail, the spec's
// TruncFail); the machine then always crashes before the journal opens again, as the journal's message asks.

#include "store/fs.h"
#include "store/journal.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

using nexus::store::Bytes;
using nexus::store::Fs;
using nexus::store::Journal;
using nexus::store::MemFs;
using nexus::store::Rng;
using nexus::store::Status;

const char* kDir = "j";

bool journal_name(const std::string& n) {
    return n == "log" || n == "snapshot" || n == "snapshot.tmp" || n == "log.new";
}
const std::uint64_t kTooBig = 1000000000;

struct Step {
    std::string op;
    std::string name;
    std::uint64_t n = 0;
    std::vector<std::uint64_t> lens;    // a write to the log: each record's length
    std::uint64_t k = 0, s = 0, cut = 0;
    std::vector<bool> keep;
    std::map<std::string, MemFs::FileFate> fates;
    std::map<std::string, std::uint64_t> sizes;
    std::uint64_t acked = 0;
};

struct Walk {
    MemFs mem;
    std::vector<Step> steps;
    std::uint64_t acked = 0;
    std::set<std::uint64_t> rec_lens;
    std::set<std::uint64_t> snap_lens;
    std::uint64_t from_snapshot = 0;    // opens that went on from the snapshot (Recovery::from_snapshot)
    bool cut_failed = false;            // the cut after a failed flush failed too, since the last crash
    std::uint64_t cutfails = 0;

    // The journal's own files: a side file (log.cut.*) is outside the spec's names, and its size is not matched.
    void push(Step st) {
        for (const auto& [name, size] : mem.sizes(kDir)) {
            if (journal_name(name))
                st.sizes[name] = size;
        }
        st.acked = acked;
        steps.push_back(std::move(st));
    }
};

// The lengths of the whole records in a write to the log, header included: a batch is several records back to back.
// Whatever is left at the end that is not a whole record is one length of its own, which the spec has no record for.
std::vector<std::uint64_t> record_lens(std::span<const std::uint8_t> d) {
    std::vector<std::uint64_t> out;
    std::uint64_t at = 0;
    while (d.size() - at >= Journal::kRecordHeader) {
        std::uint64_t len = Journal::kRecordHeader + nexus::store::get_u32(d.data() + at);
        if (len > d.size() - at) {
            break;
        }
        out.push_back(len);
        at += len;
    }
    if (at < d.size()) {
        out.push_back(d.size() - at);
    }
    return out;
}

// The filesystem the journal sees: MemFs, with every successful mutating call recorded as a step.
class RecordingFs : public Fs {
public:
    explicit RecordingFs(Walk& w) : w_(w) {}
    Status open_append(const std::string& p, std::unique_ptr<nexus::store::AppendFile>& out) override {
        std::unique_ptr<nexus::store::AppendFile> inner;
        Status s = w_.mem.open_append(p, inner);
        out.reset();
        if (s.is_ok()) {
            out = std::make_unique<Recording>(*this, p, std::move(inner));
        }
        return s;
    }
    // Not the journal's: the store takes its lock (Store::open) before the journal opens.
    Status lock(const std::string& p, nexus::store::LockMode m, std::unique_ptr<nexus::store::FileLock>& o) override {
        return w_.mem.lock(p, m, o);
    }
    Status make_dir(const std::string& d) override { return w_.mem.make_dir(d); }
    Status list(const std::string& d, std::vector<std::string>& n) override { return w_.mem.list(d, n); }
    Status size(const std::string& p, std::uint64_t& o) override { return w_.mem.size(p, o); }
    Status read(const std::string& p, std::uint64_t off, std::uint64_t n, Bytes& o) override {
        return w_.mem.read(p, off, n, o);
    }
    Status create(const std::string& p) override { return note(w_.mem.create(p), "create", p, 0); }
    Status append(const std::string& p, std::span<const std::uint8_t> d) override {
        Status s = w_.mem.append(p, d);
        std::vector<std::uint64_t> lens;
        if (nexus::store::name_of(p) == "log") {
            lens = record_lens(d);
        }
        if (s.is_ok()) {
            if (nexus::store::name_of(p) == "log") {
                w_.rec_lens.insert(lens.begin(), lens.end());
            } else {
                w_.snap_lens.insert(d.size());
            }
        }
        return note(s, "append", p, d.size(), lens);
    }
    // A truncate: a step when it succeeds; one that fails with an I/O error the process survives (the cut after a
    // failed flush, MemFs::fail_next_truncate) is the step cutfail, the spec's TruncFail.
    Status truncate(const std::string& p, std::uint64_t n) override {
        Status s = w_.mem.truncate(p, n);
        if (!s.is_ok() && !w_.mem.crashed()) {
            Step st;
            st.op = "cutfail";
            st.name = nexus::store::name_of(p);
            w_.push(std::move(st));
            w_.cut_failed = true;
            ++w_.cutfails;
            return s;
        }
        return note(s, "truncate", p, n);
    }
    Status sync(const std::string& p) override { return note_sync(w_.mem.sync(p), p); }
    Status sync_dir(const std::string& d) override { return note(w_.mem.sync_dir(d), "syncdir", d + "/.", 0); }
    Status rename(const std::string& f, const std::string& t) override { return note(w_.mem.rename(f, t), "rename", f, 0); }
    Status remove(const std::string& p) override { return note(w_.mem.remove(p), "remove", p, 0); }
    // The side file open keeps the cut bytes in before it cuts (KeepAside): one step, as Fs::write_new makes it whole
    // (create, write, sync) under a name outside the spec's.
    Status write_new(const std::string& p, std::span<const std::uint8_t> d) override {
        return note(w_.mem.write_new(p, d), "aside", p, d.size());
    }
    Status private_dir(const std::string& d) override { return w_.mem.private_dir(d); }

private:
    // The log, open: one write of a batch is one step with each record's length (the spec's AppendRec, once per
    // record), and its flush is a sync of the log.
    class Recording : public nexus::store::AppendFile {
    public:
        Recording(RecordingFs& fs, std::string path, std::unique_ptr<nexus::store::AppendFile> inner)
            : fs_(fs), path_(std::move(path)), inner_(std::move(inner)) {}
        Status append(std::span<const std::uint8_t> d) override {
            Status s = inner_->append(d);
            std::vector<std::uint64_t> lens = record_lens(d);
            if (s.is_ok()) {
                fs_.w_.rec_lens.insert(lens.begin(), lens.end());
            }
            return fs_.note(s, "append", path_, d.size(), lens);
        }
        Status sync() override { return fs_.note_sync(inner_->sync(), path_); }

    private:
        RecordingFs& fs_;
        std::string path_;
        std::unique_ptr<nexus::store::AppendFile> inner_;
    };

    // A sync: a step when it succeeds; one that fails with an I/O error the process survives (MemFs::fail_sync_at, not
    // a crash) is the step syncfail, the spec's SyncFail.
    Status note_sync(Status s, const std::string& path) {
        if (!s.is_ok() && !w_.mem.crashed()) {
            Step st;
            st.op = "syncfail";
            st.name = nexus::store::name_of(path);
            w_.push(std::move(st));
            return s;
        }
        return note(s, "sync", path, 0);
    }
    Status note(Status s, const char* op, const std::string& path, std::uint64_t n,
                std::vector<std::uint64_t> lens = {}) {
        if (s.is_ok()) {
            Step st;
            st.op = op;
            st.name = nexus::store::name_of(path);
            if (st.name == ".")
                st.name = "";
            st.n = n;
            st.lens = std::move(lens);
            w_.push(std::move(st));
        }
        return s;
    }
    Walk& w_;
};

class Recorder : public Journal::Observer {
public:
    explicit Recorder(Walk& w) : w_(w) {}
    void recovered(std::uint64_t k, std::uint64_t s, std::uint64_t cut) override {
        Step st;
        st.op = "recover";
        // TLC's integers stop at 2^31 - 1; a faulty journal can report a record number read from damaged bytes. Any
        // number past the walk's reach is written as kTooBig, which the spec never decides either.
        st.k = std::min<std::uint64_t>(k, kTooBig);
        st.s = s;
        st.cut = cut;
        w_.push(std::move(st));
    }

private:
    Walk& w_;
};

Bytes payload(Rng& rng, std::uint64_t lo, std::uint64_t hi) {
    Bytes b(std::size_t(lo + rng.below(hi - lo + 1)));
    for (auto& c : b)
        c = std::uint8_t(rng.below(256));
    return b;
}

void crash(Walk& w, Rng& rng) {
    w.cut_failed = false;
    MemFs::CrashPlan plan = w.mem.plan(rng);
    Step st;
    st.op = "crash";
    // The pending directory changes the spec has: those on its own names (a side file's create is not one).
    const std::vector<MemFs::DirOp>& ops = w.mem.pending(kDir);
    const std::vector<bool>& keep = plan.dir_keep[kDir];
    for (std::size_t i = 0; i < keep.size() && i < ops.size(); ++i) {
        if (journal_name(ops[i].from) || journal_name(ops[i].to))
            st.keep.push_back(keep[i]);
    }
    std::string prefix = std::string(kDir) + "/";
    for (const auto& [path, fate] : plan.files) {
        if (path.compare(0, prefix.size(), prefix) == 0 && journal_name(path.substr(prefix.size())))
            st.fates[path.substr(prefix.size())] = fate;
    }
    w.mem.crash(plan);
    w.push(std::move(st));
}

// Opens the journal after a crash, crashing again inside open now and then, until it opens.
bool reopen(Walk& w, Journal& j, Rng& rng) {
    for (int tries = 0; tries < 100; ++tries) {
        if (rng.below(4) == 0)
            w.mem.fail_at(1 + rng.below(4));
        Journal::Recovery rec;
        Status s = j.open(rec);
        w.mem.fail_at(0);
        if (s.is_ok())
        {
            if (rec.from_snapshot)
                ++w.from_snapshot;
            return true;
        }
        if (!w.mem.crashed()) {
            std::fprintf(stderr, "journal_walk: open refused the disk: %s\n", s.message().c_str());
            return false;
        }
        crash(w, rng);
    }
    std::fprintf(stderr, "journal_walk: open did not succeed in 100 tries\n");
    return false;
}

// The process ends with no crash (MemFs::exit): every file stays as it is, synced or not.
void exit_process(Walk& w) {
    w.mem.exit();
    Step st;
    st.op = "exit";
    w.push(std::move(st));
}

void ack(Walk& w, Journal& j) {
    if (j.durable_seq() > w.acked) {
        w.acked = j.durable_seq();
        Step st;
        st.op = "ack";
        st.n = w.acked;
        w.push(std::move(st));
    }
}

std::string fmt_fn(const std::map<std::string, std::uint64_t>& m) {
    if (m.empty())
        return "<<>>";
    std::ostringstream o;
    bool first = true;
    for (const auto& [k, v] : m) {
        o << (first ? "" : " @@ ") << "(\"" << k << "\" :> " << v << ")";
        first = false;
    }
    return o.str();
}

std::string fmt_set(const std::set<std::uint64_t>& s) {
    std::ostringstream o;
    o << "{";
    bool first = true;
    for (std::uint64_t v : s) {
        o << (first ? "" : ", ") << v;
        first = false;
    }
    o << "}";
    return o.str();
}

std::string fmt_step(const Step& st) {
    std::ostringstream o;
    o << "[op |-> \"" << st.op << "\", name |-> \"" << st.name << "\", n |-> " << st.n << ", lens |-> <<";
    for (std::size_t i = 0; i < st.lens.size(); ++i) {
        o << (i ? ", " : "") << st.lens[i];
    }
    o << ">>, k |-> " << st.k
      << ", s |-> " << st.s << ", cut |-> " << st.cut << ", keep |-> <<";
    for (std::size_t i = 0; i < st.keep.size(); ++i)
        o << (i ? ", " : "") << (st.keep[i] ? "TRUE" : "FALSE");
    o << ">>, fates |-> ";
    if (st.fates.empty()) {
        o << "<<>>";
    } else {
        bool first = true;
        for (const auto& [name, f] : st.fates) {
            o << (first ? "" : " @@ ") << "(\"" << name << "\" :> [revert |-> " << (f.revert ? "TRUE" : "FALSE")
              << ", keep |-> " << f.keep << ", bf |-> " << f.bad_from << ", bt |-> " << f.bad_to << "])";
            first = false;
        }
    }
    o << ", sizes |-> " << fmt_fn(st.sizes) << ", acked |-> " << st.acked << "]";
    return o.str();
}

// The layout refinement of Journal's AppendRec and Recover. One write contains two records,
// only the second sealed. Replay each possible prefix of that record, then each one-byte fault.
// Also exercise the old opaque layout so a new reader cannot require the trailer.
int layout_walk(const char* path, Journal::Fault fault) {
    std::ofstream out(path);
    out << "---- MODULE JournalTraceData ----\nTrace == <<\n";
    bool first = true;
    for (const bool framed : {false, true}) {
        const auto kind = framed ? Journal::Payload::Framed : Journal::Payload::Opaque;
        MemFs fs;
        Journal j(fs, kDir);
        Journal::Recovery r;
        if (!j.open(r).is_ok() || !j.append(Bytes(3, 1), kind).is_ok() ||
            !j.append(Bytes(5, 2), kind).is_ok() || !j.sync().is_ok())
            return 1;
        const Bytes log = fs.data("j/log");
        const auto lens = record_lens(log);
        if (lens.size() != 2)
            return 1;
        for (std::uint64_t i = 0; i <= 2 * lens[1]; ++i) {
            const auto keep = std::min(i, lens[1]);
            const auto bad = i - keep;
            MemFs copy(fs);
            if (!copy.truncate("j/log", lens[0] + keep).is_ok())
                return 1;
            if (bad)
                copy.corrupt("j/log", lens[0] + bad - 1);
            Journal opened(copy, kDir, fault);
            if (!opened.open(r).is_ok())
                return 1;
            if (!first) out << ",\n";
            first = false;
            out << "[framed |-> " << (framed ? "TRUE" : "FALSE")
                << ", prior |-> " << lens[0] << ", size |-> " << lens[1] << ", kept |-> " << keep
                << ", bad |-> " << bad << ", replay |-> " << r.records.size()
                << ", cut |-> " << r.cut_bytes << ", damaged |-> " << (r.damaged_end ? "TRUE" : "FALSE")
                << ", saved |-> " << (r.aside.empty() ? 0 : copy.durable("j/" + r.aside).size()) << "]";
        }
    }
    out << "\n>>\n====\n";
    out.close();
    return out ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::strcmp(argv[1], "--layout") == 0)
        return layout_walk(argv[2], Journal::Fault::None);
    if (argc == 5 && std::strcmp(argv[1], "--layout") == 0 && std::strcmp(argv[2], "--fault") == 0 &&
        std::strcmp(argv[3], "ignore-batch-end") == 0)
        return layout_walk(argv[4], Journal::Fault::IgnoreBatchEnd);
    const char* usage = "usage: journal_walk <seed> <steps> [--framed] [--rot] [--cut-fails] [--fault accept-torn|cut-too-far|no-truncate|"
                        "no-sync|no-open-sync|no-fail-cut|no-keep-aside|refuse-covered] <out.tla>\n";
    if (argc < 4) {
        std::fprintf(stderr, "%s", usage);
        return 2;
    }
    std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    std::uint64_t count = std::strtoull(argv[2], nullptr, 10);
    Journal::Fault fault = Journal::Fault::None;
    bool rot = false, cut_fails = false;
    Journal::Payload mode = Journal::Payload::Opaque;
    for (int a = 3; a < argc - 1; ++a) {
        if (std::strcmp(argv[a], "--framed") == 0) {
            mode = Journal::Payload::Framed;
            continue;
        }
        if (std::strcmp(argv[a], "--rot") == 0) {
            rot = true;
            continue;
        }
        if (std::strcmp(argv[a], "--cut-fails") == 0) {
            cut_fails = true;
            continue;
        }
        if (std::strcmp(argv[a], "--fault") != 0 || a + 1 >= argc - 1) {
            std::fprintf(stderr, "journal_walk: unexpected %s\n%s", argv[a], usage);
            return 2;
        }
        std::string f = argv[++a];
        if (f == "accept-torn")
            fault = Journal::Fault::AcceptTorn;
        else if (f == "cut-too-far")
            fault = Journal::Fault::CutTooFar;
        else if (f == "no-truncate")
            fault = Journal::Fault::NoTruncate;
        else if (f == "no-sync")
            fault = Journal::Fault::NoSync;
        else if (f == "no-open-sync")
            fault = Journal::Fault::NoOpenSync;
        else if (f == "no-fail-cut")
            fault = Journal::Fault::NoFailCut;
        else if (f == "no-keep-aside")
            fault = Journal::Fault::NoKeepAside;
        else if (f == "refuse-covered")
            fault = Journal::Fault::RefuseCovered;
        else {
            std::fprintf(stderr, "journal_walk: unknown fault %s\n", f.c_str());
            return 2;
        }
    }
    const char* out_path = argv[argc - 1];

    Walk w;
    RecordingFs fs(w);
    Recorder obs(w);
    Journal j(fs, kDir, fault, &obs);
    Rng rng(seed);
    Journal::Recovery rec;
    if (!j.open(rec).is_ok()) {
        std::fprintf(stderr, "journal_walk: the first open failed\n");
        return 1;
    }
    w.steps.clear();
    w.rec_lens.clear();
    Step init;
    init.op = "init";
    w.push(init);

    // A faulty journal can leave a disk its own open refuses (a gap, a log behind its snapshot): the walk stops there
    // and the trace so far, which holds the faulty step, goes to TLC.
    bool stopped = false;
    std::uint64_t rots = 0, crashes = 0, exits = 0, syncfails = 0, asides = 0, compactions = 0, torn = 0, longest = 0;
    for (std::uint64_t i = 0; i < count; ++i) {
        // --rot: now and then one byte the log holds durably is damaged (a bad sector, a badly restored file;
        // MemFs::rot), the spec's Rot. The next open finds it.
        if (rot && rng.below(16) == 0 && !w.mem.durable(std::string(kDir) + "/log").empty()) {
            const std::uint64_t off = rng.below(w.mem.durable(std::string(kDir) + "/log").size());
            w.mem.rot(std::string(kDir) + "/log", off);
            Step st;
            st.op = "rot";
            st.n = off + 1;
            w.push(std::move(st));
            ++rots;
        }
        std::uint64_t r = rng.below(100);
        bool armed = false;
        if (r >= 88) {
            armed = true;
            r = rng.below(2) == 0 ? 0 : 70;
            // An append and sync is two calls (the batch's write, its flush): the crash lands on one of them, so that
            // a written batch is often torn by the crash before its flush. A compaction is up to nine. Now and then
            // the flush fails with an I/O error instead, and the process goes on.
            if (r == 0 && rng.below(3) == 0) {
                w.mem.fail_sync_at(2);
                w.mem.fail_next_truncate(cut_fails);
            } else {
                w.mem.fail_at(1 + rng.below(r == 0 ? 2 : 9));
            }
        } else if (r >= 84) {
            // The process ends with no crash, with whatever it wrote and never synced still readable.
            exit_process(w);
            ++exits;
            if (!reopen(w, j, rng)) {
                if (fault == Journal::Fault::None && !rot)
                    return 1;
                stopped = true;
                break;
            }
            continue;
        }
        if (r < 50) {
            j.append(payload(rng, 1, 8), mode);
            if (armed && j.sync().is_ok())
                ack(w, j);
        } else if (r < 70) {
            if (j.sync().is_ok())
                ack(w, j);
        } else if (r < 78) {
            if (j.compact(payload(rng, 0, 8)).is_ok())
                ++compactions;
        } else {
            crash(w, rng);
            ++crashes;
            if (!reopen(w, j, rng)) {
                if (fault == Journal::Fault::None && !rot)
                    return 1;
                stopped = true;
                break;
            }
            continue;
        }
        w.mem.fail_at(0);
        w.mem.fail_sync_at(0);
        w.mem.fail_next_truncate(false);
        if (!w.mem.crashed() && j.failed() && !w.cut_failed && rng.below(2) == 0) {
            // A failed flush: the journal refuses from here on, and the process ends with no crash.
            exit_process(w);
            ++exits;
            if (!reopen(w, j, rng)) {
                if (fault == Journal::Fault::None && !rot)
                    return 1;
                stopped = true;
                break;
            }
        } else if (w.mem.crashed() || j.failed()) {
            crash(w, rng);
            ++crashes;
            if (!reopen(w, j, rng)) {
                if (fault == Journal::Fault::None && !rot)
                    return 1;
                stopped = true;
                break;
            }
        }
        longest = std::max<std::uint64_t>(longest, j.log_bytes());
    }
    for (const Step& st : w.steps) {
        if (st.op == "recover" && st.cut < st.sizes.at("log"))
            ++torn;
        if (st.op == "syncfail")
            ++syncfails;
        if (st.op == "aside")
            ++asides;
    }

    std::ofstream out(out_path);
    out << "---------------------------- MODULE JournalTraceData ----------------------------\n";
    out << "\\* Written by tests/store/journal_walk " << seed << " " << count << " (fault " << int(fault) << ").\n";
    out << "EXTENDS TLC\n";
    out << "TraceRecLens == " << fmt_set(w.rec_lens) << "\n";
    out << "TraceSnapLens == " << fmt_set(w.snap_lens) << "\n";
    out << "Trace == <<\n";
    for (std::size_t i = 0; i < w.steps.size(); ++i)
        out << "    " << fmt_step(w.steps[i]) << (i + 1 < w.steps.size() ? ",\n" : "\n");
    out << ">>\n";
    out << "=============================================================================\n";
    out.close();
    if (!out) {
        std::fprintf(stderr, "journal_walk: could not write %s\n", out_path);
        return 1;
    }
    std::printf("journal_walk: %zu trace steps, %llu rots, %llu opened from the snapshot, %llu crashes, %llu exits, "
                "%llu failed syncs, %llu failed cuts, %llu torn tails cut, %llu kept aside, %llu compactions, "
                "last record %llu, longest log %llu bytes%s\n",
                w.steps.size(), (unsigned long long)rots, (unsigned long long)w.from_snapshot,
                (unsigned long long)crashes, (unsigned long long)exits, (unsigned long long)syncfails,
                (unsigned long long)w.cutfails,
                (unsigned long long)torn, (unsigned long long)asides,
                (unsigned long long)compactions, (unsigned long long)j.last_seq(), (unsigned long long)longest,
                stopped ? "; stopped where the journal refused its own disk" : "");
    return 0;
}
