#pragma once

#include "codec.h"
#include "fs.h"
#include "journal.h"
#include "schema.h"
#include "store.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace nexus::app::store::fuzz {

inline void make_sample_store_bytes(bool compact_first, Bytes& snap_out, Bytes& log_out) {
    MemFs fs;
    if (!fs.make_dir("/seed").is_ok()) return;
    OpenOptions opts;
    opts.auto_compact_bytes = 0;
    opts.fault_skip_lock = true;
    std::unique_ptr<Store> s;
    if (!Store::open(fs, "/seed", opts, s).is_ok()) return;

    Status st1 = s->transact([&](Transaction& tx) {
        Status p1 = tx.put("cfg", "alpha", Bytes{1, 2, 3});
        if (!p1.is_ok()) return p1;
        return tx.put("msg", "hello", Bytes{0x77, 0x6f, 0x72, 0x6c, 0x64});
    });
    if (!st1.is_ok()) return;
    if (compact_first) {
        if (!s->compact().is_ok()) return;
    }
    Status st2 = s->transact([&](Transaction& tx) {
        Status p2 = tx.put("cfg", "alpha", Bytes{4, 5});
        if (!p2.is_ok()) return p2;
        return tx.erase("msg", "hello");
    });
    if (!st2.is_ok()) return;
    (void)s->close();

    if (!fs.read_whole("/seed/snapshot", snap_out).is_ok()) snap_out.clear();
    if (!fs.read_whole("/seed/log", log_out).is_ok()) log_out.clear();
}

inline void repair_framed_crcs(Bytes& buf, const std::uint8_t magic[4]) {
    std::size_t pos = 0;
    while (buf.size() >= pos + 32) {
        if (std::memcmp(buf.data() + pos, magic, 4) != 0) break;
        const std::uint32_t plen = get_u32(buf.data() + pos + 20);
        if (plen > buf.size() - pos - 32) break;
        const std::uint32_t pcrc = crc32c(ByteSpan(buf.data() + pos + 32, plen));
        put_u32(buf.data() + pos + 24, pcrc);
        put_u32(buf.data() + pos + 28, crc32c(ByteSpan(buf.data() + pos, 28)));
        pos += 32 + plen;
    }
}

inline void write_durable_blob(MemFs& fs, const std::string& path, const Bytes& bytes) {
    if (!fs.write_new(path, bytes).is_ok()) return;
}

inline void fuzz_store_journal_one(const std::uint8_t* data, std::size_t size) {
    if (size == 0 || size > 65536) return;
    const std::uint8_t mode = data[0] % 3;
    const std::uint8_t flags = size > 1 ? data[1] : 0;

    if (mode == 0) {
        // Mode 0: Arbitrary untrusted snapshot & log framing fed directly to Journal::open & Store::open.
        MemFs fs;
        if (!fs.make_dir("/f0").is_ok()) return;
        std::size_t split = (size > 3)
            ? (static_cast<std::size_t>(data[2]) | (static_cast<std::size_t>(data[3]) << 8)) % (size + 1)
            : 0;
        const std::size_t off = size > 4 ? 4 : 2;
        if (split < off) split = off;
        if (split > size) split = size;

        if ((flags & 1u) != 0 && split > off) {
            write_durable_blob(fs, "/f0/snapshot", Bytes(data + off, data + split));
        }
        if (split < size) {
            Bytes log_bytes(data + split, data + size);
            std::unique_ptr<AppendFile> af;
            if (fs.open_append("/f0/log", af).is_ok()) {
                if (af->append(log_bytes).is_ok()) (void)af->sync();
            }
        }
        (void)fs.sync_dir("/f0");

        OpenOptions opts;
        opts.fault_skip_lock = true;
        opts.create_if_missing = false;
        opts.read_only = (flags & 2u) != 0;
        std::unique_ptr<Store> s;
        RecoveryReport rep;
        Status st = Store::open(fs, "/f0", opts, s, &rep);
        if (st.is_ok() && s != nullptr) {
            (void)s->list("cfg");
            (void)s->history();
            if (!opts.read_only) (void)s->compact();
            (void)s->close();
        }
        return;
    }

    if (mode == 1) {
        // Mode 1: Valid SNA2 + TXB2 base mutated by fuzz payload, with optional CRC repair to pierce
        // deep into decode_snapshot & apply_batch_bytes decoders.
        static const auto kCachedCompact = []() {
            Bytes cs, cl;
            make_sample_store_bytes(true, cs, cl);
            return std::pair<Bytes, Bytes>{std::move(cs), std::move(cl)};
        }();
        static const auto kCachedLogOnly = []() {
            Bytes cs, cl;
            make_sample_store_bytes(false, cs, cl);
            return std::pair<Bytes, Bytes>{std::move(cs), std::move(cl)};
        }();
        const auto& base_pair = ((flags & 1u) != 0) ? kCachedCompact : kCachedLogOnly;
        Bytes snap = base_pair.first;
        Bytes log = base_pair.second;
        for (std::size_t i = 2; i + 2 < size && i < 66; i += 3) {
            const bool target_snap = ((data[i] & 0x80u) != 0) && !snap.empty();
            Bytes& dst = target_snap ? snap : log;
            if (!dst.empty()) {
                const std::size_t idx = (static_cast<std::size_t>(data[i]) * 17u + data[i + 1]) % dst.size();
                dst[idx] ^= data[i + 2];
            }
        }
        if ((flags & 2u) != 0 && size > 6 && !log.empty()) {
            const std::size_t cut = (static_cast<std::size_t>(data[2]) | (static_cast<std::size_t>(data[3]) << 8)) % (log.size() + 1);
            log.resize(cut);
        }
        if ((flags & 4u) != 0) {
            static constexpr std::uint8_t kSnapMagic[4] = {0x53, 0x4E, 0x41, 0x32};
            static constexpr std::uint8_t kLogMagic[4] = {0x54, 0x58, 0x42, 0x32};
            if (!snap.empty()) repair_framed_crcs(snap, kSnapMagic);
            if (!log.empty()) repair_framed_crcs(log, kLogMagic);
        }

        MemFs fs;
        if (!fs.make_dir("/f1").is_ok()) return;
        if (!snap.empty()) write_durable_blob(fs, "/f1/snapshot", snap);
        if (!log.empty()) {
            std::unique_ptr<AppendFile> af;
            if (fs.open_append("/f1/log", af).is_ok()) {
                if (af->append(log).is_ok()) (void)af->sync();
            }
        }
        (void)fs.sync_dir("/f1");

        OpenOptions opts;
        opts.fault_skip_lock = true;
        opts.create_if_missing = false;
        opts.read_only = (flags & 8u) != 0;
        std::unique_ptr<Store> s;
        Status st = Store::open(fs, "/f1", opts, s);
        if (st.is_ok() && s != nullptr) {
            Bytes tmp;
            (void)s->try_get_bytes("cfg", "alpha", tmp);
            if (!opts.read_only) {
                (void)s->transact([](Transaction& tx) { return tx.put("cfg", "fuzz", Bytes{1, 2}); });
                (void)s->compact();
            }
            (void)s->close();
        }
        return;
    }

    // Mode 2: Transaction sequence + crash plan + recovery invariants over MemFs.
    MemFs fs;
    if (!fs.make_dir("/f2").is_ok()) return;
    OpenOptions opts;
    opts.auto_compact_bytes = (flags & 1u) != 0 ? 128u : 0u;
    opts.fault_skip_lock = true;
    std::unique_ptr<Store> s;
    if (!Store::open(fs, "/f2", opts, s).is_ok()) return;

    for (std::size_t pos = 2; pos + 3 < size && pos < 64; pos += 4) {
        const std::uint8_t op = data[pos] % 4;
        const std::string key = "k" + std::to_string(data[pos + 1] % 6);
        const Bytes val(data[pos + 2] % 48, data[pos + 3]);
        if (op == 0 || op == 1) {
            (void)s->transact([&](Transaction& tx) { return tx.put("cfg", key, val); });
        } else if (op == 2) {
            (void)s->transact([&](Transaction& tx) { return tx.erase("cfg", key); });
        } else {
            (void)s->compact();
        }
    }
    (void)s->close();
    s.reset();

    MemFs::CrashPlan plan;
    const std::uint8_t tf = flags % 3;
    plan.tail_fate = tf == 0 ? MemFs::TailFate::Revert
                   : (tf == 1 ? MemFs::TailFate::KeepTornPrefix : MemFs::TailFate::CorruptTornTail);
    plan.keep_unsynced_bytes = size > 4 ? (data[4] % 32) : 0;
    fs.crash(plan);

    RecoveryReport rep;
    if (Store::open(fs, "/f2", opts, s, &rep).is_ok() && s != nullptr) {
        (void)s->list("cfg");
        (void)s->close();
    }
}

} // namespace nexus::app::store::fuzz
