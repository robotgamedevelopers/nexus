// Swap 6.2, offline bench only. No home lookup, launch units, sockets, providers or cutover.
// Run with ctest -V -R '^app_migration_shadow_run$' for the two fixture receipts.
#include "../importer.h"
#include "../../store/store.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>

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

struct Layout {
    fs::path state, socket;
    std::string server, client;
};

// This is a plan check for the fixed fixture names. Marker files stand in for socket paths.
bool separate(const Layout& old, const Layout& next) {
    const std::set<std::string> labels{old.server, old.client, next.server, next.client};
    return old.state.parent_path() == next.state.parent_path() && old.state != next.state &&
           old.socket.parent_path() == old.state / "server" && next.socket.parent_path() == next.state &&
           labels.size() == 4 && !labels.count("");
}

void run(const char* stage) {
    Sandbox fixture;
    const Layout old{fixture.root / ".nexus", fixture.root / ".nexus/server/server.sock",
                     "com.robotgamedevelopers.nexus-server", "com.robotgamedevelopers.nexus-client"};
    const Layout next{fixture.root / ".nexus-v2", fixture.root / ".nexus-v2/server.sock",
                      "bench.shadow.server", "bench.shadow.client"};
    require(separate(old, next), "overlapping fixture names");
    require(!separate(old, {old.state, old.socket, next.server, next.client}), "missed state reuse");
    require(!separate(old, {next.state, old.socket, next.server, next.client}), "missed socket reuse");
    require(!separate(old, {next.state, next.socket, next.server, old.client}), "missed client reuse");
    require(!separate(old, {next.state, next.socket, old.server, next.client}), "missed server reuse");

    const auto from = old.state / "server";
    const std::string accounts = R"({"version":3,"owner":"casey","accounts":[{"name":"acct-north","provider":"claude","billing":"subscription"}]})";
    const std::string ais = R"({"version":2,"ais":[{"name":"alder","accounts":["acct-north"],"admin":true},{"name":"birch","accounts":["acct-north"],"admin":false}]})";
    write_file(from / "nexus-config/accounts.json", accounts);
    write_file(from / "nexus-config/ais.json", ais);
    write_file(from / "store/snapshot", "original");
    write_file(old.socket, "v1 placeholder");
    write_file(old.state / "labels", old.server + "\n" + old.client);
    const auto before = snapshot(old.state);
    const auto unchanged = [&] { return before == snapshot(old.state); };

    migration::ImportOptions opts;
    opts.from = from.string();
    opts.to = next.state.string();
    migration::ImportReport report;
    const auto status = migration::run_import(opts, report);
    require(status.ok(), "import: " + status.message);
    require(unchanged(), "v1 changed during import");
    require(migration::check_state_dir_openable(opts.to).ok(), "incomplete import");
    require(read_file(next.state / "nexus-config/ais.json") == ais &&
            read_file(next.state / "nexus-config/accounts.json") == accounts, "roster mismatch");
    write_file(next.socket, "v2 placeholder");
    write_file(next.state / "labels", next.server + "\n" + next.client);

    // One pair of synthetic work records per logical hour in the same A2 directory the engine opens.
    auto disk = store::make_os_fs();
    const auto path = (next.state / "store").string();
    std::unique_ptr<store::Store> db;
    require(store::Store::open(*disk, path, {}, db).is_ok(), "open shadow store");
    constexpr int hours = 48;
    for (int hour = 1; hour <= hours; ++hour) {
        const auto key = std::to_string(hour);
        require(db->transact([&](store::Transaction& tx) {
            const auto first = tx.put("alder", key, {'p', 'i', 'n', 'g'});
            return first.is_ok() ? tx.put("birch", key, {'p', 'o', 'n', 'g'}) : first;
        }).is_ok(), "shadow write " + key);
        require(unchanged(), "v1 changed at hour " + key);
    }
    require(db->close().is_ok(), "close shadow store");
    db.reset();
    require(store::Store::open(*disk, path, {}, db).is_ok(), "reopen shadow store");
    for (int hour = 1; hour <= hours; ++hour) {
        const auto key = std::to_string(hour);
        const auto a = db->get("alder", key);
        const auto b = db->get("birch", key);
        require(a && b && a->value == store::Bytes{'p', 'i', 'n', 'g'} &&
                b->value == store::Bytes{'p', 'o', 'n', 'g'}, "missing shadow work " + key);
    }
    require(db->close().is_ok() && unchanged(), "v1 changed or shadow close failed");

    // Negative control on a disposable copy, outside the measured interval.
    const auto control = fixture.root / "control";
    fs::copy(old.state, control, fs::copy_options::recursive);
    const auto baseline = snapshot(control);
    const auto file = control / "server/store/snapshot";
    const auto stamp = fs::last_write_time(file);
    write_file(file, "modified");
    fs::last_write_time(file, stamp);
    require(snapshot(control) != baseline, "missed equal-length overwrite");
    std::printf("shadow fixture=%s logical_hours=%d records_reopened=%d v1_entries_unchanged=%zu "
                "state=.nexus-v2 socket=server.sock(placeholder) labels=%s,%s live=false\n",
                stage, hours, hours * 2, before.size(), next.server.c_str(), next.client.c_str());
}
} // namespace

int main() {
    try {
        run("fleet-mac");
        run("home");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "shadow fixture failed: %s\n", error.what());
        return 1;
    }
}
