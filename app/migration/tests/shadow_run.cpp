// Swap 6.2, offline bench only. No home lookup, launch units, sockets, providers or cutover.
// Run with ctest -V -R '^app_migration_shadow_run$' for the two fixture receipts.
#include "../importer.h"
#include "../../store/store.h"
#include "importer_v1_fixture.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>

#include <unistd.h>

namespace {
namespace fs = std::filesystem;
namespace migration = nexus::app::migration;
namespace store = nexus::app::store;

void require(bool ok, const std::string& what) {
    if (!ok) throw std::runtime_error(what);
}

struct Sandbox {
    fs::path root;
    Sandbox() {
        auto pattern = (fs::current_path() / "shadow-XXXXXX").string();
        require(::mkdtemp(pattern.data()) != nullptr, "create fixture");
        root = pattern;
    }
    ~Sandbox() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

void write_file(const fs::path& path, const std::string& data) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << data;
    out.close();
    require(out.good(), "write fixture");
}

std::string read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    require(in.good(), "open fixture file");
    std::ostringstream bytes;
    bytes << in.rdbuf();
    require(!in.bad() && bytes.str().size() == fs::file_size(path), "read fixture file");
    return bytes.str();
}

// Include the directories, metadata and exact bytes. The fixture has only regular files and directories.
using Snapshot = std::map<fs::path, std::tuple<fs::file_type, fs::perms, fs::file_time_type, std::string>>;

Snapshot snapshot(const fs::path& root) {
    Snapshot result;
    auto record = [&](const fs::path& path) {
        const auto st = fs::symlink_status(path);
        require(fs::is_directory(st) || fs::is_regular_file(st), "unexpected fixture entry");
        result.emplace(path.lexically_relative(root),
                       std::make_tuple(st.type(), st.permissions(), fs::last_write_time(path),
                                       fs::is_directory(st) ? std::string{} : read_file(path)));
    };
    record(root);
    for (const auto& entry : fs::recursive_directory_iterator(root)) record(entry.path());
    return result;
}

void run(bool with_roster) {
    Sandbox fixture;
    const auto old = fixture.root / ".nexus";
    const auto from = old / "server";
    const auto next = fixture.root / ".nexus-v2";
    const auto& accounts = migration::testing::fixture_accounts();
    const auto& ais = migration::testing::fixture_ais();
    if (with_roster) {
        // The importer's own v1: two AIs, their conversations, notes and a note's file.
        migration::testing::make_v1_data(from.string(), migration::testing::fixture_store());
    } else {
        // A v1 that was started and never given an AI: a store with nothing in it.
        const auto empty = migration::encode_v1_snapshot_file(1, migration::encode_v1_snapshot_payload({}));
        write_file(from / "store/snapshot", std::string(empty.begin(), empty.end()));
    }
    const auto before = snapshot(old);
    const auto unchanged = [&] { return before == snapshot(old); };

    migration::ImportOptions opts;
    opts.from = from.string();
    opts.to = next.string();
    migration::ImportReport report;
    const auto status = migration::run_import(opts, report);
    require(status.ok(), "import: " + status.message);
    require(unchanged(), "v1 changed during import");
    require(migration::check_state_dir_openable(opts.to).ok(), "incomplete import");
    const auto check_roster = [&] {
        if (with_roster) {
            require(read_file(next / "nexus-config/ais.json") == ais &&
                    read_file(next / "nexus-config/accounts.json") == accounts, "roster mismatch");
        } else {
            require(!fs::exists(next / "nexus-config/ais.json") &&
                    !fs::exists(next / "nexus-config/accounts.json"), "unexpected roster");
        }
    };
    check_roster();

    // The store library at the path the engine opens (no engine runs), with journal replay and with a compacted snapshot.
    auto disk = store::make_os_fs();
    const auto path = (next / "store").string();
    std::unique_ptr<store::Store> db;
    require(store::Store::open(*disk, path, {}, db).is_ok(), "open shadow store");
    constexpr int transactions = 4;
    for (int i = 1; i <= transactions; ++i) {
        const auto key = std::to_string(i);
        require(db->transact([&](store::Transaction& tx) {
            const auto first = tx.put("shadow", key, store::Bytes(key.begin(), key.end()));
            return first.is_ok() ? tx.put("progress", "last", store::Bytes(key.begin(), key.end())) : first;
        }).is_ok(), "shadow write " + key);
        require(unchanged(), "v1 changed after write " + key);
    }
    if (with_roster) require(db->compact().is_ok(), "compact shadow store");
    require(db->close().is_ok(), "close shadow store");
    db.reset();
    require(unchanged(), "v1 changed during compact or close");

    // A repeated import must leave the newly written v2 data intact.
    const auto saved = snapshot(next);
    migration::ImportReport retry;
    require(migration::run_import(opts, retry).code == migration::StatusCode::Refused, "repeat import accepted");
    require(snapshot(next) == saved && unchanged(), "repeat import changed a tree");

    disk = store::make_os_fs();
    require(store::Store::open(*disk, path, {}, db).is_ok(), "reopen shadow store");
    for (int i = 1; i <= transactions; ++i) {
        const auto key = std::to_string(i);
        const auto record = db->get("shadow", key);
        require(record && record->value == store::Bytes(key.begin(), key.end()), "missing shadow record " + key);
    }
    const auto last = db->get("progress", "last");
    const auto final_key = std::to_string(transactions);
    require(last && last->value == store::Bytes(final_key.begin(), final_key.end()), "lost latest update");
    require(db->close().is_ok(), "close reopened store");
    check_roster();
    require(unchanged(), "v1 changed during reopen");

    // Negative control on a disposable copy, outside the measured interval.
    const auto control = fixture.root / "control";
    fs::copy(old, control, fs::copy_options::recursive);
    const auto baseline = snapshot(control);
    const auto file = control / "server/store/snapshot";
    const auto stamp = fs::last_write_time(file);
    auto bytes = read_file(file);
    bytes.back() = static_cast<char>(bytes.back() ^ 1);
    write_file(file, bytes);
    fs::last_write_time(file, stamp);
    require(snapshot(control) != baseline, "missed equal-length overwrite");
    std::printf("offline shadow roster=%s compact_requested=%s transactions=%d records_verified=%d "
                "repeat_import=refused v1_entries_unchanged=%zu\n",
                with_roster ? "present" : "absent", with_roster ? "yes" : "no",
                transactions, transactions + 1, before.size());
}
} // namespace

int main() {
    try {
        run(false);
        run(true);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "shadow fixture failed: %s\n", error.what());
        return 1;
    }
}
