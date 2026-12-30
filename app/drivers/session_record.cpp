#include "session_record.h"

#include "sessions.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <string_view>
#include <utility>

namespace nexus::app::drivers {
namespace {

const store::SchemaVersion kSessionSchema{1, 4, 1};   // minor 4: queue-owned deferred peer opener
const store::SchemaVersion kLogSchema{1, 0, 1};
constexpr std::uint8_t kLogFormat = 1;

std::string session_kind() { return std::string(DriverSessionManager::kSessionKind); }

std::string hex16(std::uint64_t n) {
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(n));
    return buf;
}

bool unhex16(std::string_view text, std::uint64_t& out) {
    if (text.size() != 16) return false;
    out = 0;
    for (const char c : text) {
        const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (d < 0) return false;
        out = out << 4 | static_cast<std::uint64_t>(d);
    }
    return true;
}

std::string log_prefix(const std::string& sid, std::uint64_t generation) { return sid + "/" + hex16(generation) + "/"; }

// A session's id may hold any character, so the two numbers are read from the key's end.
bool parse_entry_key(std::string_view key, std::string& sid, std::uint64_t& generation, std::uint64_t& at) {
    constexpr std::size_t kTail = 34;   // "/", 16, "/", 16
    if (key.size() <= kTail || key[key.size() - 17] != '/' || key[key.size() - kTail] != '/') return false;
    if (!unhex16(key.substr(key.size() - 16), at) || !unhex16(key.substr(key.size() - 33, 16), generation)) return false;
    sid = std::string(key.substr(0, key.size() - kTail));
    return true;
}

store::Bytes log_bytes(std::uint64_t generation, std::uint64_t count) {
    store::Writer w;
    w.u8(kLogFormat);
    w.u64(generation);
    w.u64(count);
    return w.take();
}

Status parse_log(const store::Record& rec, std::uint64_t& generation, std::uint64_t& count) {
    store::Reader r(store::ByteSpan(rec.value));
    const std::uint8_t format = r.u8();
    generation = r.u64();
    count = r.u64();
    if (!r.ok() || format != kLogFormat || generation == 0) return Status::failed("invalid transcript log record");
    return Status::ok();
}

// Whose log was set aside, and its record as it was.
bool parse_aside(const store::Record& rec, std::string& sid, store::Record& log) {
    store::Reader r(store::ByteSpan(rec.value));
    sid = r.str();
    log.value = r.bytes();
    return r.ok() && !sid.empty();
}

Status put_entries(store::Transaction& tx, const SessionSnapshot& snap, std::uint64_t generation, std::size_t from,
                   std::size_t to) {
    const std::string prefix = log_prefix(snap.config.session_id, generation);
    for (std::size_t i = from; i < to; ++i) {
        Status ps = tx.put(kTranscriptEntryKind, prefix + hex16(i + 1), encode_transcript_item(snap.transcript[i]), kLogSchema);
        if (!ps.is_ok()) return ps;
    }
    return Status::ok();
}

// No two writes of one process have the same name, whichever SessionRecords made them.
std::uint64_t next_write() {
    static std::atomic<std::uint64_t> last{0};
    return ++last;
}

}  // namespace

void SessionRecords::look() {
    std::string sid;
    std::uint64_t generation = 0, at = 0;
    const auto seen = [&] {
        auto& highest = highest_[sid];
        highest = std::max(highest, generation);
    };
    for (const auto& key : store_.keys(kTranscriptEntryKind)) {
        if (parse_entry_key(key, sid, generation, at)) seen();
    }
    // One with no entries, a session's or one set aside, shows in no key, and its number is taken all the same.
    for (const auto& rec : store_.list(kTranscriptLogKind)) {
        sid = rec.key;
        if (parse_log(rec, generation, at).is_ok()) seen();
    }
    for (const auto& rec : store_.list(kTranscriptAsideKind)) {
        store::Record log;
        if (parse_aside(rec, sid, log) && parse_log(log, generation, at).is_ok()) seen();
    }
}

Status SessionRecords::read_log(const std::string& sid, Log& out) const {
    out = Log{};
    store::Record rec;
    if (!store_.get_into(kTranscriptLogKind, sid, rec)) return Status::ok();
    return parse_log(rec, out.generation, out.count);
}

Status SessionRecords::load(const store::Record& record, SessionSnapshot& out, bool& move_over) {
    move_over = false;
    bool has_transcript = false;
    if (Status ds = decode_session_record(store::ByteSpan(record.value), out, &has_transcript); !ds.is_ok()) return ds;
    Log log;
    if (Status ls = read_log(record.key, log); !ls.is_ok()) return ls;
    if (log.generation == 0) {
        move_over = has_transcript;
        return Status::ok();
    }
    // The prefix alone would take in the entries of an id that goes on with a slash.
    auto entries = store_.list(kTranscriptEntryKind, log_prefix(record.key, log.generation));
    entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const store::Record& e) {
        std::string sid;
        std::uint64_t generation = 0, at = 0;
        return !parse_entry_key(e.key, sid, generation, at) || sid != record.key || generation != log.generation || at > log.count;
    }), entries.end());
    if (entries.size() != log.count) {
        return Status::failed("its transcript has " + std::to_string(entries.size()) + " of " + std::to_string(log.count) + " entries");
    }
    TranscriptList<SessionSnapshot::TranscriptItem> all;
    all.reserve(static_cast<std::size_t>(log.count) + out.transcript.size());
    for (const auto& entry : entries) {     // all of them, each once, and in order: by the key
        SessionSnapshot::TranscriptItem item;
        if (Status is = decode_transcript_item(store::ByteSpan(entry.value), item); !is.is_ok()) {
            return Status::failed("its transcript's entry " + entry.key + ": " + is.message());
        }
        all.push_back(std::move(item));
    }
    log.write = next_write();
    all.stored(log.write);
    logs_[record.key] = log;
    // An older build ran the session after this one: what it wrote comes after the log's.
    for (const auto& item : out.transcript) all.push_back(item);
    out.transcript = std::move(all);
    move_over = has_transcript;
    return Status::ok();
}

Status SessionRecords::plan(const SessionSnapshot& snap, std::size_t& in_one, Plan& out) {
    const auto size_of = [](const SessionSnapshot::TranscriptItem& item) { return item.text.size() + 128; };
    const std::string& sid = snap.config.session_id;
    out = Plan{};
    out.snap = &snap;
    const auto held = logs_.find(sid);
    if (held != logs_.end()) {
        out.now = held->second;
    } else if (Status ls = read_log(sid, out.now); !ls.is_ok()) {
        return ls;
    }
    if (out.now.write != 0 && snap.transcript.stored_as() == out.now.write) {
        std::size_t changed = 0;
        for (std::size_t i = snap.transcript.same(); i < snap.transcript.size(); ++i) changed += size_of(snap.transcript[i]);
        if (changed == 0 || in_one + changed <= piece_bytes_) {
            in_one += changed;
            out.generation = out.now.generation;
            out.from = snap.transcript.same();
            return Status::ok();
        }
    }
    // Not what the store holds, or changed by more than goes in one transaction with the rest: whole, into the next generation, all but its last piece before the transaction that
    // names it.
    out.whole = true;
    auto& highest = highest_[sid];
    highest = std::max(highest, out.now.generation) + 1;    // never one that was tried: an attempt may have been cut or refused
    out.generation = highest;
    std::size_t bytes = 0;
    const auto piece = [&](std::size_t to) {
        Status ps = store_.transact(
            [&](store::Transaction& tx) { return put_entries(tx, snap, out.generation, out.from, to); });
        if (!ps.is_ok()) return ps;
        out.from = to;
        bytes = 0;
        return Status::ok();
    };
    for (std::size_t i = 0; i < snap.transcript.size(); ++i) {
        bytes += size_of(snap.transcript[i]);
        if (bytes < piece_bytes_) continue;
        if (Status ps = piece(i + 1); !ps.is_ok()) return ps;
    }
    if (bytes != 0 && in_one + bytes > piece_bytes_) return piece(snap.transcript.size());
    in_one += bytes;
    return Status::ok();
}

Status SessionRecords::stage(store::Transaction& tx, const Plan& plan) const {
    const SessionSnapshot& snap = *plan.snap;
    const std::string& sid = snap.config.session_id;
    const std::uint64_t count = snap.transcript.size();
    if (Status es = put_entries(tx, snap, plan.generation, plan.from, count); !es.is_ok()) return es;
    if (!plan.whole) {
        for (std::uint64_t n = count + 1; n <= plan.now.count; ++n) {
            Status es = tx.erase(kTranscriptEntryKind, log_prefix(sid, plan.generation) + hex16(n));
            if (!es.is_ok()) return es;
        }
    }
    if (Status ls = tx.put(kTranscriptLogKind, sid, log_bytes(plan.generation, count), kLogSchema); !ls.is_ok()) return ls;
    return tx.put(session_kind(), sid, encode_session_head(snap), kSessionSchema);
}

Status SessionRecords::commit(const SessionSnapshot& snap, const Extra& extra) {
    return commit(std::vector<const SessionSnapshot*>{&snap}, extra);
}

Status SessionRecords::commit(const std::vector<const SessionSnapshot*>& snaps, const Extra& extra) {
    if (now_ms_ != nullptr && *now_ms_ != 0) {
        for (const SessionSnapshot* snap : snaps) snap->transcript.time_new_entries(*now_ms_);
    }
    std::vector<Plan> plans(snaps.size());
    std::size_t in_one = 0;
    for (std::size_t i = 0; i < snaps.size(); ++i) {
        if (Status ps = plan(*snaps[i], in_one, plans[i]); !ps.is_ok()) return ps;
    }
    Status cs = store_.transact([&](store::Transaction& tx) {
        if (extra) {
            if (Status es = extra(tx); !es.is_ok()) return es;
        }
        for (const Plan& p : plans) {
            if (Status ss = stage(tx, p); !ss.is_ok()) return ss;
        }
        return Status::ok();
    });
    if (!cs.is_ok()) return cs;
    std::vector<std::string> gone;
    for (const Plan& p : plans) {
        const std::string& sid = p.snap->config.session_id;
        const Log log{p.generation, p.snap->transcript.size(), next_write()};
        p.snap->transcript.stored(log.write);
        logs_[sid] = log;
        if (p.whole && p.now.generation != 0) {
            for (std::uint64_t n = 1; n <= p.now.count; ++n) gone.push_back(log_prefix(sid, p.now.generation) + hex16(n));
        }
    }
    // Kept already: what is left behind here goes at the next open.
    if (Status es = erase_all(gone); !es.is_ok()) {
        std::fprintf(stderr, "nexus drivers: an old transcript was not erased: %s\n", es.message().c_str());
    }
    return Status::ok();
}

Status SessionRecords::erase_all(const std::vector<std::string>& keys) {
    // Nobody reads them, so they need not go together: a great many are more than one transaction takes.
    constexpr std::size_t kAtOnce = 100'000;
    for (std::size_t from = 0; from < keys.size(); from += kAtOnce) {
        Status gone = store_.transact([&](store::Transaction& tx) {
            for (std::size_t i = from; i < std::min(keys.size(), from + kAtOnce); ++i) {
                if (Status es = tx.erase(kTranscriptEntryKind, keys[i]); !es.is_ok()) return es;
            }
            return Status::ok();
        });
        if (!gone.is_ok()) return gone;
    }
    return Status::ok();
}

Status SessionRecords::set_aside(store::Transaction& tx, const std::string& sid, const std::string& quarantined_key) {
    logs_.erase(sid);
    const auto log = tx.get(kTranscriptLogKind, sid);
    if (!log) return Status::ok();
    // As it was, readable or not, behind the id it was of.
    store::Writer w;
    w.str(sid);
    w.bytes(log->value);
    if (Status ps = tx.put(kTranscriptAsideKind, quarantined_key, w.take(), kLogSchema); !ps.is_ok()) return ps;
    return tx.erase(kTranscriptLogKind, sid);
}

Status SessionRecords::set_strays_aside() {
    std::vector<std::string> strays;
    for (auto& sid : store_.keys(kTranscriptLogKind)) {
        if (!store_.get(DriverSessionManager::kSessionKind, sid)) strays.push_back(std::move(sid));
    }
    if (strays.empty()) return Status::ok();
    return store_.transact([&](store::Transaction& tx) {
        for (const auto& sid : strays) {
            // No quarantined key is known, and none ends so. An id can stray again with another log.
            std::string key;
            std::uint64_t n = 0;
            do {
                key = sid + "@stray#" + std::to_string(++n);
            } while (tx.get(kTranscriptAsideKind, key));
            if (Status as = set_aside(tx, sid, key); !as.is_ok()) return as;
        }
        return Status::ok();
    });
}

Status SessionRecords::sweep() {
    struct Kept {
        std::map<std::uint64_t, std::uint64_t> counts;   // by generation
        bool all = false;                                // a log that cannot be read: which are its entries is not known
    };
    std::map<std::string, Kept> kept;
    const auto keep = [&](const std::string& sid, const store::Record& log) {
        std::uint64_t generation = 0, count = 0;
        if (parse_log(log, generation, count).is_ok()) {
            auto& most = kept[sid].counts[generation];
            most = std::max(most, count);
        } else {
            kept[sid].all = true;
        }
    };
    for (const auto& rec : store_.list(kTranscriptLogKind)) keep(rec.key, rec);
    std::string sid;
    for (const auto& rec : store_.list(kTranscriptAsideKind)) {
        store::Record log;
        if (parse_aside(rec, sid, log)) keep(sid, log);
    }
    std::vector<std::string> gone;
    std::uint64_t generation = 0, at = 0;
    for (auto& key : store_.keys(kTranscriptEntryKind)) {
        if (!parse_entry_key(key, sid, generation, at)) continue;
        const auto it = kept.find(sid);
        if (it != kept.end()) {
            const auto log = it->second.counts.find(generation);
            if (it->second.all || (log != it->second.counts.end() && at <= log->second)) continue;
        }
        gone.push_back(std::move(key));
    }
    return erase_all(gone);
}

std::optional<store::Record> whole_session_record(store::Store& store, const std::string& session_id) {
    auto rec = store.get(DriverSessionManager::kSessionKind, session_id);
    SessionSnapshot snap;
    bool move_over = false;
    if (!rec || !SessionRecords(store).load(*rec, snap, move_over).is_ok()) return std::nullopt;
    rec->value = encode_session_record(snap);
    return rec;
}

}  // namespace nexus::app::drivers
