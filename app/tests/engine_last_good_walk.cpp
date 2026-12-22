// Trace walk binding app/engine/models/EngineLastGood.tla to the real LastGoodBundle (roadmap 3.4): a real
// StarlarkHost compiling a real game tree in this walk's working directory, and a real A2 store on the crash-simulating
// MemFs. After every step it records the code's own state: the tree on disk, the kept record read back from the store
// (its sources and its hash, each named by the tree it is of), what is live (asked of the live bundle itself), where it
// came from (the tree on disk, the kept bundle, or the walk's own packaged floor), the pending candidate, and what boot
// told.
//
//   app_engine_last_good_walk SEED STEPS OUT.tla [--faulty-no-fallback | --faulty-no-packaged | --faulty-early-keep]
//
// The faults are the model's reversed witnesses made real (LastGoodFaults): TLC must refuse their traces.
#include "app/engine/last_good_bundle.h"
#include "app/store/fs.h"
#include "app/store/store.h"
#include "walk.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace engine = nexus::app::engine;
namespace store = nexus::app::store;
namespace starlark = nexus::starlark;
namespace fs = std::filesystem;

namespace {

const char* const kNone = "none";

// The packaged floor of this walk: a tree of its own whose bundle_id() answers 9 ("p" in the model).
std::vector<starlark::ModuleSource> walk_packaged() {
    return {{"scripts/tools/ping.star",
             "def bundle_id():\n    return 9\n\ndef test_bundle_id():\n    if bundle_id() != 9:\n"
             "        fail(\"self-check\")\n"}};
}

struct Server {
    explicit Server(engine::LastGoodFaults faults) : last_good(faults, &walk_packaged) {}
    starlark::CapabilityHost caps;
    starlark::StarlarkHost host{caps};
    engine::LastGoodBundle last_good;
};

class Walk {
public:
    Walk(const walk::Args& args, engine::LastGoodFaults faults)
        : rng_(args.seed), faults_(faults), root_(fs::current_path() / "tree") {}

    bool start() {
        std::error_code ec;
        fs::remove_all(root_, ec);
        if (!edit_to("g1")) return false;
        if (!store::Store::open(mem_, "store", store::OpenOptions{}, store_).is_ok()) {
            std::fprintf(stderr, "engine_last_good_walk: store open failed\n");
            return false;
        }
        emit("start");
        return true;
    }

    // The tree on disk becomes t: g1 and g2 are good (bundle_id() answers 1 or 2, and their self-check passes); b is
    // refused, as a syntax error or as a self-check that fails, chosen at random.
    bool edit_to(const std::string& t) {
        std::string text;
        if (t == "g1" || t == "g2") {
            const std::string id = t == "g1" ? "1" : "2";
            text = "def bundle_id():\n    return " + id + "\n\ndef test_bundle_id():\n    if bundle_id() != " + id +
                   ":\n        fail(\"self-check\")\n";
        } else if (rng_.below(2) == 0) {
            text = "def bundle_id(:\n";
        } else {
            text = "def bundle_id():\n    return 3\n\ndef test_bundle_id():\n    fail(\"this self-check fails\")\n";
        }
        const fs::path p = root_ / "scripts" / "tools" / "ping.star";
        std::error_code ec;
        fs::create_directories(p.parent_path(), ec);
        {
            std::ofstream out(p, std::ios::binary | std::ios::trunc);
            out << text;
            if (!out.good()) {
                std::fprintf(stderr, "engine_last_good_walk: cannot write %s\n", p.string().c_str());
                return false;
            }
        }
        // Move the mtime on without sleeping, so the stat-only fast path sees every edit on a coarse clock.
        const auto now = fs::last_write_time(p, ec);
        if (!ec) fs::last_write_time(p, now + std::chrono::seconds(++mtime_step_ * 2), ec);
        disk_ = t;
        return true;
    }

    bool step() {
        // A fixed start that reaches every fault, then seeded choices.
        static const char* const kPrefix[] = {"boot",  "open_ok", "keep",    "crash", "edit:b",
                                              "boot",  "open_ok", "crash",   "upgrade", "boot"};
        if (prefix_ < sizeof(kPrefix) / sizeof(kPrefix[0])) {
            std::string op = kPrefix[prefix_++];
            if (faults_.keep_before_open && op == "open_ok" && srv_ && srv_->last_good.has_pending()) {
                --prefix_;
                op = "keep";
            }
            return run(op);
        }
        std::vector<std::string> enabled;
        for (const char* t : {"g1", "g2", "b"}) {
            if (disk_ != t) enabled.push_back(std::string("edit:") + t);
        }
        const bool booted = srv_ != nullptr;
        const bool opened = booted && srv_->last_good.is_opened();
        if (!booted) enabled.push_back("boot");
        if (!booted && kept_compiles_now()) enabled.push_back("upgrade");
        if (booted && !opened) enabled.push_back("open_ok");
        if (opened && srv_->last_good.has_pending() && !store_failed_) {
            enabled.push_back("keep");
            enabled.push_back("keep_fails");
        }
        if (opened && !store_failed_) enabled.push_back("reload");
        if (booted) enabled.push_back("crash");
        // A failed store write fails the store until it is opened again: the crash comes next.
        if (store_failed_) enabled.assign(1, "crash");
        return run(enabled[rng_.below(static_cast<unsigned>(enabled.size()))]);
    }

    std::size_t records() const { return records_.size(); }
    const std::vector<std::string>& trace() const { return records_; }

private:
    bool run(const std::string& op) {
        if (op.rfind("edit:", 0) == 0) {
            if (!edit_to(op.substr(5))) return false;
            emit("edit");
        } else if (op == "boot") {
            srv_ = std::make_unique<Server>(faults_);
            (void)srv_->last_good.boot(srv_->host, *store_, root_.string());
            note_live_from_disk();
            emit("boot");
        } else if (op == "upgrade") {
            if (!upgrade()) return false;
            emit("upgrade");
        } else if (op == "open_ok") {
            srv_->last_good.opened();
            emit("open_ok");
        } else if (op == "keep") {
            if (!srv_->last_good.keep(*store_).is_ok()) {
                std::fprintf(stderr, "engine_last_good_walk: keep failed with no fault injected\n");
                return false;
            }
            emit("keep");
        } else if (op == "keep_fails") {
            if (rng_.below(2) == 0) {
                mem_.fail_next_write(1);
            } else {
                mem_.fail_next_sync(1);
            }
            if (srv_->last_good.keep(*store_).is_ok()) {
                std::fprintf(stderr, "engine_last_good_walk: keep succeeded through an injected fault\n");
                return false;
            }
            store_failed_ = true;
            emit("keep_fails");
        } else if (op == "reload") {
            bool changed = false;
            std::vector<starlark::ModuleSource> went_live;
            const auto rep = srv_->host.reload_game_tree_if_changed(root_.string(), &changed, std::nullopt, &went_live);
            if (rep.ok && changed) {
                if (!srv_->last_good.reloaded(std::move(went_live))) {
                    std::fprintf(stderr, "engine_last_good_walk: reloaded() refused on an open server\n");
                    return false;
                }
                note_live_from_disk();
                emit("reload");
            } else if (!rep.ok) {
                emit("reload_refused");
            }
            // ok and unchanged: the code did nothing, and there is nothing to record.
        } else if (op == "crash") {
            srv_.reset();
            (void)store_->close();
            store_.reset();
            store::MemFs::CrashPlan plan;
            plan.tail_fate = rng_.below(2) == 0 ? store::MemFs::TailFate::Revert
                                                : store::MemFs::TailFate::KeepTornPrefix;
            plan.keep_unsynced_bytes = rng_.below(512);
            mem_.clear_faults();
            mem_.crash(plan);
            store_failed_ = false;
            if (!store::Store::open(mem_, "store", store::OpenOptions{}, store_).is_ok()) {
                std::fprintf(stderr, "engine_last_good_walk: store reopen after a crash failed\n");
                return false;
            }
            emit("crash");
        }
        return true;
    }

    // Whether the kept record is whole and this build compiles it (not one an upgrade made it refuse).
    bool kept_compiles_now() const {
        const auto record = store_->get(engine::kLastGoodKind, engine::kLastGoodKey);
        if (!record) return false;
        engine::KeptBundle kept;
        std::string why;
        return engine::decode_kept_bundle(record->value, kept, why) && refused_.count(kept.sha256) == 0;
    }

    // An upgrade while the server is down: the kept record stays whole (same root, a hash of its own body), but this
    // build no longer compiles it. Made real by rewriting its modules into ones the compiler refuses; the new hash is
    // named by the tree the record was kept from.
    bool upgrade() {
        const auto record = store_->get(engine::kLastGoodKind, engine::kLastGoodKey);
        engine::KeptBundle kept;
        std::string why;
        if (!record || !engine::decode_kept_bundle(record->value, kept, why)) {
            std::fprintf(stderr, "engine_last_good_walk: no whole kept record to upgrade past\n");
            return false;
        }
        const std::string name = name_of(kept.sha256);
        for (auto& m : kept.modules) m.source += "\ndef refused_by_this_build(:\n";
        const std::string sha = engine::modules_sha256(kept.modules);
        names_[sha] = name;
        refused_.insert(sha);
        const store::Bytes value = engine::encode_kept_bundle(kept.root, kept.modules);
        if (!store_->transact([&](store::Transaction& tx) {
                return tx.put(engine::kLastGoodKind, engine::kLastGoodKey, value);
            }).is_ok()) {
            std::fprintf(stderr, "engine_last_good_walk: the upgrade's store write failed\n");
            return false;
        }
        return true;
    }

    // Name every bundle that goes live from disk by the tree it is, so the kept record can be named by its hash.
    void note_live_from_disk() {
        if (srv_->last_good.source() == engine::BundleSource::Disk) names_[srv_->last_good.live_sha256()] = disk_;
    }

    std::string name_of(const std::string& sha) const {
        const auto it = names_.find(sha);
        return it == names_.end() ? std::string("unknown") : it->second;
    }

    std::string live() const {
        if (!srv_ || !srv_->host.has_live()) return kNone;
        const auto r = srv_->host.call("scripts/tools/ping.star", "bundle_id", "[]");
        if (!r.ok) return "unknown";
        if (r.result_json == "1") return "g1";
        if (r.result_json == "2") return "g2";
        if (r.result_json == "9") return "p";
        return "b";
    }

    void emit(const char* op) {
        std::string kept_src = kNone;
        std::string kept_sum = kNone;
        bool kept_compiles = true;
        if (const auto record = store_->get(engine::kLastGoodKind, engine::kLastGoodKey)) {
            engine::KeptBundle kept;
            std::string why;
            if (engine::decode_kept_bundle(record->value, kept, why)) {
                // A whole record: its sources are the tree its hash names.
                kept_src = kept_sum = name_of(kept.sha256);
                kept_compiles = refused_.count(kept.sha256) == 0;
            } else {
                // A torn or damaged record: not a state of the model, so TLC refuses the trace.
                kept_src = "torn";
            }
        }
        std::string source = "none";
        std::string told = "nothing";
        std::string pending = kNone;
        bool booted = false;
        bool opened = false;
        if (srv_) {
            booted = srv_->last_good.booted();
            opened = srv_->last_good.is_opened();
            source = engine::bundle_source_name(srv_->last_good.source());
            told = engine::boot_told_name(srv_->last_good.told());
            if (srv_->last_good.has_pending()) pending = name_of(srv_->last_good.pending_sha256());
        }
        records_.push_back(std::string("[op |-> \"") + op + "\", disk |-> \"" + disk_ + "\", keptSrc |-> \"" +
                           kept_src + "\", keptSum |-> \"" + kept_sum + "\", booted |-> " + walk::boolean(booted) +
                           ", opened |-> " + walk::boolean(opened) + ", source |-> \"" + source + "\", live |-> \"" +
                           live() + "\", pending |-> \"" + pending + "\", told |-> \"" + told +
                           "\", keptCompiles |-> " + walk::boolean(kept_compiles) + "]");
    }

    walk::Random rng_;
    const engine::LastGoodFaults faults_;
    const fs::path root_;
    store::MemFs mem_;
    std::unique_ptr<store::Store> store_;
    std::unique_ptr<Server> srv_;
    std::map<std::string, std::string> names_;
    std::set<std::string> refused_;
    std::string disk_ = "g1";
    std::vector<std::string> records_;
    std::size_t prefix_ = 0;
    int mtime_step_ = 0;
    bool store_failed_ = false;
};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    engine::LastGoodFaults faults;
    if (args.faulty == "no-fallback") {
        faults.no_fallback = true;
    } else if (args.faulty == "no-packaged") {
        faults.no_packaged = true;
    } else if (args.faulty == "early-keep") {
        faults.keep_before_open = true;
    } else if (!args.faulty.empty()) {
        std::fprintf(stderr, "engine_last_good_walk: unknown fault %s\n", args.faulty.c_str());
        return 2;
    }
    Walk w(args, faults);
    if (!w.start()) return 1;
    // A seeded walk stops on its own: each step either records one state or is an unchanged reload, which the next
    // step's choice moves on from; the bound keeps a walk that stops recording from running for ever.
    const std::size_t want = static_cast<std::size_t>(args.steps) + 1;
    for (std::size_t tries = 0; w.records() < want && tries < want * 20; ++tries) {
        if (!w.step()) return 1;
    }
    return walk::write(args.out, "EngineLastGoodTraceData", w.trace(), "") ? 0 : 1;
}
