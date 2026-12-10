// Model walk for CoreRecordTrace.tla: drives real core::record disk operations under record.lock on the two
// pre-allocated slots (init_survival_storage first) in a seeded walk (set_last_good, begin/commit/rollback probation,
// shun/unshun, upsert/remove held, set/take handover, slot writes torn half way as a power loss would, an additive
// minor=1 upgrade written as a newer core writes it (a whole frame in the next slot), the ballast given up and grown
// back at a start, and at the end both slots corrupted, refused, and reset by hand), writing CoreRecordTraceData.tla
// for TLC with both slots' kind and generation, as inspect_storage reads them, in every record.
// --faulty-dropheld drops held_processes during commit_probation, which CoreRecordTrace.tla must reject.
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4305)
#endif
#include "CoreRecordNextTable.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
#include "platform/internal.h"
#include "record/record.h"
#include "walk.h"

using namespace nexus::core;
namespace fs = std::filesystem;

namespace {

int build_num(const std::string& id) {
    if (id == "b1") return 1;
    if (id == "b2") return 2;
    if (id == "b3") return 3;
    return 0;
}
std::string build_id(int n) { return "b" + std::to_string(n); }
int held_num(const std::string& id) { return id == "h1" ? 1 : id == "h2" ? 2 : 0; }
std::string held_id(int n) { return "h" + std::to_string(n); }
int ho_num(const record::CoreRecord& r) { return (!r.has_handover || r.handover.empty()) ? 0 : static_cast<int>(r.handover[0]); }

std::string int_set(const std::set<int>& s) {
    std::string out;
    for (int v : s) out += (out.empty() ? "" : ", ") + std::to_string(v);
    return "{" + out + "}";
}

std::string snap(const std::string& root, const std::string& op, int arg, const std::string& forced_state = "") {
    record::CoreRecord rec;
    record::LoadInfo info;
    std::string st = forced_state;
    if (st.empty()) {
        platform::Status s = record::load(root, rec, &info, true);
        if (!s.ok()) return "";
        st = info.found ? "ok" : "missing";
    }
    record::StorageStatus storage;
    if (!record::inspect_storage(root, storage).ok()) return "";
    const std::string slots = "akind |-> \"" + storage.slot_kind[0] + "\", agen |-> " +
                              std::to_string(storage.slot_generation[0]) + ", bkind |-> \"" + storage.slot_kind[1] +
                              "\", bgen |-> " + std::to_string(storage.slot_generation[1]) + ", ballast |-> " +
                              walk::boolean(storage.ballast_size > 0) + ", ";
    std::set<int> shun, held;
    for (const auto& s : rec.shun) shun.insert(build_num(s.id));
    for (const auto& h : rec.held_processes) held.insert(held_num(h.id));
    std::string ring_seq;
    for (const auto& g : rec.good_ring) {
        const int n = build_num(g.id);
        if (n > 0) ring_seq += (ring_seq.empty() ? "" : ", ") + std::to_string(n);
    }
    return "[op |-> \"" + op + "\", arg |-> " + std::to_string(arg) + ", " + slots + "state |-> \"" + st + "\", minor |-> " +
           std::to_string(info.minor) + ", lastGood |-> " + std::to_string(build_num(rec.last_good.id)) +
           ", goodRing |-> <<" + ring_seq + ">>, shun |-> " + int_set(shun) +
           ", probActive |-> " + walk::boolean(rec.probation.active) +
           ", probCand |-> " + std::to_string(build_num(rec.probation.candidate.id)) + ", probPrev |-> " +
           std::to_string(build_num(rec.probation.previous_last_good)) + ", held |-> " + int_set(held) +
           ", handover |-> " + std::to_string(ho_num(rec)) + "]";
}

bool write_next_minor(const std::string& root, const record::CoreRecord& rec) {
    namespace next = nexuscorerecordnext;
    next::CoreRecordBuilder b;
    auto* r = b.GetRoot();
    if (!r) return false;
    auto put_s = [&](next::TableRef& slot, const std::string& s) {
        if (!s.empty()) next::TableStringEmplace(b.main, slot, s.data(), static_cast<std::int64_t>(s.size()));
    };
    auto put_b = [&](next::TableRef& slot, const std::vector<std::uint8_t>& v) {
        if (!v.empty()) {
            auto* p = next::TableBytesEmplace(b.main, slot, static_cast<std::int64_t>(v.size()));
            if (p) std::memcpy(p, v.data(), v.size());
        }
    };
    put_s(r->last_good.id, rec.last_good.id);
    put_s(r->last_good.path, rec.last_good.path);
    put_s(r->last_good.note, "additive-minor");
    for (const auto& g : rec.good_ring) {
        auto* wg = next::CoreRecordGoodRingAdd(b.main, r->good_ring);
        if (wg) { put_s(wg->id, g.id); put_s(wg->path, g.path); wg->iface_major = g.iface_major; wg->iface_minor = g.iface_minor; }
    }
    for (const auto& sh : rec.shun) {
        auto* w = next::CoreRecordShunAdd(b.main, r->shun);
        put_s(w->id, sh.id);
        put_s(w->reason, sh.reason);
        w->at_ms = sh.at_ms;
        w->count = sh.count;
        w->exit_code = 1;
    }
    r->probation.active = rec.probation.active;
    put_s(r->probation.candidate.id, rec.probation.candidate.id);
    put_s(r->probation.candidate.path, rec.probation.candidate.path);
    r->probation.started_at_ms = rec.probation.started_at_ms;
    r->probation.deadline_ms = rec.probation.deadline_ms;
    put_s(r->probation.previous_last_good, rec.probation.previous_last_good);
    for (const auto& hp : rec.held_processes) {
        auto* w = next::CoreRecordHeldProcessesAdd(b.main, r->held_processes);
        put_s(w->id, hp.id);
        put_s(w->kind, hp.kind);
        put_s(w->tag, hp.tag);
        w->pid = hp.pid;
        w->start_token = hp.start_token;
        w->generation = hp.generation;
        put_b(w->metadata, hp.metadata);
        w->restarts = 1;
    }
    r->has_handover = rec.has_handover;
    if (rec.has_handover) put_b(r->handover, rec.handover);
    r->epoch = 7;
    if (!b.Lock()) return false;
    const std::int64_t n = next::CoreRecordMeasure(b);
    if (n <= 0) return false;
    std::string buf(16 + static_cast<std::size_t>(n), '\0');
    auto* p = reinterpret_cast<std::uint8_t*>(buf.data());
    std::memcpy(p, "NXCR", 4);
    p[4] = 1; p[5] = 0; p[6] = 1; p[7] = 0;
    next::TableFixedPut32(p + 8, static_cast<std::uint32_t>(n));
    next::TableFixedPut32(p + 12, next::schema_crc32c(p, 12));
    if (next::CoreRecordSave(b, p + 16, n) != n) return false;
    // Written as a newer core writes it: a whole slot frame, the next generation, in the slot not holding the record.
    record::StorageStatus st;
    if (!record::inspect_storage(root, st).ok()) return false;
    const bool to_b = st.active_slot == 1 || (st.active_slot == 0 && st.slot_kind[0] == "corrupt");
    std::string frame(32, '\0');
    auto* h = reinterpret_cast<std::uint8_t*>(frame.data());
    std::memcpy(h, "NXRS", 4);
    next::TableFixedPut32(h + 4, 2);
    const std::uint64_t gen = st.generation + 1;
    for (int i = 0; i < 8; ++i) h[8 + i] = static_cast<std::uint8_t>((gen >> (8 * i)) & 0xffu);
    next::TableFixedPut32(h + 16, static_cast<std::uint32_t>(buf.size()));
    // Slot frame version 2's check: FNV-1a-64 over the generation, then the payload.
    std::uint64_t check = 14695981039346656037ull;
    for (int i = 0; i < 8; ++i) check = (check ^ h[8 + i]) * 1099511628211ull;
    for (unsigned char c : buf) check = (check ^ c) * 1099511628211ull;
    for (int i = 0; i < 8; ++i) h[20 + i] = static_cast<std::uint8_t>((check >> (8 * i)) & 0xffu);
    next::TableFixedPut32(h + 28, next::schema_crc32c(h, 28));
    frame += buf;
    return platform::overwrite_file_inplace(root + (to_b ? "/record.slot.b" : "/record.slot.a"), frame.data(), frame.size()).ok();
}

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    const bool dropheld = args.faulty == "dropheld";
    if (!args.faulty.empty() && !dropheld) return 2;

    const std::string root = fs::absolute("record-walk").string();
    fs::remove_all(root);
    fs::create_directories(root);
    record::SurvivalOptions survival;
    survival.slot_bytes = 64 * 1024;
    survival.ballast_bytes = 64 * 1024;
    if (!record::init_survival_storage(root, survival).ok()) return 1;

    std::vector<std::string> records;
    std::string init_rec = snap(root, "init", 0);
    if (init_rec.empty()) return 1;
    records.push_back(init_rec);

    walk::Random random(args.seed);
    int crashes = 0;
    std::int64_t clock_ms = 1000;
    bool faulted = false;

    while (static_cast<int>(records.size()) - 1 < args.steps || (dropheld && !faulted)) {
        record::CoreRecord cur;
        record::LoadInfo info;
        if (!record::load(root, cur, &info, true).ok()) return 1;

        if (dropheld && !cur.held_processes.empty() && cur.probation.active) {
            std::string before = snap(root, "commitprob", 0);
            if (before.empty()) return 1;
            records.push_back(before);
            record::CoreRecord bad = cur;
            if (!record::commit_probation(bad).ok()) return 1;
            bad.held_processes.clear();  // planted bug: drops held processes during probation commit
            if (!record::save(root, bad).ok()) return 1;
            std::string after = snap(root, "commit", 0);
            if (after.empty()) return 1;
            records.push_back(after);
            faulted = true;
            break;
        }

        // Now and then the ballast is given up (an ENOSPC elsewhere spent it), and a start grows it back.
        if (!dropheld && random.below(25) == 0) {
            bool released = false;
            if (!record::release_ballast(root, &released).ok()) return 1;
            if (released) {
                std::string rel = snap(root, "release", 0);
                if (rel.empty()) return 1;
                records.push_back(rel);
                continue;
            }
            if (!record::init_survival_storage(root, survival).ok()) return 1;
            std::string started = snap(root, "start", 0);
            if (started.empty()) return 1;
            records.push_back(started);
            continue;
        }

        // Occasionally exercise additive minor=1 upgrade on an existing valid minor=0 record.
        if (info.found && info.minor == 0 && random.below(10) == 0 && !dropheld) {
            if (!write_next_minor(root, cur)) return 1;
            record::CoreRecord reloaded;
            record::LoadInfo rinfo;
            if (!record::load(root, reloaded, &rinfo).ok() || rinfo.minor != 1 || rinfo.unknown_fields <= 0) return 1;
            std::string up = snap(root, "upgrade", 0);
            if (up.empty()) return 1;
            records.push_back(up);
            continue;
        }

        // Choose a valid state transition matching CoreRecord.tla preconditions.
        struct Op {
            std::string name;
            int arg;
        };
        std::vector<Op> choices;
        for (int b = 1; b <= 3; ++b) {
            const std::string bid = build_id(b);
            if (!cur.probation.active && !record::is_shunned(cur, bid)) choices.push_back({"setlastgood", b});
            if (!cur.probation.active && bid != cur.last_good.id && !record::is_shunned(cur, bid)) {
                choices.push_back({"beginprob", b});
            }
            if (bid != cur.last_good.id && (!cur.probation.active || bid != cur.probation.candidate.id)) {
                choices.push_back({"shun", b});
            }
            if (record::is_shunned(cur, bid)) choices.push_back({"unshun", b});
        }
        if (cur.probation.active) {
            choices.push_back({"commitprob", 0});
            choices.push_back({"rollbackprob", 0});
        } else if (!cur.good_ring.empty() || !cur.last_good.id.empty()) {
            choices.push_back({"stepbackring", 0});
        }
        for (int h = 1; h <= 2; ++h) {
            choices.push_back({"upsertheld", h});
            for (const auto& existing : cur.held_processes) {
                if (existing.id == held_id(h)) choices.push_back({"removeheld", h});
            }
        }
        choices.push_back({"sethandover", 1 + static_cast<int>(random.below(4))});
        if (ho_num(cur) != 0) choices.push_back({"takehandover", 0});

        const Op op = choices[random.below(static_cast<unsigned>(choices.size()))];
        const int stop = (!dropheld && random.below(5) == 0) ? (1 + static_cast<int>(random.below(4))) : 0;
        std::string before = snap(root, op.name, op.arg);
        if (before.empty()) return 1;
        records.push_back(before);
        record::StorageStatus before_st;
        if (!record::inspect_storage(root, before_st).ok()) return 1;
        const std::uint64_t before_gen = before_st.generation;

        clock_ms += 10;
        record::WriteOptions wopts;
        wopts.stop_after_step = stop;
        wopts.allow_minor_downgrade = info.newer_minor || info.unknown_fields > 0;
        platform::Status ws = record::update(
            root,
            [&](record::CoreRecord& rec) -> platform::Status {
                if (op.name == "setlastgood") return record::set_last_good(rec, {build_id(op.arg), "apps/b", 1, 0, 1, 1});
                if (op.name == "beginprob") return record::begin_probation(rec, {build_id(op.arg), "apps/b", 1, 0, 2, 1}, clock_ms, clock_ms + 1000);
                if (op.name == "commitprob") return record::commit_probation(rec);
                if (op.name == "rollbackprob") return record::rollback_probation(rec, "walk-rollback", clock_ms);
                if (op.name == "stepbackring") return record::step_back_good_ring(rec, "walk-stepback", clock_ms);
                if (op.name == "shun") return record::shun_build(rec, build_id(op.arg), "walk-shun", clock_ms);
                if (op.name == "unshun") return record::unshun_build(rec, build_id(op.arg));
                if (op.name == "upsertheld") return record::upsert_held(rec, {held_id(op.arg), "ai", "walk", 100, 200, 1, {}});
                if (op.name == "removeheld") return record::remove_held(rec, held_id(op.arg));
                if (op.name == "sethandover") return record::set_handover(rec, {static_cast<std::uint8_t>(op.arg)});
                std::vector<std::uint8_t> out;
                record::take_handover(rec, out);
                return {};
            },
            wopts);
        if (stop == 0 && !ws.ok()) {
            std::fprintf(stderr, "record_walk: update %s failed: %s\n", op.name.c_str(), ws.what.c_str());
            return 1;
        }
        // A write torn half way whose old tail already matched the new frame's leaves a whole frame: it landed.
        bool landed = stop == 0;
        if (stop != 0) {
            record::StorageStatus st;
            landed = record::inspect_storage(root, st).ok() && st.generation > before_gen;
            if (!landed) ++crashes;
        }
        std::string after = snap(root, landed ? "commit" : "crash", 0);
        if (after.empty()) return 1;
        records.push_back(after);
    }

    if (!dropheld) {
        // Both slots go bad from outside: refused without clobbering, then reset by hand (core reset-record).
        record::CoreRecord before;
        record::LoadInfo binfo;
        if (record::load(root, before, &binfo, true).ok() && binfo.found) {
            for (const char* slot : {"/record.slot.a", "/record.slot.b"}) {
                const std::string junk(64, 'Z');
                if (!platform::overwrite_file_inplace(root + slot, junk.data(), junk.size()).ok()) return 1;
            }
            record::CoreRecord dummy;
            if (record::load(root, dummy, nullptr, true).code != platform::Code::invalid) return 1;
            if (record::update(root, [](record::CoreRecord&) { return platform::Status{}; }).code != platform::Code::invalid) return 1;
            ++crashes;
            records.push_back(snap(root, "corrupt", 0, "corrupt"));
            std::vector<std::string> kept;
            if (!record::reset_storage(root, kept).ok() || kept.size() != 2) return 1;
            records.push_back(snap(root, "reset", 0));
            // H1: oversized (>16 MiB) corrupt slot is removed and reset_storage still leaves root readable.
            {
                const std::string big(17 * 1024 * 1024, 'Q');
                if (!platform::durable_replace(root + "/record.slot.a", big.data(), big.size()).ok()) return 1;
                if (!platform::durable_replace(root + "/record.slot.b", "bad", 3).ok()) return 1;
                ++crashes;
                records.push_back(snap(root, "corrupt", 0, "corrupt"));
                std::vector<std::string> kept2;
                if (!record::reset_storage(root, kept2).ok()) return 1;
                records.push_back(snap(root, "reset", 0));
            }
        }
    }

    const std::string bounds = "TraceBuilds == 1..3\nTraceHeldIds == 1..2\nTraceHandovers == 1..4\nTraceMaxMinor == 1\n"
                               "TraceMaxCrashes == " + std::to_string(crashes + 1) + "\n";
    return walk::write(args.out, "CoreRecordTraceData", records, bounds) ? 0 : 1;
}
