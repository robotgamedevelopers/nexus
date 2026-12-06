#include "fs.h"
#include "store.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::store;

#define DST_CHECK(cond, msg)                                                                        \
    do {                                                                                            \
        if (!(cond)) {                                                                              \
            std::fprintf(stderr, "DST_CHECK FAILED: %s (%s:%d)\n", (msg), __FILE__, __LINE__);    \
            std::abort();                                                                           \
        }                                                                                           \
    } while (0)

struct OracleRecord {
    std::uint64_t version = 0;
    Bytes value;
};

using OracleMap = std::map<std::pair<std::string, std::string>, OracleRecord>;

void verify_against_oracle(const Store& s, const OracleMap& oracle, std::uint64_t expected_seq) {
    DST_CHECK(s.seq() == expected_seq, "store seq matches oracle seq");
    static constexpr const char* kKinds[] = {"cfg", "session", "bus"};
    static constexpr const char* kKeys[] = {"k0", "k1", "k2", "k3", "k4", "k5"};
    Record rec_buf;
    Bytes val_buf;
    for (const char* kind : kKinds) {
        for (const char* key : kKeys) {
            const auto oit = oracle.find({kind, key});
            const auto got = s.get(kind, key);
            const bool got_into = s.get_into(kind, key, rec_buf);
            std::uint64_t ver_bytes = 0;
            const bool got_bytes = s.try_get_bytes(kind, key, val_buf, &ver_bytes);

            if (oit == oracle.end()) {
                DST_CHECK(!got.has_value(), "absent record should return nullopt");
                DST_CHECK(!got_into, "absent record get_into returns false");
                DST_CHECK(!got_bytes, "absent record try_get_bytes returns false");
            } else {
                DST_CHECK(got.has_value(), "present record missing");
                DST_CHECK(got_into, "present record get_into failed");
                DST_CHECK(got_bytes, "present record try_get_bytes failed");
                DST_CHECK(got->version == oit->second.version && got->value == oit->second.value,
                          "Store::get matches oracle version & bytes");
                DST_CHECK(rec_buf.version == oit->second.version && rec_buf.value == oit->second.value,
                          "Store::get_into matches oracle version & bytes");
                DST_CHECK(ver_bytes == oit->second.version && val_buf == oit->second.value,
                          "Store::try_get_bytes matches oracle version & bytes");
            }
        }
    }
}

bool maps_equal(const OracleMap& a, const OracleMap& b) {
    if (a.size() != b.size()) return false;
    auto ia = a.begin();
    auto ib = b.begin();
    for (; ia != a.end(); ++ia, ++ib) {
        if (ia->first != ib->first) return false;
        if (ia->second.version != ib->second.version) return false;
        if (ia->second.value != ib->second.value) return false;
    }
    return true;
}

bool state_matches_snapshot(const Store& s, const OracleMap& snap, std::uint64_t expected_seq) {
    if (s.seq() != expected_seq) return false;
    static constexpr const char* kKinds[] = {"cfg", "session", "bus"};
    static constexpr const char* kKeys[] = {"k0", "k1", "k2", "k3", "k4", "k5"};
    Bytes buf;
    for (const char* kind : kKinds) {
        for (const char* key : kKeys) {
            const auto oit = snap.find({kind, key});
            std::uint64_t ver = 0;
            const bool has = s.try_get_bytes(kind, key, buf, &ver);
            if (oit == snap.end()) {
                if (has) return false;
            } else {
                if (!has || ver != oit->second.version || buf != oit->second.value) return false;
            }
        }
    }
    return true;
}

void run_seed(std::uint64_t seed) {
    Rng rng(seed);
    MemFs fs;
    DST_CHECK(fs.make_dir("/dst").is_ok(), "make_dir ok");

    OpenOptions opts;
    opts.auto_compact_bytes = (seed % 3 == 0) ? 256u : 0u;
    opts.max_history_entries = 16;

    std::unique_ptr<Store> s;
    DST_CHECK(Store::open(fs, "/dst", opts, s).is_ok(), "initial open ok");

    OracleMap oracle;
    std::uint64_t oracle_seq = 0;

    static constexpr const char* kKinds[] = {"cfg", "session", "bus"};
    static constexpr const char* kKeys[] = {"k0", "k1", "k2", "k3", "k4", "k5"};

    const int ops = 12 + static_cast<int>(rng.below(16));
    for (int step = 0; step < ops; ++step) {
        const std::uint64_t action = rng.below(10);
        if (action <= 5) {
            // Multi-record atomic transaction with optional CAS expectation and optional fault injection.
            auto tx = s->begin();
            OracleMap next_oracle = oracle;
            bool force_conflict = false;
            const int muts = 1 + static_cast<int>(rng.below(4));
            const std::uint64_t next_seq = oracle_seq + 1;
            std::map<std::pair<std::string, std::string>, bool> touched_in_tx;

            for (int m = 0; m < muts; ++m) {
                const std::string kind = kKinds[rng.below(3)];
                const std::string key = kKeys[rng.below(6)];
                const auto pre = oracle.find({kind, key});
                const std::uint64_t cur_ver = (pre == oracle.end()) ? 0 : pre->second.version;
                const bool first_touch = touched_in_tx.emplace(std::make_pair(kind, key), true).second;

                if (rng.below(5) == 0 && m == 0) {
                    const std::uint64_t bad_ver = cur_ver + 1;
                    DST_CHECK(tx->expect_version(kind, key, bad_ver).is_ok(), "stage bad expect");
                    force_conflict = true;
                } else if (rng.below(4) == 0) {
                    if (first_touch && rng.below(2) == 0 && pre != oracle.end()) {
                        DST_CHECK(tx->erase_if_version(kind, key, cur_ver).is_ok(), "erase_if_version");
                    } else {
                        DST_CHECK(tx->erase(kind, key).is_ok(), "erase");
                    }
                    next_oracle.erase({kind, key});
                } else {
                    const std::size_t vlen = rng.below(40);
                    Bytes val(vlen, static_cast<std::uint8_t>((seed + static_cast<std::uint64_t>(step) + static_cast<std::uint64_t>(m)) & 0xFFu));
                    if (first_touch && rng.below(2) == 0) {
                        DST_CHECK(tx->put_if_version(kind, key, val, cur_ver).is_ok(), "put_if_version");
                    } else {
                        DST_CHECK(tx->put(kind, key, val).is_ok(), "put");
                    }
                    next_oracle[{kind, key}] = OracleRecord{next_seq, std::move(val)};
                }
            }

            if (force_conflict) {
                const Status cs = tx->commit();
                DST_CHECK(cs.code() == Status::Code::Conflict, "expected CAS conflict");
                verify_against_oracle(*s, oracle, oracle_seq);
                continue;
            }

            const bool inject_io = (rng.below(8) == 0);
            if (inject_io) {
                if (rng.below(2) == 0) fs.fail_next_write(1);
                else fs.fail_next_sync(1);
            }

            std::uint64_t committed = 0;
            const Status cs = tx->commit(&committed);
            if (cs.is_ok()) {
                DST_CHECK(committed == next_seq, "committed seq increments by 1");
                oracle = std::move(next_oracle);
                oracle_seq = next_seq;
                verify_against_oracle(*s, oracle, oracle_seq);
            } else {
                if (!(inject_io || opts.auto_compact_bytes > 0)) { std::fprintf(stderr, "seed=%llu step=%d err=%s\n", static_cast<unsigned long long>(seed), step, cs.message().c_str()); } DST_CHECK(inject_io || opts.auto_compact_bytes > 0, "unexpected commit failure");
                // Either failed before durable batch or failed during auto_compact after commit: verify atomicity via crash+reopen.
                DST_CHECK(s->close().is_ok(), "close after io fail");
                s.reset();
                fs.clear_faults();
                fs.crash(MemFs::CrashPlan{});
                DST_CHECK(Store::open(fs, "/dst", opts, s).is_ok(), "reopen after injected io fault");
                const bool matched_pre = !maps_equal(oracle, next_oracle) && state_matches_snapshot(*s, oracle, oracle_seq);
                const bool matched_post = state_matches_snapshot(*s, next_oracle, next_seq);
                DST_CHECK(matched_pre || matched_post || state_matches_snapshot(*s, oracle, oracle_seq),
                          "recovery state must equal pre-tx or post-tx atomically");
                if (s->seq() == next_seq) {
                    oracle = std::move(next_oracle);
                    oracle_seq = next_seq;
                }
                verify_against_oracle(*s, oracle, oracle_seq);
            }
        } else if (action == 6 || action == 7) {
            const bool fail_truncate = (rng.below(5) == 0);
            if (fail_truncate) fs.fail_next_truncate(true);
            const Status cs = s->compact();
            if (fail_truncate) {
                DST_CHECK(cs.is_ok() || cs.code() == Status::Code::Failed, "compact handles truncate fail cleanly");
                DST_CHECK(s->close().is_ok(), "close");
                s.reset();
                fs.clear_faults();
                fs.crash(MemFs::CrashPlan{});
                DST_CHECK(Store::open(fs, "/dst", opts, s).is_ok(), "reopen after truncate fault");
                verify_against_oracle(*s, oracle, oracle_seq);
            } else {
                DST_CHECK(cs.is_ok(), "compact ok");
                verify_against_oracle(*s, oracle, oracle_seq);
            }
        } else {
            // Torn-tail crash plan simulation + clean atomic recovery verification.
            DST_CHECK(s->close().is_ok(), "close before crash");
            s.reset();
            MemFs::CrashPlan plan;
            const std::uint64_t tf = rng.below(3);
            plan.tail_fate = (tf == 0) ? MemFs::TailFate::Revert
                           : (tf == 1 ? MemFs::TailFate::KeepTornPrefix : MemFs::TailFate::CorruptTornTail);
            plan.keep_unsynced_bytes = rng.below(24);
            fs.crash(plan);

            RecoveryReport rep;
            DST_CHECK(Store::open(fs, "/dst", opts, s, &rep).is_ok(), "crash recovery open ok");
            verify_against_oracle(*s, oracle, oracle_seq);
        }
    }

    DST_CHECK(s->close().is_ok(), "final close ok");
}

} // namespace

int main(int argc, char** argv) {
    std::uint64_t seeds = 1000;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg.rfind("--seeds=", 0) == 0) {
            seeds = static_cast<std::uint64_t>(std::strtoull(arg.substr(8).c_str(), nullptr, 10));
        }
    }
    if (seeds == 0) seeds = 1;

    for (std::uint64_t s = 1; s <= seeds; ++s) {
        run_seed(s);
    }
    std::printf("store_dst_torture_test: %llu seeds verified atomically against oracle (0 torn tx, 0 divergence)\n",
                static_cast<unsigned long long>(seeds));
    return 0;
}
