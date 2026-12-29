// Row 3.2: a server id is generated at first start and kept, and the built-in default is refused.
//
// - first start on a fresh state dir mints a random GUID and persists it before anything
//   stamps records with it (later starts read it back)
// - two state dirs mint two different GUIDs
// - an explicit non-default EngineConfig id (any case) seeds a fresh store and is kept;
//   a stored id wins over a differing explicit one
// - a store whose bus meta already holds the built-in default is refused at open, by name
// - a bus meta that is present but unreadable (corrupt, or written by a newer build) is
//   refused, never minted over: sessions stay put, the store's bytes are unchanged, and
//   after repair the engine opens with the original id
#include "engine/engine.h"

#include "drivers/json.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace {

struct ScopedUniqueTempDir {
    std::filesystem::path path;
    explicit ScopedUniqueTempDir(const char* prefix) {
        std::error_code ec;
        // Inside the test's own working directory, per the roadmap's test rules.
        const std::filesystem::path base = std::filesystem::current_path(ec);
#if !defined(_WIN32)
        std::string tmpl = (base / (std::string(prefix) + "-XXXXXX")).string();
        if (char* created = ::mkdtemp(tmpl.data())) {
            path = created;
            return;
        }
#endif
        static std::atomic<std::uint64_t> seq{0};
        const auto now = static_cast<std::uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
#if defined(_WIN32)
        const auto pid = static_cast<std::uint64_t>(::_getpid());
#else
        const auto pid = static_cast<std::uint64_t>(::getpid());
#endif
        path = base / (std::string(prefix) + "-" + std::to_string(pid) + "-" +
                       std::to_string(now) + "-" + std::to_string(++seq));
        std::filesystem::create_directories(path, ec);
    }
    ~ScopedUniqueTempDir() {
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }
    ScopedUniqueTempDir(const ScopedUniqueTempDir&) = delete;
    ScopedUniqueTempDir& operator=(const ScopedUniqueTempDir&) = delete;
};

int failures = 0;

void check(bool cond, const char* what) {
    if (!cond) {
        std::fprintf(stderr, "CHECK failed: %s\n", what);
        ++failures;
    }
}

// Opens an engine on `dir` with the given config id (empty: leave the config default),
// returning the effective server id, or "" with `error` set when open fails.
std::string open_and_read_guid(const std::string& dir, const std::string& cfg_guid, std::string& error) {
    nexus::app::engine::EngineConfig cfg;
    cfg.state_dir = dir;
    if (!cfg_guid.empty()) cfg.server_guid = cfg_guid;
    nexus::app::engine::UnifiedServerEngine eng(cfg);
    if (const auto st = eng.open(false); !st.ok()) {
        error = st.what;
        return {};
    }
    error.clear();
    const std::string guid = eng.server_guid();
    check(eng.bus().snapshot().server_guid == guid, "bus state holds the effective server id");
    eng.close();
    check(eng.server_guid().empty(), "server id is cleared by close/reopen");
    return guid;
}

std::unique_ptr<nexus::app::store::Store> open_raw_store(const std::string& dir) {
    std::error_code ec;
    std::filesystem::create_directories(dir + "/store", ec);
    // The store borrows its Fs; keep one alive for every raw store in this test.
    static nexus::app::store::Fs* fs_keep = nexus::app::store::make_os_fs().release();
    auto& fsx = *fs_keep;
    nexus::app::store::OpenOptions opts;
    opts.create_if_missing = true;
    std::unique_ptr<nexus::app::store::Store> store;
    const auto st = nexus::app::store::Store::open(fsx, dir + "/store", opts, store);
    check(st.is_ok(), "raw store opens");
    return store;
}

std::string read_meta(const std::string& dir) {
    auto store = open_raw_store(dir);
    if (!store) return {};
    nexus::app::store::Record rec;
    if (!store->get_into("bus.meta", "state", rec)) return {};
    return {reinterpret_cast<const char*>(rec.value.data()), rec.value.size()};
}

void write_meta(const std::string& dir, const std::string& bytes) {
    auto store = open_raw_store(dir);
    if (!store) return;
    const auto put = store->transact([&](nexus::app::store::Transaction& tx) {
        return tx.put("bus.meta", "state", nexus::app::store::Bytes(bytes.begin(), bytes.end()));
    });
    check(put.is_ok(), "raw store accepts a meta record");
}

std::string read_record(const std::string& dir, const char* kind, const char* key) {
    auto store = open_raw_store(dir);
    if (!store) return {};
    nexus::app::store::Record rec;
    if (!store->get_into(kind, key, rec)) return {};
    return {reinterpret_cast<const char*>(rec.value.data()), rec.value.size()};
}

// A driver session record written the way serialize_session writes it: a JSON
// object whose keys dump in sorted order (global_id is not the first key).
std::string make_session_record(const std::string& global_id) {
    nexus::app::drivers::JsonValue::Object o;
    o["global_id"] = global_id;
    o["session_id"] = "1";
    o["ai_name"] = "emma";
    o["harness"] = "claude";
    o["account"] = "emma@example";
    return nexus::app::drivers::JsonValue(std::move(o)).dump();
}

void seed_session(const std::string& dir, const std::string& global_id) {
    auto store = open_raw_store(dir);
    if (!store) return;
    const std::string session = make_session_record(global_id);
    const auto put = store->transact([&](nexus::app::store::Transaction& tx) {
        return tx.put("driver_session", "1",
                      nexus::app::store::Bytes(session.begin(), session.end()));
    });
    check(put.is_ok(), "driver session record seeded");
}

// A real engine creates the home. Stand in for a later build only at the
// Store boundary, using its encoder for both the live journal and snapshot.
// An explicit migration can require reader 2. Ordinary additive updates must
// still open in the old engine and preserve the newer record.
void rollback_day(const std::string& dir, bool snapshot, bool breaking) {
    namespace store = nexus::app::store;
    std::string err;
    const auto guid = open_and_read_guid(dir, "", err);
    check(!guid.empty(), "pre-update server starts");
    if (guid.empty()) return;
    const auto meta = read_meta(dir);
    check(!meta.empty(), "pre-update identity persisted");
    const std::string path = dir + "/store";
    auto disk = store::make_os_fs();
    store::OpenOptions opts;
    opts.create_if_missing = false;
    opts.auto_compact_bytes = 0;
    opts.manifest.store_major = 2;
    const store::SchemaVersion version = breaking ? store::SchemaVersion{2, 0, 2}
                                                  : store::SchemaVersion{1, 1, 1};
    opts.manifest.kinds["test.draft"] = version;
    opts.manifest.enforce_additive_writes = !breaking;
    const std::string text = "half typed in the newer build";
    const store::Bytes draft(text.begin(), text.end());
    std::unique_ptr<store::Store> newer;
    check(store::Store::open(*disk, path, opts, newer).is_ok(), "new reader opens original home");
    if (!newer) return;
    check(newer->transact([&](store::Transaction& tx) {
        return tx.put("test.draft", "tab1", draft, version);
    }).is_ok(), "new writer commits the versioned draft");
    if (snapshot) check(newer->compact().is_ok(), "new writer snapshots the home");
    const auto seq = newer->seq();
    check(newer->close().is_ok(), "new writer closes");
    newer.reset();

    const auto files = [&]() {
        std::vector<std::string> names;
        std::map<std::string, store::Bytes> image;
        check(disk->list(path, names).is_ok(), "list the synthetic store");
        for (const auto& name : names) {
            check(disk->read_whole(path + "/" + name, image[name]).is_ok(), "read store file");
        }
        return image;
    };
    const auto before = files();
    check(before.count(snapshot ? "snapshot" : "log") == 1, "the requested medium exists");
    {
        nexus::app::engine::EngineConfig cfg;
        cfg.state_dir = dir;
        nexus::app::engine::UnifiedServerEngine old(cfg);
        const auto st = old.open(false);
        std::printf("rollback %s %s: open=%d open_refused=%d %s\n",
                    snapshot ? "snapshot" : "journal", breaking ? "breaking" : "additive",
                    int(st.ok()), int(old.open_refused()), st.what.c_str());
        check(!old.open_refused(), "a different build can open this home");
        if (breaking) {
            check(!st.ok() && st.what.find(snapshot ? "requires reader major 2" : "newer build")
                                  != std::string::npos, "old engine explains incompatible store");
        } else {
            check(st.ok() && old.server_guid() == guid, "additive rollback keeps the same home");
        }
        old.close();
    }
    if (breaking) check(files() == before, "failed rollback changes no store file");
    check(store::Store::open(*disk, path, opts, newer).is_ok(), "new reader can return after rollback");
    if (!newer) return;
    if (breaking) {
        check(newer->seq() == seq, "refused rollback did not advance the journal");
        const auto identity = newer->get("bus.meta", "state");
        check(identity && std::string(identity->value.begin(), identity->value.end()) == meta,
              "pre-update identity survives failed rollback");
    }
    const auto saved = newer->get("test.draft", "tab1");
    check(saved && saved->value == draft && saved->schema == version,
          "new reader recovers exact draft and version after rollback");
    check(newer->close().is_ok(), "returning writer closes");
}

}  // namespace

int main() {
    namespace fs = std::filesystem;
    const ScopedUniqueTempDir tmp_guard("nexus_server_guid_test");
    const fs::path tmp = tmp_guard.path;
    const std::string builtin(nexus::app::engine::kBuiltinDefaultServerGuid);
    std::string err;

    rollback_day((tmp / "add-log").string(), false, false);
    rollback_day((tmp / "add-snapshot").string(), true, false);
    rollback_day((tmp / "new-log").string(), false, true);
    rollback_day((tmp / "new-snapshot").string(), true, true);

    // First start mints a random id and keeps it across a restart on the same store.
    const std::string dir_a = (tmp / "a").string();
    const std::string a1 = open_and_read_guid(dir_a, "", err);
    check(!a1.empty(), "first start on a fresh store opens");
    check(nexus::app::bus::is_guid_shape(a1), "minted id has GUID shape");
    check(a1 != builtin, "minted id is not the built-in default");
    const std::string a2 = open_and_read_guid(dir_a, "", err);
    check(a2 == a1, "second start on the same store reads back the same id");

    // A second store mints a different id.
    const std::string dir_b = (tmp / "b").string();
    const std::string b1 = open_and_read_guid(dir_b, "", err);
    check(!b1.empty() && b1 != a1, "two stores mint two different ids");

    // An explicit non-default id seeds a fresh store (in any case) and is kept afterwards;
    // a differing explicit id later does not replace the stored one.
    const std::string dir_c = (tmp / "c").string();
    const std::string explicit_id = "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee";
    const std::string c1 = open_and_read_guid(dir_c, "AAAAAAAA-BBBB-CCCC-DDDD-EEEEEEEEEEEE", err);
    check(c1 == explicit_id, "explicit config id seeds a fresh store, lower-cased as stored");
    const std::string c2 = open_and_read_guid(dir_c, "", err);
    check(c2 == explicit_id, "explicit id is kept on later starts");
    const std::string c3 = open_and_read_guid(dir_c, "22222222-3333-4444-8555-666666666666", err);
    check(c3 == explicit_id, "stored id wins over a differing explicit id");

    // The built-in default written in upper case, from config or from the store, is
    // still the built-in default: config mints instead, the store is refused.
    const std::string dir_c2 = (tmp / "c2").string();
    const std::string c4 = open_and_read_guid(dir_c2, "0193A2B4-7C8D-7000-8000-000000000001", err);
    check(!c4.empty() && nexus::app::bus::ascii_lower(c4) != builtin,
          "upper-case default in config is treated as no id and mints");
    const std::string dir_c3 = (tmp / "c3").string();
    {
        nexus::app::bus::BusState seeded;
        seeded.server_guid = "0193A2B4-7C8D-7000-8000-000000000001";
        write_meta(dir_c3, nexus::app::bus::encode_meta(seeded));
    }
    const std::string c5 = open_and_read_guid(dir_c3, "", err);
    check(c5.empty() && err.find("built-in default") != std::string::npos,
          "upper-case default in the store is refused");

    // A misshapen explicit id is refused before anything is persisted.
    const std::string dir_i = (tmp / "i").string();
    const std::string i1 = open_and_read_guid(dir_i, "not-a-guid", err);
    check(i1.empty() && err.find("is not a GUID") != std::string::npos,
          "misshapen explicit id is refused");
    check(read_meta(dir_i).empty(), "misshapen-id refusal persists nothing");

    // Driver sessions already stamped with an id, and no stored id to read: the open
    // refuses instead of minting over them (which would quarantine every session).
    const std::string stamped_guid = "12345678-9abc-def0-1234-56789abcdef0";
    const std::string dir_h = (tmp / "h").string();
    seed_session(dir_h, stamped_guid + ".1");
    const std::string h_before = read_record(dir_h, "driver_session", "1");
    check(!h_before.empty(), "stamped session fixture written");
    const std::string h1 = open_and_read_guid(dir_h, "", err);
    check(h1.empty() && err.find("driver sessions stamped") != std::string::npos,
          "stamped sessions with no stored id refuse the open");
    check(read_record(dir_h, "driver_session", "1") == h_before,
          "stamped-session refusal leaves the store bytes unchanged");
    check(read_meta(dir_h).empty(), "stamped-session refusal persists nothing");
    {
        auto store = open_raw_store(dir_h);
        check(store->list("driver_session_quarantined").empty(),
              "stamped-session refusal quarantines nothing");
    }
    const std::string dir_h2 = (tmp / "h2").string();
    seed_session(dir_h2, builtin + ".1");
    const std::string h2 = open_and_read_guid(dir_h2, "", err);
    check(h2.empty() && err.find("built-in default") != std::string::npos,
          "sessions stamped with the built-in default refuse by name");

    // A store already holding the built-in default is refused at open, by name, and its
    // bytes are unchanged by the refusal.
    const std::string dir_d = (tmp / "d").string();
    const std::string d0 = open_and_read_guid(dir_d, "", err);
    check(!d0.empty(), "seed engine opens on a fresh store");
    {
        nexus::app::bus::BusState seeded;
        const std::string meta = read_meta(dir_d);
        check(nexus::app::bus::decode_meta(meta, seeded).ok, "seed meta decodes");
        seeded.server_guid = builtin;
        write_meta(dir_d, nexus::app::bus::encode_meta(seeded));
    }
    const std::string d_bytes_before = read_meta(dir_d);
    const std::string d1 = open_and_read_guid(dir_d, "", err);
    check(d1.empty(), "store holding the built-in default does not open");
    check(err.find("built-in default") != std::string::npos,
          "refusal message names the built-in default");
    check(read_meta(dir_d) == d_bytes_before, "refusal leaves the store bytes unchanged");

    // A home whose bus meta predates a stored id: the first open mints and persists, so
    // the next start reads back the same id (never a second mint).
    const std::string dir_e = (tmp / "e").string();
    write_meta(dir_e, nexus::app::bus::encode_meta(nexus::app::bus::BusState{}));
    const std::string e1 = open_and_read_guid(dir_e, "", err);
    check(!e1.empty(), "home with an empty stored id opens");
    const std::string e2 = open_and_read_guid(dir_e, "", err);
    check(e2 == e1 && !e1.empty(), "minted id on an existing home is persisted and kept");

    // An unreadable bus meta (corrupt, then written by a newer build) is refused, never
    // minted over: driver sessions stay put, nothing is quarantined, the store's bytes are
    // unchanged, and after repair the engine opens with the original id.
    const std::string dir_f = (tmp / "f").string();
    const std::string f1 = open_and_read_guid(dir_f, "", err);
    check(!f1.empty(), "session seed engine opens");
    seed_session(dir_f, f1 + ".1");
    const std::string good_meta = read_meta(dir_f);
    write_meta(dir_f, "bad");
    const std::string f2 = open_and_read_guid(dir_f, "", err);
    check(f2.empty(), "corrupt bus meta does not open");
    check(err.find("unreadable") != std::string::npos, "corruption refusal says unreadable");
    check(read_meta(dir_f) == "bad", "corruption refusal leaves the store bytes unchanged");
    {
        auto store = open_raw_store(dir_f);
        check(store->list("driver_session").size() == 1, "driver session record survives");
        check(store->list("driver_session_quarantined").empty(), "nothing was quarantined");
    }
    std::string newer_meta = good_meta;
    const auto ver = newer_meta.find("NXBUS\t2\n");
    check(ver != std::string::npos, "written meta carries a version marker");
    if (ver != std::string::npos) newer_meta[ver + 6] = '3';
    write_meta(dir_f, newer_meta);
    const std::string f3 = open_and_read_guid(dir_f, "", err);
    check(f3.empty(), "newer-version bus meta does not open");
    check(err.find("unreadable") != std::string::npos, "newer-version refusal says unreadable");
    check(read_meta(dir_f) == newer_meta, "newer-version refusal leaves the store bytes unchanged");
    write_meta(dir_f, good_meta);
    const std::string f4 = open_and_read_guid(dir_f, "", err);
    check(f4 == f1, "after repair the engine opens with the original id");
    {
        nexus::app::engine::EngineConfig cfg;
        cfg.state_dir = dir_f;
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        check(eng.open(false).ok(), "repaired engine reopens for session count");
        check(eng.store().list("driver_session").size() == 1,
              "driver session record survives the repaired open");
        check(eng.store().list("driver_session_quarantined").empty(),
              "repaired open quarantines nothing");
        eng.close();
    }

    // A legacy-only home (single bus_state record, no stored id): the first open mints
    // and persists in the legacy format, and the next start reads back the same id.
    const std::string dir_g = (tmp / "g").string();
    {
        auto store = open_raw_store(dir_g);
        nexus::app::bus::BusState seeded;
        nexus::app::bus::BusMessage msg;
        msg.seq = 1;
        msg.id = "m1";
        msg.from_ai = "emma";
        msg.to_ai = "aurora";
        msg.subject = "legacy";
        msg.body = "keep me";
        seeded.messages.push_back(msg);
        nexus::app::bus::ScheduledWake wake;
        wake.id = "w1";
        wake.author_ai = "emma";
        wake.target_ai = "emma";
        wake.subject = "legacy wake";
        seeded.wakes.push_back(wake);
        nexus::app::bus::BoardNote note;
        note.id = "n1";
        note.author_ai = "emma";
        note.text = "legacy note";
        seeded.board.push_back(note);
        const std::string legacy = nexus::app::bus::encode_state(seeded);
        const auto put = store->transact([&](nexus::app::store::Transaction& tx) {
            return tx.put("bus_state", "primary",
                          nexus::app::store::Bytes(legacy.begin(), legacy.end()));
        });
        check(put.is_ok(), "legacy seed record written");
    }
    std::string g1;
    {
        nexus::app::engine::EngineConfig cfg;
        cfg.state_dir = dir_g;
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        check(eng.open(false).ok(), "legacy-only home opens and mints");
        g1 = eng.server_guid();
        const auto snap = eng.bus().snapshot();
        check(snap.messages.size() == 1 && snap.wakes.size() == 1 && snap.board.size() == 1,
              "legacy message, wake and board note survive the open");
        check(snap.server_guid == g1 && !g1.empty(), "legacy snapshot holds the minted id");
        nexus::app::store::Record rec;
        check(!eng.store().get_into("bus_state", "primary", rec),
              "legacy record was migrated away");
        check(eng.store().get_into("bus.meta", "state", rec), "bus.meta exists after migration");
        nexus::app::bus::BusState migrated;
        check(nexus::app::bus::decode_meta(
                  std::string(rec.value.begin(), rec.value.end()), migrated)
                      .ok &&
                  migrated.server_guid == g1,
              "bus.meta holds the minted id after migration");
        eng.close();
    }
    const std::string g2 = open_and_read_guid(dir_g, "", err);
    check(g2 == g1 && !g1.empty(), "legacy-only home keeps its minted id");

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("server guid: minted once, kept across starts, default refused\n");
    return 0;
}
