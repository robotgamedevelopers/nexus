// Row 3.2: a server id is generated at first start and kept, and the built-in default is refused.
//
// - first start on a fresh state dir mints a random GUID and persists it (later starts read it back)
// - two state dirs mint two different GUIDs
// - an explicit non-default EngineConfig id seeds a fresh store and is kept on later starts
// - a store whose bus meta already holds the built-in default is refused at open, by name
#include "engine/engine.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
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
        const std::filesystem::path base = std::filesystem::temp_directory_path(ec);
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
    return guid;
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

    // An explicit non-default id seeds a fresh store and is kept afterwards.
    const std::string dir_c = (tmp / "c").string();
    const std::string explicit_id = "11111111-2222-4333-8444-555555555555";
    const std::string c1 = open_and_read_guid(dir_c, explicit_id, err);
    check(c1 == explicit_id, "explicit config id seeds a fresh store");
    const std::string c2 = open_and_read_guid(dir_c, "", err);
    check(c2 == explicit_id, "explicit id is kept on later starts");

    // A store already holding the built-in default is refused at open, by name. Seed one by
    // opening the engine once (which writes a real bus meta record), then rewriting that
    // record's server_guid to the built-in default through a raw store handle.
    const std::string dir_d = (tmp / "d").string();
    const std::string d0 = open_and_read_guid(dir_d, "", err);
    check(!d0.empty(), "seed engine opens on a fresh store");
    {
        auto fsx = nexus::app::store::make_os_fs();
        std::unique_ptr<nexus::app::store::Store> store;
        const auto st = nexus::app::store::Store::open(*fsx, dir_d + "/store", {}, store);
        check(st.is_ok(), "seed store reopens");
        nexus::app::store::Record rec;
        check(store->get_into("bus.meta", "state", rec), "seed store holds a bus meta record");
        nexus::app::bus::BusState seeded;
        check(nexus::app::bus::decode_meta(
                  std::string(reinterpret_cast<const char*>(rec.value.data()), rec.value.size()),
                  seeded)
                  .ok,
              "seed meta decodes");
        seeded.server_guid = builtin;
        const std::string meta = nexus::app::bus::encode_meta(seeded);
        const auto put = store->transact([&](nexus::app::store::Transaction& tx) {
            return tx.put("bus.meta", "state",
                          nexus::app::store::Bytes(meta.begin(), meta.end()));
        });
        check(put.is_ok(), "seed store accepts the default-guid meta record");
        store.reset();
    }
    const std::string d1 = open_and_read_guid(dir_d, "", err);
    check(d1.empty(), "store holding the built-in default does not open");
    check(err.find("built-in default") != std::string::npos,
          "refusal message names the built-in default");

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("server guid: minted once, kept across starts, default refused\n");
    return 0;
}
