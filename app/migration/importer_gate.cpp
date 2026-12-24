// The importer's gate (importer_gate.h): v1 confirmed stopped by its own store lock, then one transaction on the v2
// store that gives v2 what the import held back.
#include "importer_gate.h"
#include "importer.h"

#include "../bus/types.h"
#include "../drivers/sessions.h"
#include "../store/fs.h"
#include "../store/schema.h"
#include "../store/store.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <utility>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::migration {

namespace {

namespace bus = nexus::app::bus;
namespace drivers = nexus::app::drivers;

using Queued = drivers::SessionSnapshot::QueuedPrompt;

// What v1 owed one session (importer_sessions.cpp: kV1PendingKind, schema 1.0.1).
struct Owed {
    std::uint64_t open_turn = 0;
    std::string continuation;
    std::vector<std::string> waiting;
    std::vector<std::string> queued;
};

Status decode_owed(const std::string& key, const store::Bytes& raw, Owed& out) {
    const std::string where = "release: what v1 owed session " + key;
    store::SchemaVersion v;
    store::AdditiveRecordView view;
    if (const auto ps = store::AdditiveRecordView::parse(store::ByteSpan(raw), v, view); !ps.is_ok()) {
        return Status::Corrupt(where + " does not parse: " + ps.message());
    }
    if (v.major != 1) return Status::Corrupt(where + " is schema " + std::to_string(v.major) + ", not 1");
    std::size_t at = 0;
    const auto u64 = [&](std::uint64_t& x) {
        const auto got = view.u64(at++);
        if (got) x = *got;
        return got.has_value();
    };
    const auto str = [&](std::string& x) {
        auto got = view.str(at++);
        if (got) x = std::move(*got);
        return got.has_value();
    };
    std::uint64_t n = 0, m = 0;
    if (!u64(out.open_turn) || !str(out.continuation) || !u64(n)) return Status::Corrupt(where + " is short");
    if (n > view.field_count()) return Status::Corrupt(where + " counts more waiting prompts than it holds");
    out.waiting.resize(static_cast<std::size_t>(n));
    for (auto& p : out.waiting) {
        if (!str(p)) return Status::Corrupt(where + " is short of its waiting prompts");
    }
    if (!u64(m)) return Status::Corrupt(where + " is short");
    if (m > view.field_count()) return Status::Corrupt(where + " counts more queued prompts than it holds");
    out.queued.resize(static_cast<std::size_t>(m));
    for (auto& p : out.queued) {
        if (!str(p)) return Status::Corrupt(where + " is short of its queued prompts");
    }
    return Status::Ok();
}

std::string str_of(const store::Bytes& b) { return std::string(b.begin(), b.end()); }
store::Bytes bytes_of(const std::string& s) { return store::Bytes(s.begin(), s.end()); }

// Whether v1's store and notes are byte for byte what the import read (its receipt's `read` lines; a file with no line
// was not there). v1 went on working if not: it may have given the held mail, sent a wake or run a prompt since, and
// what the import holds back would then run twice, and what v1 wrote since would be missing from v2.
Status v1_as_imported(store::Fs& os, const GateOptions& opts) {
    const std::string path = opts.to + "/" + kImportReceiptName;
    store::Bytes raw;
    if (const auto rs = os.read_whole(path, raw); !rs.is_ok()) {
        return Status::IoError("release: the import's receipt " + path + " does not read: " + rs.message());
    }
    std::map<std::string, std::string, std::less<>> read;  // path -> "<size>\t<sha256>"
    const std::string text = str_of(raw);
    for (std::size_t at = 0; at < text.size();) {
        const std::size_t nl = std::min(text.find('\n', at), text.size());
        const std::string line = text.substr(at, nl - at);
        at = nl + 1;
        if (line.rfind("read\t", 0) != 0) continue;
        const std::size_t tab = line.find('\t', 5);
        if (tab == std::string::npos) return Status::Corrupt("release: " + path + " has a read line with no size");
        read[line.substr(5, tab - 5)] = line.substr(tab + 1);
    }
    std::unique_ptr<V1Source> v1;
    if (const Status st = V1Source::open(opts.from, v1); !st.ok()) return st;
    for (const char* rel : {"store/snapshot", "store/log", "notes/notes"}) {
        bool exists = false;
        if (const Status st = v1->stream_file(rel, [](std::string_view) { return Status::Ok(); }, exists); !st.ok()) {
            return st;
        }
        const auto then = read.find(rel);
        const std::string now =
            exists ? std::to_string(v1->reads().back().size) + "\t" + v1->reads().back().sha256 : std::string();
        if (now != (then == read.end() ? std::string() : then->second)) {
            return Status::Refused("release: v1's " + std::string(rel) + " is not what this import read: v1 went on "
                                   "working after the import",
                                   "with v1 stopped, import into a new directory and release that one");
        }
    }
    return Status::Ok();
}

#if !defined(_WIN32)
// v1's store lock, taken and held: the descriptor of <v1>/store with an exclusive flock on it.
class V1Lock {
public:
    ~V1Lock() {
        if (fd_ >= 0) ::close(fd_);  // closing it lets the lock go
    }
    Status take(const std::string& v1_dir) {
        const int root = ::open(v1_dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (root < 0) {
            return Status::Refused("release: the v1 directory " + v1_dir + " does not open: " + std::strerror(errno));
        }
        fd_ = ::openat(root, "store", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        const int open_errno = errno;
        ::close(root);
        if (fd_ < 0) {
            return Status::Refused("release: v1's store directory " + v1_dir + "/store does not open (" +
                                   std::strerror(open_errno) + "), so v1 cannot be confirmed stopped");
        }
        if (::flock(fd_, LOCK_EX | LOCK_NB) != 0) {
            const int e = errno;
            if (e == EWOULDBLOCK) {
                return Status::Refused("release: v1 is still running: it holds the lock on " + v1_dir + "/store",
                                       "stop v1, then release again");
            }
            return Status::Refused("release: v1's store lock cannot be taken: " + std::string(std::strerror(e)));
        }
        return Status::Ok();
    }

private:
    int fd_ = -1;
};
#endif

class Release {
public:
    Release(store::Store& st, std::uint64_t now_ms, GateReport& rep) : st_(st), now_(now_ms), rep_(rep) {}

    Status build() {
        for (const auto& rec : st_.list(kV1GatedWakeKind)) {
            bus::ScheduledWake w;
            if (const auto ds = bus::decode_wake(str_of(rec.value), w); !ds.ok) {
                return Status::Corrupt("release: the held wake " + rec.key + " does not decode: " + ds.message);
            }
            wakes_.push_back(rec);
        }
        for (const auto& rec : st_.list("bus.msg")) {
            bus::BusMessage m;
            if (const auto ds = bus::decode_message(str_of(rec.value), m); !ds.ok) {
                return Status::Corrupt("release: the message " + rec.key + " does not decode: " + ds.message);
            }
            if (m.stage != bus::MessageStage::Held || m.hold_reason != bus::kV1HoldReason) continue;
            held_[std::to_string(m.to_session)].push_back(std::move(m));
        }
        for (auto& [session, msgs] : held_) {
            std::stable_sort(msgs.begin(), msgs.end(),
                             [](const bus::BusMessage& a, const bus::BusMessage& b) { return a.seq < b.seq; });
        }
        for (const auto& rec : st_.list(kV1PendingKind)) {
            Owed o;
            if (const Status ds = decode_owed(rec.key, rec.value, o); !ds.ok()) return ds;
            owed_[rec.key] = std::move(o);
        }
        std::vector<std::string> sessions;
        for (const auto& [id, o] : owed_) sessions.push_back(id);
        for (const auto& [id, msgs] : held_) {
            if (owed_.count(id) == 0) sessions.push_back(id);
        }
        std::sort(sessions.begin(), sessions.end());
        for (const std::string& id : sessions) {
            if (const Status s = session(id); !s.ok()) return s;
        }
        return Status::Ok();
    }

    Status commit() {
        if (wakes_.empty() && records_.empty() && owed_.empty() && held_.empty()) return Status::Ok();  // released
        const auto done = st_.transact([&](store::Transaction& tx) {
            for (const auto& rec : wakes_) {
                if (auto s = tx.put("bus.wake", rec.key, rec.value, rec.schema); !s.is_ok()) return s;
                if (auto s = tx.erase_if_version(kV1GatedWakeKind, rec.key, rec.version); !s.is_ok()) return s;
            }
            for (const auto& rec : records_) {
                if (auto s = tx.put_if_version(rec.kind, rec.key, rec.value, rec.version, rec.schema); !s.is_ok()) {
                    return s;
                }
            }
            for (const auto& [id, o] : owed_) {
                if (auto s = tx.erase(kV1PendingKind, id); !s.is_ok()) return s;
            }
            for (const auto& [session, msgs] : held_) {
                for (bus::BusMessage m : msgs) {
                    m.stage = bus::MessageStage::Delivered;
                    m.given_at_ms = now_;
                    m.delivered_at_ms = now_;
                    m.hold_reason.clear();
                    if (auto s = tx.put("bus.msg", m.id, bytes_of(bus::encode_message(m))); !s.is_ok()) return s;
                }
            }
            return store::Status::ok();
        });
        if (!done.is_ok()) return Status::IoError("release: the v2 store refused the release: " + done.message());
        rep_.wakes = wakes_.size();
        for (const auto& [session, msgs] : held_) rep_.held_messages += msgs.size();
        return Status::Ok();
    }

private:
    // One session's driver record, given what v1 owed it and the mail v1 held for it.
    Status session(const std::string& id) {
        store::Record rec;
        if (!st_.get_into(drivers::DriverSessionManager::kSessionKind, id, rec)) {
            return Status::Corrupt("release: v1 owed session " + id + ", which has no driver session record");
        }
        drivers::SessionSnapshot snap;
        if (const auto ds = drivers::decode_session_record(store::ByteSpan(rec.value), snap); !ds.is_ok()) {
            return Status::Corrupt("release: session " + id + "'s record does not decode: " + ds.message());
        }
        std::deque<Queued> front;
        if (const auto it = owed_.find(id); it != owed_.end()) {
            const Owed& o = it->second;
            if (o.open_turn != 0) {
                // v2's restart recovery (DriverSessionManager::recover_from_store) cuts it and owes RETURNED. A turn
                // v2 opened itself and never closed is cut there already; v1's is owed as one more.
                if (snap.open_turn == 0) {
                    snap.open_turn = o.open_turn;
                    snap.next_turn = std::max(snap.next_turn, o.open_turn + 1);
                } else {
                    ++snap.return_owed;
                }
                ++rep_.open_turns;
            }
            if (!o.continuation.empty()) {
                front.push_back(Queued{o.continuation, v1_bus_prompt(o.continuation), false, true});
                ++rep_.shown_prompts;
            }
            for (const std::string& p : o.waiting) {
                if (p.compare(0, kV1PendingGoalClear.size(), kV1PendingGoalClear) == 0) {
                    rep_.notices.push_back("session " + id + ": v1's pending goal clear was not given (goals are not "
                                           "carried): " + p.substr(kV1PendingGoalClear.size()));
                    continue;
                }
                front.push_back(Queued{p, v1_bus_prompt(p), false, true});
                ++rep_.shown_prompts;
            }
            for (const std::string& p : o.queued) {
                front.push_back(Queued{p, v1_bus_prompt(p), false, false});
                ++rep_.person_prompts;
            }
        }
        if (const auto it = held_.find(id); it != held_.end()) {
            for (const bus::BusMessage& m : it->second) front.push_back(Queued{m.prompt, true, false, true});
        }
        // v1's owed work is older than anything v2 queued for the session since the import: it goes first.
        for (auto q = front.rbegin(); q != front.rend(); ++q) snap.queue.push_front(std::move(*q));
        rec.value = drivers::encode_session_record(snap);
        records_.push_back(std::move(rec));
        ++rep_.sessions;
        return Status::Ok();
    }

    store::Store& st_;
    std::uint64_t now_;
    GateReport& rep_;
    std::vector<store::Record> wakes_;
    std::map<std::string, std::vector<bus::BusMessage>> held_;
    std::map<std::string, Owed> owed_;
    std::vector<store::Record> records_;
};

}  // namespace

bool v1_bus_prompt(std::string_view prompt) noexcept {
    const auto line = prompt.substr(0, prompt.find('\n'));
    const auto ends = [&](std::string_view s) {
        return line.size() >= s.size() && line.substr(line.size() - s.size()) == s;
    };
    const auto starts = [&](std::string_view s) { return line.substr(0, s.size()) == s; };
    return (starts("Nexus message from ") || starts("Message from ")) && line.find(" (id ") != line.npos &&
           ends(")") && (starts("Nexus ") || line.find(" on the message bus (id ") != line.npos);
}

Status release_v1_gate(const GateOptions& opts, GateReport& report) {
    report = GateReport{};
#if defined(_WIN32)
    (void)opts;
    return Status::Refused("release: not built for Windows");
#else
    if (opts.from.empty() || opts.to.empty()) return Status::Refused("release: --from and --to are required");
    const auto os = store::make_os_fs();
    ImportState state = ImportState::NotStarted;
    if (const Status s = import_state_of(*os, opts.to, state); !s.ok()) return s;
    if (state != ImportState::Complete) {
        return Status::Refused(std::string("release: ") + opts.to + " is not a complete import (it is " +
                               import_state_tla_name(state) + ")");
    }
    V1Lock lock;
    if (const Status s = lock.take(opts.from); !s.ok()) return s;
    if (opts.observer) opts.observer->on_step("locked", nullptr);

    if (const Status s = v1_as_imported(*os, opts); !s.ok()) return s;

    // An import that wrote no records (a v1 with neither a session store nor notes) held nothing back.
    struct stat sst {};
    if (::lstat((opts.to + "/store").c_str(), &sst) != 0 && errno == ENOENT) return Status::Ok();
    std::unique_ptr<store::Store> st;
    store::OpenOptions so;
    so.create_if_missing = false;
    if (const auto s = store::Store::open(*os, opts.to + "/store", so, st); !s.is_ok()) {
        return Status::Refused("release: the v2 store does not open (a v2 engine that has it open holds it): " +
                               s.message());
    }
    GateReport rep;
    Release r(*st, opts.now_ms, rep);
    if (const Status s = r.build(); !s.ok()) return s;
    if (const Status s = r.commit(); !s.ok()) return s;
    if (opts.observer) opts.observer->on_step("committed", st.get());
    if (const auto s = st->close(); !s.is_ok()) {
        return Status::IoError("release: the v2 store did not close after the release: " + s.message());
    }
    report = std::move(rep);
    return Status::Ok();
#endif
}

}  // namespace nexus::app::migration
