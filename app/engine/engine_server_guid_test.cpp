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

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>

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

}  // namespace

int main() {
    namespace fs = std::filesystem;
    const ScopedUniqueTempDir tmp_guard("nexus_server_guid_test");
    const fs::path tmp = tmp_guard.path;
    const std::string builtin(nexus::app::engine::kBuiltinDefaultServerGuid);
    std::string err;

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
    const std::string explicit_id = "11111111-2222-4333-8444-555555555555";
    const std::string c1 = open_and_read_guid(dir_c, "11111111-2222-4333-8444-555555555555", err);
    check(c1 == explicit_id, "explicit config id seeds a fresh store, lower-cased as stored");
    const std::string c2 = open_and_read_guid(dir_c, "", err);
    check(c2 == explicit_id, "explicit id is kept on later starts");
    const std::string c3 = open_and_read_guid(dir_c, "22222222-3333-4444-8555-666666666666", err);
    check(c3 == explicit_id, "stored id wins over a differing explicit id");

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
    {
        auto store = open_raw_store(dir_f);
        const std::string session = "{\"global_id\":\"" + f1 +
            ".1\",\"session_id\":\"1\",\"ai_name\":\"emma\",\"harness\":\"claude\"}";
        const auto put = store->transact([&](nexus::app::store::Transaction& tx) {
            return tx.put("driver_session", "1",
                          nexus::app::store::Bytes(session.begin(), session.end()));
        });
        check(put.is_ok(), "driver session record seeded");
    }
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
        const std::string legacy = nexus::app::bus::encode_state(nexus::app::bus::BusState{});
        const auto put = store->transact([&](nexus::app::store::Transaction& tx) {
            return tx.put("bus_state", "primary",
                          nexus::app::store::Bytes(legacy.begin(), legacy.end()));
        });
        check(put.is_ok(), "legacy seed record written");
    }
    const std::string g1 = open_and_read_guid(dir_g, "", err);
    check(!g1.empty(), "legacy-only home opens and mints");
    const std::string g2 = open_and_read_guid(dir_g, "", err);
    check(g2 == g1 && !g1.empty(), "legacy-only home keeps its minted id");

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("server guid: minted once, kept across starts, default refused\n");
    return 0;
}
