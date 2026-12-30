// The importer's gate (importer_gate.h): v1 confirmed stopped by its own store lock, then one transaction on the v2
// store that gives v2 what the import held back.
#include "importer_gate.h"
#include "importer_v1_state.h"
#include "importer.h"
#include "v1_parsers.h"

#include "../bus/types.h"
#include "../drivers/sessions.h"
#include "../engine/import_hold.h"
#include "../store/fs.h"
#include "../store/schema.h"
#include "../store/store.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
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
    std::uint64_t working = 0;
    std::uint64_t goal_turn = 0;                 // the continuation is a goal command
    std::set<std::uint64_t> waiting_goals, queued_goals;  // which of them are
    std::uint64_t model_limit = 0;               // the continuation waits for another model
    std::vector<std::string> refused;            // the accounts whose limit it reached
    std::string account, model;                  // what the session was imported on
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
    if (!u64(out.working)) return Status::Corrupt(where + " is short");
    if (v.minor == 0) return Status::Ok();
    if (!u64(out.goal_turn)) return Status::Corrupt(where + " is short");
    for (auto [of, most] : {std::pair{&out.waiting_goals, n}, std::pair{&out.queued_goals, m}}) {
        std::uint64_t goals = 0;
        if (!u64(goals) || goals > most) return Status::Corrupt(where + " is short of its goals");
        for (; goals != 0; --goals) {
            std::uint64_t place = 0;
            if (!u64(place) || place >= most) return Status::Corrupt(where + " names a goal it does not hold");
            of->insert(place);
        }
    }
    if (v.minor == 1) return Status::Ok();
    std::uint64_t accounts = 0;
    if (!u64(out.model_limit) || !u64(accounts) || accounts > view.field_count()) return Status::Corrupt(where + " is short of its limit");
    out.refused.resize(static_cast<std::size_t>(accounts));
    for (auto& account : out.refused) {
        if (!str(account)) return Status::Corrupt(where + " is short of its limit");
    }
    if (!str(out.account) || !str(out.model)) return Status::Corrupt(where + " is short of its limit");
    return Status::Ok();
}

// A goal command as v2's queue holds one (app/drivers/goal_command.cpp).
Queued goal_command(const std::string& text, bool shown) {
    Queued q{text, false, false, shown};
    q.command = true;
    return q;
}

// A continuation v1 held at a limit is held so by v2 (app/drivers/limit_moves.cpp): at a model's for the person, as v1 shows it
// after a restart too, and at an account's until the server has looked for another, unless the person named that account (v1.0.80
// src/server/supervisor.cpp awaitingRotation, src/server/drivers.cpp). On another account or model since, it goes on.
bool held_at_limit(const Owed& o, drivers::SessionSnapshot& snap) {
    using Waits = drivers::SessionSnapshot::Limit::Waits;
    const auto& on = snap.config;
    const bool of_model = o.model_limit != 0;
    if (snap.next_account) return false;
    if (of_model ? on.account != o.account || on.model != o.model
                 : std::find(o.refused.begin(), o.refused.end(), on.account) == o.refused.end()) {
        return false;
    }
    snap.limit = {};
    snap.limit.of_model = of_model;
    snap.limit.request = true;
    snap.limit.waits = of_model || snap.account_pinned ? Waits::Left : Waits::Account;
    if (snap.limit.waits == Waits::Account) snap.limit.tried = o.refused;
    return true;
}

std::string str_of(const store::Bytes& b) { return std::string(b.begin(), b.end()); }
store::Bytes bytes_of(const std::string& s) { return store::Bytes(s.begin(), s.end()); }

constexpr const char* kImportAgain =
    "with v1 stopped, import into a new directory and release that one; remove this one and its <directory>-vault-wrap, which "
    "hold every AI's secrets where v1's walls do not keep its AIs out";

// What a receipt says of the v2 store its import wrote: none, or its last sequence and its server id ("-": no registry).
// Neither: a receipt of an older build, which nothing is released by.
struct WroteStore {
    bool none = false;
    std::uint64_t seq = 0;
    std::string server;
};

// Whether opts.from is the directory the import was made from (its receipt's `from` line: a copy of a running v1 has a
// free lock and the same bytes), and what the import read there is byte for byte as it was (the `read` lines; a file with
// no line was not there; one that holds a secret has a stamp in place of a hash, and is not opened to read: its inode and
// times say whether it was written since; a directory of secrets has the names in it). v1 went on working if not: it may have given the held mail, sent a wake or run a prompt since,
// and what the import holds back would then run twice, and what v1 wrote since would be missing from v2. Not looked at
// again: a placed build and a note's files, which v1 never changes once written (a note is in notes/notes).
// `store`: the v2 store the import says it wrote.
Status v1_as_imported(store::Fs& os, const GateOptions& opts, std::vector<std::string>& notices, WroteStore& store) {
    const std::string path = opts.to + "/" + kImportReceiptName;
    store::Bytes raw;
    if (const auto rs = os.read_whole(path, raw); !rs.is_ok()) {
        return Status::IoError("release: the import's receipt " + path + " does not read: " + rs.message());
    }
    std::string from, home, client;
    bool whole = false;
    std::vector<std::string> definitions;
    struct Then {
        std::uint64_t size = 0;
        std::string sha256;
        std::string stamp;
    };
    std::map<std::string, Then, std::less<>> read;
    const std::string text = str_of(raw);
    for (std::size_t at = 0; at < text.size();) {
        const std::size_t nl = std::min(text.find('\n', at), text.size());
        const std::string line = text.substr(at, nl - at);
        at = nl + 1;
        if (line.rfind("from\t", 0) == 0) from = line.substr(5);
        if (line.rfind("home\t", 0) == 0) home = line.substr(5);
        if (line.rfind("client\t", 0) == 0) client = line.substr(7);
        if (line == "stopped\t1") whole = true;
        if (line == "store\t0") store.none = true;
        if (line.rfind("store\t1\t", 0) == 0) {
            store.seq = std::strtoull(line.c_str() + 8, nullptr, 10);
            store.server = line.substr(std::min(line.find('\t', 8), line.size() - 1) + 1);
        }
        // Who starts with no definition, and what is to be checked of it, is said again here: the last word before v2 runs.
        if (line.rfind("notice\tidentities\t", 0) == 0) definitions.push_back(line.substr(18));
        if (line.rfind("read\t", 0) != 0) continue;
        const std::size_t size_at = line.find('\t', 5);
        const std::size_t sha_at = size_at == std::string::npos ? size_at : line.find('\t', size_at + 1);
        if (sha_at == std::string::npos) return Status::Corrupt("release: " + path + " has a read line cut short");
        const std::string rel = line.substr(5, size_at - 5);
        const std::uint64_t size = std::strtoull(line.c_str() + size_at + 1, nullptr, 10);
        const std::size_t sha_end = std::min(line.find('\t', sha_at + 1), line.size());
        const std::string sha = line.substr(sha_at + 1, sha_end - sha_at - 1);
        const std::string stamp = line.substr(std::min(sha_end + 1, line.size()));
        // Of the two other directories, the secrets only: the rest of them v1's server does not write.
        if (rel.rfind("builds/", 0) == 0 || rel.rfind("notes/files/", 0) == 0 || rel.rfind("client:", 0) == 0 ||
            (rel.rfind("home:", 0) == 0 && sha != "-" && sha != kV1Absent && rel.back() != '/')) {
            continue;
        }
        // A file read twice: its longest read is the whole of it (a house file is read again only as far as its last
        // whole line).
        auto& seen = read[rel];
        if (seen.sha256.empty() || size > seen.size) seen = {size, sha, stamp};
    }
    {
        const std::string file = opts.to + "/nexus-config/identities.json";
        std::error_code ec;
        const auto put = std::filesystem::symlink_status(file, ec).type();
        if (put == std::filesystem::file_type::none) return Status::IoError("release: lstat " + file + ": " + ec.message());
        const bool there = put != std::filesystem::file_type::not_found;
        for (std::string& line : definitions) {
            if (there && line.rfind(kNoDefinition, 0) == 0) {
                line = file + " was put there after the import, which found none in v1: check that v2 reads it, and that the "
                       "registry it names answers for every AI";
            }
            notices.push_back(std::move(line));
        }
    }
    if (!whole) {
        return Status::Refused("release: this import was made while v1 ran (or could not be confirmed stopped), so it carries "
                               "no secret, no sign-in, no grant, no fleet configuration and no service",
                               kImportAgain);
    }
    if (home.empty()) {
        return Status::Refused("release: this import was made without --home, so it carries nothing of the login's secret "
                               "store: the admin's secrets, and what v2's server and the AIs' mailboxes and bots sign in with",
                               kImportAgain);
    }
    if (client.empty()) {
        notices.push_back("this import was made without --client, so nothing of v1's window is in it");
    }
    std::unique_ptr<V1Source> v1;
    if (const Status st = V1Source::open(opts.from, v1); !st.ok()) return st;
    v1->set_run(nullptr, nullptr, true, opts.to);  // its store lock is held here: nothing needs to stay open to be still
    struct stat root{};
    if (::fstat(v1->root_fd(), &root) != 0) {
        return Status::IoError("release: fstat " + v1->root() + ": " + std::strerror(errno));
    }
    if (from != std::to_string(static_cast<std::uint64_t>(root.st_ino)) + "\t" + v1->root()) {
        return Status::Refused("release: " + v1->root() + " is not the directory this import was made from (" +
                                   from.substr(std::min(from.find('\t') + 1, from.size())) + ")",
                               "name the v1 directory that was imported");
    }
    for (const char* rel : {"store/snapshot", "store/log", "notes/notes", "config", "nexus-config/accounts.json",
                            "nexus-config/ais.json", "nexus-config/friends.json", "drivers",
                            "nexus-config/credentials.json", "credits"}) {
        read[rel];  // not read: must not be there
    }
    std::unique_ptr<V1Source> person;
    for (const auto& [rel, then] : read) {
        bool exists = false, same = false;
        const bool at_home = rel.rfind("home:", 0) == 0;
        if (at_home && !person) {
            if (const Status st = V1Source::open(home, person); !st.ok()) return st;
        }
        V1Source& in = at_home ? *person : *v1;
        const std::string path = at_home ? rel.substr(5) : rel;
        if (rel.rfind("profile:", 0) == 0) {
            const std::string whole_path = rel.substr(8);
            const auto slash = whole_path.rfind('/');
            if (then.sha256 == "-") {  // one that may hold a secret: by its stamp
                std::unique_ptr<V1Source> profile;
                std::uint64_t size = 0;
                std::string stamp;
                if (const Status st = V1Source::open(whole_path.substr(0, slash), profile); !st.ok()) return st;
                if (const Status st = profile->stamp_file(whole_path.substr(slash + 1), size, stamp, exists); !st.ok()) return st;
                if (!exists || size != then.size || stamp != then.stamp) {
                    return Status::Refused("release: v1's " + rel + " is not what this import read: somebody changed it", kImportAgain);
                }
                continue;
            }
            std::string bytes;
            if (const Status st = v1->read_profile_file(whole_path.substr(0, slash), whole_path.substr(slash + 1),
                                                        static_cast<std::size_t>(then.size), bytes, exists);
                !st.ok() && st.code != StatusCode::Refused) {
                return st;
            }
            same = then.sha256 == kV1Absent ? !exists : exists && sha256_hex_str(bytes) == then.sha256;
        } else
        if (!path.empty() && path.back() == '/') {
            std::vector<V1DirEntry> now;
            if (const Status st = in.list_dir_kept(path.substr(0, path.size() - 1), now, exists,
                                                       at_home ? V1Growth::Replaced : V1Growth::Still); !st.ok()) return st;
            same = in.reads().back().sha256 == then.sha256;
        } else if (then.sha256 == "-" || then.sha256 == kV1Absent) {
            std::uint64_t size = 0;
            std::string stamp;
            if (const Status st = in.stamp_file(path, size, stamp, exists); !st.ok()) return st;
            same = then.sha256 == kV1Absent ? !exists : exists && size == then.size && stamp == then.stamp;
        } else {
            const Status st = v1->stream_file(rel, [](std::string_view) { return Status::Ok(); }, exists,
                                              kV1WholeFile, V1Growth::Still);
            if (!st.ok()) return st;
            same = exists ? v1->reads().back().size == then.size && v1->reads().back().sha256 == then.sha256
                          : then.sha256.empty();
        }
        if (!same) {
            return Status::Refused("release: v1's " + rel + " is not what this import read: v1 went on "
                                   "working after the import, or somebody changed it",
                                   kImportAgain);
        }
    }
    return Status::Ok();
}

// The files of v1's window that hold what the person typed or changed, when they are not as the import read them: his window
// may have been open since. Said and not refused: they are still where v1's window keeps them.
Status window_since(store::Fs& os, const GateOptions& opts, std::vector<std::string>& notices) {
    store::Bytes raw;
    const std::string path = opts.to + "/" + kImportReceiptName;
    if (const auto rs = os.read_whole(path, raw); !rs.is_ok()) {
        return Status::IoError("release: the import's receipt " + path + " does not read: " + rs.message());
    }
    const std::string text = str_of(raw), note = "client\t", read = "read\tclient:";
    std::string dir;
    std::map<std::string, std::string> then;  // file -> "<size>\t<SHA-256>"
    for (std::size_t at = 0; at < text.size();) {
        const std::size_t nl = std::min(text.find('\n', at), text.size());
        const std::string line = text.substr(at, nl - at);
        at = nl + 1;
        if (line.compare(0, note.size(), note) == 0) dir = line.substr(note.size());
        if (line.compare(0, read.size(), read) != 0) continue;
        const std::size_t tab = std::min(line.find('\t', read.size()), line.size() - 1);
        then[line.substr(read.size(), tab - read.size())] = line.substr(tab + 1);
    }
    if (dir.empty()) return Status::Ok();
    std::string typed, tabs;
    std::unique_ptr<V1Source> window;
    if (!V1Source::open(dir, window).ok()) {
        notices.push_back("v1's window directory " + dir + " does not open, so what was typed there since the import is not known");
        return Status::Ok();
    }
    // Every file the import takes something from (importer_window.cpp).
    for (const char* rel : {"composers.txt", "kept-drafts.txt", "ui-layer.json", "session-quiet.txt", "quiet.txt", "text-scale.txt", "config",
                            "tab-layout.json", "tab-order.txt", "selected-tab.txt"}) {
        const bool of_tabs = std::string_view(rel).substr(0, 4) == "tab-" || std::string_view(rel) == "selected-tab.txt";
        // The last two stand for a layout that is not there or does not read: with one, the import did not look at them.
        if (of_tabs && std::string_view(rel) != "tab-layout.json" && then.count(rel) == 0) continue;
        std::string bytes, now;
        bool exists = false;
        const Status st = window->read_file(rel, bytes, exists);
        if (st.ok() && exists) now = std::to_string(bytes.size()) + "\t" + window->reads().back().sha256;
        const auto was = then.find(rel);
        // One that was looked for and not there has a line that says so.
        const bool had = was != then.end() && was->second.find(kV1Absent) == std::string::npos;
        if (st.ok() && now == (had ? was->second : std::string())) continue;
        std::string& changed = of_tabs ? tabs : typed;
        changed += (changed.empty() ? "" : ", ") + std::string(rel);
    }
    if (!typed.empty()) {
        notices.push_back("v1's window went on after the import: " + typed + " in " + dir + " changed since, and what was "
                          "typed or set there since then is not in v2");
    }
    if (!tabs.empty()) {
        notices.push_back("v1's window went on after the import: its tabs were moved or another selected since (" + tabs + " in " +
                          dir + "), which v2 does not have");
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
    Release(store::Store& st, GateReport& rep, std::size_t piece_bytes)
        : st_(st), transcripts_(st, piece_bytes == 0 ? drivers::SessionRecords::kPieceBytes : piece_bytes), rep_(rep) {}

    Status build() {
        for (const auto& rec : st_.list(kV1GatedWakeKind)) {
            bus::ScheduledWake w;
            if (const auto ds = bus::decode_wake(str_of(rec.value), w); !ds.ok) {
                return Status::Corrupt("release: the held wake " + rec.key + " does not decode: " + ds.message);
            }
            wakes_.push_back(rec);
        }
        store::Record meta;
        bus::BusState bs;
        if (st_.get_into("bus.meta", "state", meta)) {
            if (const auto ds = bus::decode_meta(str_of(meta.value), bs); !ds.ok) {
                return Status::Corrupt("release: the bus registry does not decode: " + ds.message);
            }
        }
        for (const auto& s : bs.sessions) {
            if (s.archived) archived_.insert(std::to_string(s.id));
        }
        for (const auto& rec : st_.list(kV1GatedMailKind)) {
            bus::BusMessage m;
            if (const auto ds = bus::decode_message(str_of(rec.value), m); !ds.ok) {
                return Status::Corrupt("release: the held message " + rec.key + " does not decode: " + ds.message);
            }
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
        for (const auto& rec : st_.list(kV1GatedEndedWorkKind)) {
            if (!decode_ended_work(store::ByteSpan(rec.value), ended_[rec.key])) {
                return Status::Corrupt("release: the notice of ended work of session " + rec.key + " does not parse");
            }
        }
        std::vector<std::string> sessions;
        for (const auto& [id, o] : owed_) sessions.push_back(id);
        for (const auto& [id, msgs] : held_) {
            if (owed_.count(id) == 0) sessions.push_back(id);
        }
        for (const auto& [id, notice] : ended_) sessions.push_back(id);
        std::sort(sessions.begin(), sessions.end());
        sessions.erase(std::unique(sessions.begin(), sessions.end()), sessions.end());
        for (const std::string& id : sessions) {
            if (const Status s = session(id); !s.ok()) return s;
        }
        return Status::Ok();
    }

    Status commit() {
        if (wakes_.empty() && sessions_.empty() && owed_.empty() && held_.empty() && ended_.empty()) return Status::Ok();  // released
        std::vector<const drivers::SessionSnapshot*> snaps;
        for (const auto& [version, snap] : sessions_) snaps.push_back(&snap);
        // All that says v1's work is v2's is one transaction. A transcript too long for it is written before, where nobody
        // reads it until then (drivers::SessionRecords): a release cut or refused on the way has changed nothing.
        const auto done = transcripts_.commit(snaps, [&](store::Transaction& tx) {
            for (const auto& rec : wakes_) {
                if (auto s = tx.put("bus.wake", rec.key, rec.value, rec.schema); !s.is_ok()) return s;
                if (auto s = tx.erase_if_version(kV1GatedWakeKind, rec.key, rec.version); !s.is_ok()) return s;
            }
            for (const auto& [version, snap] : sessions_) {
                if (auto s = tx.expect_version(std::string(drivers::DriverSessionManager::kSessionKind),
                                               snap.config.session_id, version);
                    !s.is_ok()) {
                    return s;
                }
            }
            for (const auto& [id, o] : owed_) {
                if (auto s = tx.erase(kV1PendingKind, id); !s.is_ok()) return s;
            }
            for (const auto& [id, notice] : ended_) {
                if (auto s = tx.erase(kV1GatedEndedWorkKind, id); !s.is_ok()) return s;
            }
            for (const auto& [session, msgs] : held_) {
                for (const bus::BusMessage& m : msgs) {
                    if (auto s = tx.put("bus.msg", m.id, bytes_of(bus::encode_message(m))); !s.is_ok()) return s;
                    if (auto s = tx.erase(kV1GatedMailKind, m.id); !s.is_ok()) return s;
                }
            }
            return store::Status::ok();
        });
        if (done.code() == store::Status::Code::Uncertain) {
            return Status::Uncertain("release: it is not known whether the v2 store kept the release: " + done.message(),
                                     "do not start v1: v2 may hold what v1 owed. Run the release again: it finds what is "
                                     "left, or nothing, and says so");
        }
        if (!done.is_ok()) return Status::IoError("release: the v2 store refused the release: " + done.message());
        rep_.wakes = wakes_.size();
        rep_.ended_work = ended_.size();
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
        bool move_over = false;
        if (const auto ds = transcripts_.load(rec, snap, move_over); !ds.is_ok()) {
            return Status::Corrupt("release: session " + id + "'s record does not decode: " + ds.message());
        }
        std::deque<Queued> front;
        std::size_t archived_mail = 0;
        if (const auto it = owed_.find(id); it != owed_.end()) {
            const Owed& o = it->second;
            if (o.open_turn != 0) {
                // Cut, and its RETURNED owed, exactly as v2's restart recovery cuts one (the same code): here, so that v2's
                // first start has no session's record to write again. A turn v2 opened itself and never closed is cut with
                // it; v1's is owed as one more.
                if (snap.open_turn == 0) {
                    snap.open_turn = o.open_turn;
                    snap.next_turn = std::max(snap.next_turn, o.open_turn + 1);
                } else {
                    ++snap.return_owed;
                }
                snap.cut_by_restart();
                ++rep_.open_turns;
            }
            // As v1's own start (src/server/supervisor.cpp, the constructor): the request a turn that was open had been
            // continuing is not sent again, for it may have run already; one still to be continued goes, told so; and an
            // AI that was working with no turn open is owed the word that it was interrupted. Cut at work, in a turn or
            // out of one, it is told to go on, ahead of what waits: the turn is cut here, so v2's restart recovery finds
            // none to say it for. Not one the person stopped, and once: v1 may have said it already.
            const bool told = (!o.waiting.empty() && o.waiting.front() == kV1SwitchedPrompt) ||
                              std::find(o.waiting.begin(), o.waiting.end(), kV1InterruptedPrompt) != o.waiting.end();
            if (o.open_turn == 0 && !o.continuation.empty()) {
                const bool limited = held_at_limit(o, snap);
                if (o.goal_turn != 0) {
                    front.push_back(goal_command(o.continuation, true));
                    front.back().unfinished = limited;
                } else if (limited) {
                    front.push_back(Queued{o.continuation, v1_bus_prompt(o.continuation), false, true});
                    front.back().source = kV1ContinuedSource;
                    front.back().unfinished = true;     // v2 puts the words to continue before it as it goes
                } else {
                    front.push_back(Queued{std::string(kV1ContinueNote) + o.continuation, v1_bus_prompt(o.continuation),
                                           false, true});
                    front.back().source = kV1ContinuedSource;
                }
                ++rep_.shown_prompts;
            } else if ((o.open_turn != 0 || o.working != 0) && !told) {
                if (o.open_turn == 0) {
                    // In the words v2's own restart recovery uses (DriverSessionManager::recover_from_store).
                    ++snap.return_owed;
                    snap.last_return_notice = "RETURNED: nexus-server restarted before your previous driver/turn ended; verify background work.";
                    ++rep_.interrupted;
                }
                if (!snap.stopped_by_person) front.push_back(Queued{std::string(kV1InterruptedPrompt), false, true});
            }
            for (std::size_t i = 0; i < o.waiting.size(); ++i) {
                const std::string& p = o.waiting[i];
                if (p.compare(0, kV1PendingGoalClear.size(), kV1PendingGoalClear) == 0) {
                    // The person's stop ended the goal, and the harness is told so before their next prompt: v2's own mark for it.
                    snap.goal_clear_owed = drivers::harness_holds_goals(snap.config.harness);
                    snap.goal.clear();
                    snap.goal_next_ms = 0;
                    continue;
                }
                if (o.waiting_goals.count(i) != 0) {
                    front.push_back(goal_command(p, true));
                    ++rep_.shown_prompts;
                    continue;
                }
                // The server's own words are no person's prompt. An AI is not told to go on with work the person stopped
                // (v1 erases that word when the person's prompt ends the stop: Supervisor::prompt).
                if (p == kV1InterruptedPrompt && snap.stopped_by_person) continue;
                if (p == kV1InterruptedPrompt || p == kV1SwitchedPrompt) {
                    front.push_back(Queued{p, false, true});
                    continue;
                }
                front.push_back(Queued{p, v1_bus_prompt(p), false, true});
                front.back().source = v1_waiting_source(i);
                ++rep_.shown_prompts;
            }
            for (std::size_t i = 0; i < o.queued.size(); ++i) {
                const std::string& p = o.queued[i];
                front.push_back(o.queued_goals.count(i) != 0 ? goal_command(p, false) : Queued{p, v1_bus_prompt(p), false, false});
                ++rep_.person_prompts;
            }
        }
        // A held message's entry stays where v1 shows it, and says which message it is: given, it is not shown again
        // (DriverSessionManager::leave_out_shown).
        if (const auto it = held_.find(id); it != held_.end() && archived_.count(id) != 0) {
            for (bus::BusMessage& m : it->second) {
                // v1 keeps it with the archived session; so does the bus, which gives nothing to one.
                m.stage = bus::MessageStage::Held;
                m.hold_reason = "the session it was sent to is archived";
                ++archived_mail;
            }
            if (archived_mail != 0) {
                rep_.notices.push_back("session " + id + " is archived: " + std::to_string(archived_mail) +
                                       " message" + (archived_mail == 1 ? "" : "s") + " v1 held for it stay held");
            }
        }
        // Told once: a v2 that ran before the release may have queued the same word for a cut turn of its own.
        const auto go_on = [](const Queued& q) { return q.is_wake && q.text == kV1InterruptedPrompt; };
        if (std::any_of(front.begin(), front.end(), go_on)) {
            snap.queue.erase(std::remove_if(snap.queue.begin(), snap.queue.end(), go_on), snap.queue.end());
        }
        if (const auto it = ended_.find(id); it != ended_.end()) {
            // A driver v2 had started on the import and never saw end is cut with it.
            if (snap.open_turn != 0 || snap.durable_live) snap.cut_by_restart();
            if (snap.ended.empty()) snap.ended = it->second;
            else snap.ended.note(it->second.lines, snap.next_turn);
        }
        // v1's owed work is older than anything v2 queued for the session since the import: it goes first.
        for (auto q = front.rbegin(); q != front.rend(); ++q) snap.queue.push_front(std::move(*q));
        sessions_.emplace_back(rec.version, std::move(snap));
        ++rep_.sessions;
        return Status::Ok();
    }

    store::Store& st_;
    drivers::SessionRecords transcripts_;
    GateReport& rep_;
    std::vector<store::Record> wakes_;
    std::set<std::string> archived_;
    std::map<std::string, std::vector<bus::BusMessage>> held_;
    std::map<std::string, Owed> owed_;
    std::map<std::string, drivers::EndedWorkNotice> ended_;  // by session
    std::vector<std::pair<std::uint64_t, drivers::SessionSnapshot>> sessions_;   // each with the version it was read at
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
    raise_open_file_limit();
    V1Lock lock;
    if (const Status s = lock.take(opts.from); !s.ok()) return s;
    if (opts.observer) opts.observer->on_step("locked", nullptr);

    WroteStore wrote;
    if (const Status s = v1_as_imported(*os, opts, report.notices, wrote); !s.ok()) return s;
    GateReport rep;
    rep.notices = report.notices;
    if (const Status s = window_since(*os, opts, rep.notices); !s.ok()) return s;

    // An import that wrote no records (a v1 with neither a session store nor notes) held nothing back. One that did, and
    // whose store is gone, is no import any more.
    struct stat sst {};
    const bool no_store = ::lstat((opts.to + "/store").c_str(), &sst) != 0;
    if (no_store && errno != ENOENT) return Status::IoError("release: lstat " + opts.to + "/store: " + std::strerror(errno));
    if (no_store) {
        if (!wrote.none) {
            return Status::Refused("release: the v2 store this import wrote, " + opts.to + "/store, is not there", kImportAgain);
        }
        report = std::move(rep);
        return Status::Ok();
    }
    // The very store of this import, whole: one made anew in its place, another import's, or one that lost its end has no
    // work of v1's in it, or not all, and to call that released would lose it. Looked at read only first: an open to write mends
    // what it can of a damaged log and goes on from there, and what was lost would not be seen by its sequence.
    std::unique_ptr<store::Store> st;
    for (const bool look : {true, false}) {
        st.reset();
        store::OpenOptions so;
        so.create_if_missing = false;
        so.read_only = look;
        store::RecoveryReport found;
        if (const auto s = store::Store::open(opts.store_fs != nullptr ? *opts.store_fs : *os, opts.to + "/store", so, st, &found); !s.is_ok()) {
            return Status::Refused("release: the v2 store does not open (a v2 engine that has it open holds it): " +
                                   s.message());
        }
        if (found.truncated_tail_bytes != 0) {
            return Status::Refused("release: the v2 store in " + opts.to + "/store has " + std::to_string(found.truncated_tail_bytes) +
                                       " bytes at its end that are no saved change: the import left none", kImportAgain);
        }
        if (!found.notice.empty()) {
            return Status::Refused("release: the v2 store in " + opts.to + "/store lost saved changes (" + found.notice + ")", kImportAgain);
        }
        std::string server;
        if (const Status s = v2_server_of(*st, server); !s.ok()) return s;
        // One with no conversation is given its server's id by v2's first open, which its hold outlives (import_hold.h).
        const bool same = wrote.server == "-" ? server.empty() || st->get(engine::kImportHoldKind, engine::kImportHoldKey).has_value()
                                              : server == wrote.server;
        if (wrote.server.empty() || !same || st->seq() < wrote.seq) {
            return Status::Refused("release: the v2 store in " + opts.to + "/store is not the one this import wrote, or not all of it (the "
                                   "receipt has sequence " + std::to_string(wrote.seq) + " of server " + wrote.server + ", the store " +
                                   std::to_string(st->seq()) + " of " + (server.empty() ? std::string("none") : server) + ")", kImportAgain);
        }
    }
    if (opts.opened) opts.opened(*st);
    Release r(*st, rep, opts.piece_bytes);
    if (const Status s = r.build(); !s.ok()) return s;
    if (const Status s = r.commit(); !s.ok()) return s;
    if (opts.observer) opts.observer->on_step("committed", st.get());
    // As the import: a snapshot at the end. The release stands without it.
    if (const auto s = st->compact(); !s.is_ok()) rep.notices.push_back("the store was released, and its snapshot was not written: " + s.message());
    if (const auto s = st->close(); !s.is_ok()) {
        return Status::IoError("release: the v2 store did not close after the release: " + s.message());
    }
    report = std::move(rep);
    return Status::Ok();
#endif
}

}  // namespace nexus::app::migration
