// Roadmap 3.4: a broken script at boot starts the server on the last good bundle, kept in the store.
//
// Unit tests of app/engine/last_good_bundle.{h,cpp} over a real StarlarkHost, a real game tree in this test's own
// working directory, and a real A2 store on the crash-simulating MemFs. No real time, no sockets, no network.
//   1. The kept record: round trip, and every damaged form refused by name.
//   2. A broken tree at boot with a kept good bundle starts on the kept one and says so in the kept bundle's words.
//   3. A broken tree at boot with no kept bundle refuses, by name; with a damaged or uncompilable kept one, too.
//   4. A good boot replaces the kept bundle only after its open succeeded; the same tree is not written again.
//   5. A crash while the kept bundle is being replaced leaves a usable kept bundle.
//   6. A reload on an open server keeps the tree that went live; a refused reload keeps nothing.
#include "app/engine/last_good_bundle.h"
#include "app/store/fs.h"
#include "app/store/store.h"
#include "tests/check.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace engine = nexus::app::engine;
namespace store = nexus::app::store;
namespace starlark = nexus::starlark;
namespace fs = std::filesystem;

namespace {

enum class Tree { Good, Syntax, FailingCheck };

std::string read_text(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream os;
    os << in.rdbuf();
    return os.str();
}

// The shipped wording, so the test checks what the person is really told.
std::string shipped_notice() {
    return read_text(fs::path(NEXUS_REPO_ROOT) / "scripts" / "views" / "boot_notice.star");
}

void write_file(const fs::path& p, const std::string& text) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    {
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        out << text;
    }
    // Move the mtime on without sleeping, so the stat-only fast path sees every edit on a coarse clock.
    static int step = 0;
    const auto t = fs::last_write_time(p, ec);
    if (!ec) fs::last_write_time(p, t + std::chrono::seconds(++step * 2), ec);
}

// A game tree whose bundle_id() answers id. Syntax: does not compile. FailingCheck: compiles, fails its self-check.
// notice_text, when given, is boot_notice.star's text in place of the shipped one.
void write_tree(const fs::path& root, int id, Tree kind, bool with_notice = true, const char* notice_text = nullptr) {
    std::string ping;
    switch (kind) {
    case Tree::Good:
        ping = "def bundle_id():\n    return " + std::to_string(id) +
               "\n\ndef test_bundle_id():\n    if bundle_id() != " + std::to_string(id) +
               ":\n        fail(\"self-check\")\n";
        break;
    case Tree::Syntax:
        ping = "def bundle_id(:\n    return " + std::to_string(id) + "\n";
        break;
    case Tree::FailingCheck:
        ping = "def bundle_id():\n    return " + std::to_string(id) +
               "\n\ndef test_bundle_id():\n    fail(\"the self-check of bundle " + std::to_string(id) + " fails\")\n";
        break;
    }
    write_file(root / "scripts" / "tools" / "ping.star", ping);
    const fs::path notice = root / "scripts" / "views" / "boot_notice.star";
    std::error_code ec;
    if (with_notice) {
        write_file(notice, notice_text ? std::string(notice_text) : shipped_notice());
    } else {
        fs::remove(notice, ec);
    }
}

int live_id(const starlark::StarlarkHost& host) {
    const auto r = host.call("scripts/tools/ping.star", "bundle_id", "[]");
    return r.ok ? std::atoi(r.result_json.c_str()) : -1;
}

std::string kept_sha(const store::Store& s) {
    engine::KeptBundle k;
    std::string why;
    return engine::LastGoodBundle::read_kept(s, k, why) ? k.sha256 : std::string();
}

int kept_id(const store::Store& s) {
    engine::KeptBundle k;
    std::string why;
    if (!engine::LastGoodBundle::read_kept(s, k, why)) return 0;
    starlark::CapabilityHost caps;
    starlark::StarlarkHost host(caps);
    if (!host.load_modules(k.modules).ok) return -1;
    return live_id(host);
}

struct Server {
    starlark::CapabilityHost caps;
    starlark::StarlarkHost host{caps};
    engine::LastGoodBundle last_good;
};

// The packaged floor of these tests: a tree whose bundle_id() answers 7, with the shipped wording.
std::vector<starlark::ModuleSource> test_packaged() {
    return {{"scripts/tools/ping.star", "def bundle_id():\n    return 7\n"},
            {"scripts/views/boot_notice.star", shipped_notice()}};
}

// A floor that does not compile.
std::vector<starlark::ModuleSource> broken_packaged() { return {{"scripts/tools/ping.star", "def bundle_id(:\n"}}; }

struct FloorServer {
    explicit FloorServer(engine::PackagedScripts packaged = &test_packaged) : last_good({}, std::move(packaged)) {}
    starlark::CapabilityHost caps;
    starlark::StarlarkHost host{caps};
    engine::LastGoodBundle last_good;
};

// One boot, open and keep, as the engine does them; answers whether the boot put something live.
bool boot_and_open(store::Store& s, const fs::path& root) {
    Server srv;
    const auto rep = srv.last_good.boot(srv.host, s, root.string());
    srv.last_good.opened();
    const store::Status kept = srv.last_good.keep(s);
    return rep.ok && kept.is_ok();
}

fs::path fresh(const std::string& name) {
    const fs::path p = fs::current_path() / name;
    std::error_code ec;
    fs::remove_all(p, ec);
    fs::create_directories(p, ec);
    return p;
}

void test_record_round_trip_and_refusals() {
    const std::vector<starlark::ModuleSource> mods = {{"scripts/a.star", "x = 1\n"}, {"scripts/b.star", ""}};
    const store::Bytes value = engine::encode_kept_bundle("/trees/one", mods);
    engine::KeptBundle k;
    std::string why;
    CHECK(engine::decode_kept_bundle(value, k, why));
    CHECK(k.format == engine::kLastGoodFormat && k.format == 2u);
    CHECK(k.root == "/trees/one");
    CHECK(k.sha256 == engine::modules_sha256(mods) && k.sha256.size() == 64);
    CHECK(k.modules.size() == 2 && k.modules[0].name == "scripts/a.star" && k.modules[0].source == "x = 1\n" &&
          k.modules[1].name == "scripts/b.star" && k.modules[1].source.empty());
    // A different list, a different hash; the same list, the same hash.
    CHECK(engine::modules_sha256({{"scripts/a.star", "x = 2\n"}}) != engine::modules_sha256(mods));
    CHECK(engine::modules_sha256(mods) == engine::modules_sha256(mods));

    // Any flipped content byte is caught by the hash, by name.
    store::Bytes damaged = value;
    damaged.back() ^= 0x01;
    damaged[damaged.size() - 9] ^= 0x20;
    CHECK(!engine::decode_kept_bundle(damaged, k, why) && why.find("hash") != std::string::npos);
    store::Bytes bad_sum = value;
    bad_sum[10] ^= 0xff;
    CHECK(!engine::decode_kept_bundle(bad_sum, k, why) && why.find("hash") != std::string::npos);
    // Not a kept bundle at all.
    store::Bytes no_mark = value;
    no_mark[0] = 'X';
    CHECK(!engine::decode_kept_bundle(no_mark, k, why) && why.find("NXLG") != std::string::npos);
    // Too short to hold its head.
    CHECK(!engine::decode_kept_bundle(store::Bytes(value.begin(), value.begin() + 20), k, why) &&
          why.find("too short") != std::string::npos);
    // A format this build does not read.
    store::Bytes future = value;
    future[4] = 3;
    CHECK(!engine::decode_kept_bundle(future, k, why) && why.find("format 3") != std::string::npos);
    // Format 1 (no root) is refused by name too.
    future[4] = 1;
    CHECK(!engine::decode_kept_bundle(future, k, why) && why.find("format 1") != std::string::npos);
    // Truncated or padded content: the hash no longer matches, so it is refused before parsing.
    CHECK(!engine::decode_kept_bundle(store::Bytes(value.begin(), value.end() - 1), k, why));
    store::Bytes padded = value;
    padded.push_back(0);
    CHECK(!engine::decode_kept_bundle(padded, k, why));
    CHECK(k.modules.empty());
}

void test_broken_boot_starts_on_kept() {
    const fs::path root = fresh("broken-boot-kept");
    store::MemFs mem;
    std::unique_ptr<store::Store> s;
    CHECK(store::Store::open(mem, "store", store::OpenOptions{}, s).is_ok());

    write_tree(root, 1, Tree::Good);
    CHECK(boot_and_open(*s, root));
    CHECK(kept_id(*s) == 1);

    for (const Tree broken : {Tree::Syntax, Tree::FailingCheck}) {
        write_tree(root, 2, broken);
        Server srv;
        const auto rep = srv.last_good.boot(srv.host, *s, root.string());
        CHECK(rep.ok);
        CHECK(srv.last_good.source() == engine::BundleSource::Kept);
        CHECK(srv.last_good.told() == engine::BootTold::Kept);
        CHECK(live_id(srv.host) == 1);
        // The refusal of the tree on disk stays the error said, and the host keeps it as its last error.
        CHECK(!rep.error.empty() && rep.error == srv.last_good.disk_error());
        CHECK(srv.host.last_error() == rep.error);
        if (broken == Tree::FailingCheck) CHECK(rep.error.find("self-check of bundle 2 fails") != std::string::npos);
        // The person is told in the kept bundle's own words, naming why the tree on disk was refused.
        const std::string notice = srv.last_good.notice();
        CHECK(notice.find("last good scripts") != std::string::npos);
        CHECK(!notice.empty() && notice.find(rep.error.substr(0, rep.error.find('\n'))) != std::string::npos);
        const std::string status = srv.last_good.status_json();
        CHECK(status.find("\"source\":\"kept\"") != std::string::npos &&
              status.find("\"told\":\"kept\"") != std::string::npos &&
              status.find(kept_sha(*s)) != std::string::npos);
        // Nothing is pending, and an open does not replace the kept bundle with anything.
        CHECK(!srv.last_good.has_pending());
        srv.last_good.opened();
        CHECK(srv.last_good.keep(*s).is_ok());
        CHECK(kept_id(*s) == 1);
    }

    // A kept bundle without the wording function (kept by an older build) still starts: the notice is empty and the
    // facts are said as data.
    {
        store::MemFs mem2;
        std::unique_ptr<store::Store> s2;
        CHECK(store::Store::open(mem2, "store", store::OpenOptions{}, s2).is_ok());
        write_tree(root, 3, Tree::Good, /*with_notice=*/false);
        CHECK(boot_and_open(*s2, root));
        write_tree(root, 4, Tree::Syntax, /*with_notice=*/false);
        Server srv;
        CHECK(srv.last_good.boot(srv.host, *s2, root.string()).ok);
        CHECK(srv.last_good.source() == engine::BundleSource::Kept && live_id(srv.host) == 3);
        CHECK(srv.last_good.notice().empty());
        CHECK(srv.last_good.status_json().find("\"disk_error\":\"") != std::string::npos);
    }
}

void test_broken_boot_without_kept_refuses() {
    const fs::path root = fresh("broken-boot-none");
    store::MemFs mem;
    std::unique_ptr<store::Store> s;
    CHECK(store::Store::open(mem, "store", store::OpenOptions{}, s).is_ok());
    write_tree(root, 1, Tree::Syntax);
    {
        Server srv;
        const auto rep = srv.last_good.boot(srv.host, *s, root.string());
        CHECK(!rep.ok && !rep.error.empty());
        CHECK(srv.last_good.source() == engine::BundleSource::None);
        CHECK(srv.last_good.told() == engine::BootTold::NoKept);
        CHECK(srv.last_good.kept_error() == "no_kept_bundle");
        CHECK(!srv.host.has_live());
        CHECK(srv.last_good.status_json().find("\"told\":\"no_kept\"") != std::string::npos);
        // Nothing is kept from a refused tree.
        srv.last_good.opened();
        CHECK(srv.last_good.keep(*s).is_ok());
        CHECK(!s->get(engine::kLastGoodKind, engine::kLastGoodKey));
    }

    // A damaged kept record is refused by name and never goes live.
    CHECK(s->transact([&](store::Transaction& tx) {
        store::Bytes v = engine::encode_kept_bundle(engine::canonical_game_root(root.string()),
                                                    {{"scripts/tools/ping.star", "def bundle_id():\n    return 9\n"}});
        v.back() ^= 0x40;
        return tx.put(engine::kLastGoodKind, engine::kLastGoodKey, std::move(v));
    }).is_ok());
    {
        Server srv;
        CHECK(!srv.last_good.boot(srv.host, *s, root.string()).ok);
        CHECK(srv.last_good.told() == engine::BootTold::NoKept);
        CHECK(srv.last_good.kept_error().find("hash") != std::string::npos);
        CHECK(!srv.host.has_live());
    }

    // A whole kept record that no longer compiles (kept by a build whose Starlark read it differently) is refused too.
    CHECK(s->transact([&](store::Transaction& tx) {
        return tx.put(engine::kLastGoodKind, engine::kLastGoodKey,
                      engine::encode_kept_bundle(engine::canonical_game_root(root.string()),
                                                 {{"scripts/tools/ping.star", "def bundle_id(:\n"}}));
    }).is_ok());
    {
        Server srv;
        const auto rep = srv.last_good.boot(srv.host, *s, root.string());
        CHECK(!rep.ok);
        CHECK(srv.last_good.told() == engine::BootTold::NoKept);
        CHECK(srv.last_good.kept_error().find("the kept bundle was refused") != std::string::npos);
        CHECK(!srv.host.has_live());
        // The error said is still the tree on disk's.
        CHECK(srv.host.last_error() == rep.error);
    }
}

void test_kept_only_after_open() {
    const fs::path root = fresh("kept-after-open");
    store::MemFs mem;
    std::unique_ptr<store::Store> s;
    CHECK(store::Store::open(mem, "store", store::OpenOptions{}, s).is_ok());
    write_tree(root, 1, Tree::Good);
    CHECK(boot_and_open(*s, root));
    const std::string sha1 = kept_sha(*s);
    CHECK(!sha1.empty());

    write_tree(root, 2, Tree::Good);
    Server srv;
    CHECK(srv.last_good.boot(srv.host, *s, root.string()).ok);
    CHECK(srv.last_good.source() == engine::BundleSource::Disk && live_id(srv.host) == 2);
    CHECK(srv.last_good.has_pending() && srv.last_good.pending_sha256() == srv.last_good.live_sha256());
    // Live, checked, but the open has not succeeded: the kept bundle is still the old one, and keep() refuses.
    CHECK(kept_sha(*s) == sha1);
    const store::Status early = srv.last_good.keep(*s);
    CHECK(early.code() == store::Status::Code::Refused);
    CHECK(kept_sha(*s) == sha1 && srv.last_good.has_pending());
    srv.last_good.opened();
    CHECK(srv.last_good.keep(*s).is_ok());
    CHECK(kept_id(*s) == 2 && kept_sha(*s) == srv.last_good.live_sha256() && !srv.last_good.has_pending());

    // An open that failed (no opened()) never keeps: the next boot starts afresh.
    write_tree(root, 3, Tree::Good);
    {
        Server failed_open;
        CHECK(failed_open.last_good.boot(failed_open.host, *s, root.string()).ok);
        CHECK(failed_open.last_good.has_pending());
        failed_open.last_good.forget();
        failed_open.last_good.opened();
        CHECK(!failed_open.last_good.is_opened() && !failed_open.last_good.has_pending());
        CHECK(failed_open.last_good.keep(*s).is_ok());
        CHECK(kept_id(*s) == 2);
    }

    // The same tree again is not a candidate: nothing is written.
    write_tree(root, 2, Tree::Good);
    const auto version_before = s->get(engine::kLastGoodKind, engine::kLastGoodKey)->version;
    Server same;
    CHECK(same.last_good.boot(same.host, *s, root.string()).ok);
    CHECK(!same.last_good.has_pending());
    same.last_good.opened();
    CHECK(same.last_good.keep(*s).is_ok());
    CHECK(s->get(engine::kLastGoodKind, engine::kLastGoodKey)->version == version_before);
}

void test_crash_while_keeping_leaves_usable_kept() {
    const fs::path root = fresh("crash-while-keeping");
    const std::vector<std::pair<store::MemFs::TailFate, std::uint64_t>> plans = {
        {store::MemFs::TailFate::Revert, 0},
        {store::MemFs::TailFate::KeepTornPrefix, 12},
        {store::MemFs::TailFate::KeepTornPrefix, 40},
        {store::MemFs::TailFate::KeepTornPrefix, 300},
        {store::MemFs::TailFate::CorruptTornTail, 40},
        {store::MemFs::TailFate::CorruptTornTail, 300},
    };
    for (const auto& [fate, bytes] : plans) {
        for (const bool fail_write : {false, true}) {
            store::MemFs mem;
            std::unique_ptr<store::Store> s;
            CHECK(store::Store::open(mem, "store", store::OpenOptions{}, s).is_ok());
            write_tree(root, 1, Tree::Good);
            CHECK(boot_and_open(*s, root));
            CHECK(kept_id(*s) == 1);

            // A good tree goes live and its open succeeds; the write of it as the kept bundle fails part way.
            write_tree(root, 2, Tree::Good);
            {
                Server srv;
                CHECK(srv.last_good.boot(srv.host, *s, root.string()).ok);
                srv.last_good.opened();
                if (fail_write) {
                    mem.fail_next_write(1);
                } else {
                    mem.fail_next_sync(1);
                }
                CHECK(!srv.last_good.keep(*s).is_ok());
                // The candidate stays pending; the kept bundle is as it was.
                CHECK(srv.last_good.has_pending());
            }
            (void)s->close();
            s.reset();
            store::MemFs::CrashPlan plan;
            plan.tail_fate = fate;
            plan.keep_unsynced_bytes = bytes;
            mem.crash(plan);
            CHECK(store::Store::open(mem, "store", store::OpenOptions{}, s).is_ok());

            // The kept record is whole, and it is the old bundle: the new one was never committed.
            CHECK(kept_id(*s) == 1);

            // And it is usable: a broken tree on disk starts on it.
            write_tree(root, 3, Tree::Syntax);
            Server after;
            CHECK(after.last_good.boot(after.host, *s, root.string()).ok);
            CHECK(after.last_good.source() == engine::BundleSource::Kept && live_id(after.host) == 1);
        }
    }

    // A crash after the write committed (before anything else happened) leaves the new bundle, whole.
    {
        store::MemFs mem;
        std::unique_ptr<store::Store> s;
        CHECK(store::Store::open(mem, "store", store::OpenOptions{}, s).is_ok());
        write_tree(root, 1, Tree::Good);
        CHECK(boot_and_open(*s, root));
        write_tree(root, 2, Tree::Good);
        CHECK(boot_and_open(*s, root));
        s.reset();
        mem.crash(store::MemFs::CrashPlan{});
        CHECK(store::Store::open(mem, "store", store::OpenOptions{}, s).is_ok());
        CHECK(kept_id(*s) == 2);
    }
}

void test_reload_keeps_what_went_live() {
    const fs::path root = fresh("reload-keeps");
    store::MemFs mem;
    std::unique_ptr<store::Store> s;
    CHECK(store::Store::open(mem, "store", store::OpenOptions{}, s).is_ok());
    write_tree(root, 1, Tree::Good);
    CHECK(boot_and_open(*s, root));

    // Boot on the kept bundle, then the tree on disk is fixed and a reload puts it live.
    write_tree(root, 2, Tree::Syntax);
    Server srv;
    CHECK(srv.last_good.boot(srv.host, *s, root.string()).ok);
    CHECK(srv.last_good.source() == engine::BundleSource::Kept);
    // Before the open succeeded a reload is not taken.
    CHECK(!srv.last_good.reloaded({}));
    srv.last_good.opened();
    CHECK(srv.last_good.keep(*s).is_ok() && kept_id(*s) == 1);

    // The same broken tree: refused again, nothing changes.
    bool changed = true;
    std::vector<starlark::ModuleSource> went_live;
    CHECK(!srv.host.reload_game_tree_if_changed(root.string(), &changed, std::nullopt, &went_live).ok && !changed);
    CHECK(went_live.empty() && live_id(srv.host) == 1);

    write_tree(root, 3, Tree::Good);
    const auto rep = srv.host.reload_game_tree_if_changed(root.string(), &changed, std::nullopt, &went_live);
    CHECK(rep.ok && changed && !went_live.empty());
    CHECK(srv.last_good.reloaded(std::move(went_live)));
    CHECK(srv.last_good.source() == engine::BundleSource::Disk && srv.last_good.told() == engine::BootTold::Nothing);
    CHECK(srv.last_good.notice().empty() && srv.last_good.disk_error().empty());
    CHECK(srv.last_good.has_pending());
    CHECK(srv.last_good.keep(*s).is_ok());
    CHECK(kept_id(*s) == 3 && !srv.last_good.has_pending());

    // On the kept bundle again, the tree on disk is put back to the kept content: it goes live from disk, and as it
    // is the kept bundle already nothing is pending and nothing is written.
    write_tree(root, 4, Tree::Syntax);
    Server again;
    CHECK(again.last_good.boot(again.host, *s, root.string()).ok);
    CHECK(again.last_good.source() == engine::BundleSource::Kept && live_id(again.host) == 3);
    again.last_good.opened();
    const auto version_before = s->get(engine::kLastGoodKind, engine::kLastGoodKey)->version;
    write_tree(root, 3, Tree::Good);
    went_live.clear();
    CHECK(again.host.reload_game_tree_if_changed(root.string(), &changed, std::nullopt, &went_live).ok && changed);
    CHECK(again.last_good.reloaded(std::move(went_live)));
    CHECK(again.last_good.source() == engine::BundleSource::Disk && !again.last_good.has_pending());
    CHECK(again.last_good.keep(*s).is_ok());
    CHECK(s->get(engine::kLastGoodKind, engine::kLastGoodKey)->version == version_before);
}

// An empty or half-made scripts/ (no modules) never replaces the last good, at boot or on reload. The compiler refuses
// a bundle with no module, so such a tree is a refused tree; LastGoodBundle also never takes one as its candidate.
void test_no_modules_never_kept() {
    const fs::path root = fresh("no-modules");
    store::MemFs mem;
    std::unique_ptr<store::Store> s;
    CHECK(store::Store::open(mem, "store", store::OpenOptions{}, s).is_ok());
    write_tree(root, 1, Tree::Good);
    CHECK(boot_and_open(*s, root));
    CHECK(kept_id(*s) == 1);
    const auto version_before = s->get(engine::kLastGoodKind, engine::kLastGoodKey)->version;

    // scripts/ is there, with its directories, and holds no module: the boot starts on the kept bundle.
    std::error_code ec;
    fs::remove(root / "scripts" / "tools" / "ping.star", ec);
    fs::remove(root / "scripts" / "views" / "boot_notice.star", ec);
    {
        Server srv;
        const auto rep = srv.last_good.boot(srv.host, *s, root.string());
        CHECK(rep.ok && srv.last_good.source() == engine::BundleSource::Kept && live_id(srv.host) == 1);
        CHECK(!srv.last_good.has_pending());
        srv.last_good.opened();
        CHECK(srv.last_good.keep(*s).is_ok());
        CHECK(kept_id(*s) == 1);
        CHECK(s->get(engine::kLastGoodKind, engine::kLastGoodKey)->version == version_before);
    }

    // On reload: a good tree goes live and is pending; the tree is emptied: the reload is refused and what is live and
    // pending stays.
    write_tree(root, 2, Tree::Good);
    Server srv;
    CHECK(srv.last_good.boot(srv.host, *s, root.string()).ok && srv.last_good.has_pending());
    srv.last_good.opened();
    const std::string pending = srv.last_good.pending_sha256();
    fs::remove(root / "scripts" / "tools" / "ping.star", ec);
    fs::remove(root / "scripts" / "views" / "boot_notice.star", ec);
    bool changed = true;
    std::vector<starlark::ModuleSource> went_live;
    const auto rep = srv.host.reload_game_tree_if_changed(root.string(), &changed, std::nullopt, &went_live);
    CHECK(!rep.ok && !changed && went_live.empty() && live_id(srv.host) == 2);
    CHECK(srv.last_good.has_pending() && srv.last_good.pending_sha256() == pending);

    // The guard itself: a tree with no modules handed to reloaded() is never the candidate.
    CHECK(srv.last_good.reloaded({}));
    CHECK(!srv.last_good.has_pending());
    CHECK(srv.last_good.keep(*s).is_ok());
    CHECK(kept_id(*s) == 1);
    CHECK(s->get(engine::kLastGoodKind, engine::kLastGoodKey)->version == version_before);
}

// A state directory pointed at another scripts tree never starts on the first tree's bundle.
void test_other_root_refused() {
    const fs::path one = fresh("root-one");
    const fs::path two = fresh("root-two");
    store::MemFs mem;
    std::unique_ptr<store::Store> s;
    CHECK(store::Store::open(mem, "store", store::OpenOptions{}, s).is_ok());
    write_tree(one, 1, Tree::Good);
    CHECK(boot_and_open(*s, one));
    engine::KeptBundle k;
    std::string why;
    CHECK(engine::LastGoodBundle::read_kept(*s, k, why) && k.root == engine::canonical_game_root(one.string()));

    write_tree(two, 2, Tree::Syntax);
    {
        Server srv;
        const auto rep = srv.last_good.boot(srv.host, *s, two.string());
        CHECK(!rep.ok && !srv.host.has_live());
        CHECK(srv.last_good.told() == engine::BootTold::NoKept);
        CHECK(srv.last_good.kept_error().find("another scripts tree") != std::string::npos);
        CHECK(srv.last_good.kept_error().find(engine::canonical_game_root(one.string())) != std::string::npos);
        CHECK(srv.last_good.status_json().find("\"root\":\"" + engine::canonical_game_root(two.string()) + "\"") !=
              std::string::npos);
    }
    // The same root, named another way (a trailing ".."), is the same tree.
    write_tree(one, 3, Tree::Syntax);
    {
        Server srv;
        CHECK(srv.last_good.boot(srv.host, *s, (one / "scripts" / "..").string()).ok);
        CHECK(srv.last_good.source() == engine::BundleSource::Kept && live_id(srv.host) == 1);
    }
    // A good boot of the second tree keeps its own bundle, under its own root.
    write_tree(two, 4, Tree::Good);
    CHECK(boot_and_open(*s, two));
    CHECK(engine::LastGoodBundle::read_kept(*s, k, why) && k.root == engine::canonical_game_root(two.string()));
    CHECK(kept_id(*s) == 4);
}

// The kept bundle's own wording fails at run time, or answers no string: the server still starts on the kept bundle,
// the notice is empty, and the facts are in the status.
void test_notice_failure_still_starts() {
    const char* const kNotices[] = {
        "def kept_bundle_notice(fact):\n    fail(\"the wording fails at run time\")\n",
        "def kept_bundle_notice(fact):\n    return 42\n",
        "def kept_bundle_notice(fact):\n    return None\n",
    };
    for (const char* notice : kNotices) {
        const fs::path root = fresh("notice-fails");
        store::MemFs mem;
        std::unique_ptr<store::Store> s;
        CHECK(store::Store::open(mem, "store", store::OpenOptions{}, s).is_ok());
        write_tree(root, 1, Tree::Good, true, notice);
        CHECK(boot_and_open(*s, root));
        write_tree(root, 2, Tree::Syntax, true, notice);
        Server srv;
        const auto rep = srv.last_good.boot(srv.host, *s, root.string());
        CHECK(rep.ok);
        CHECK(srv.last_good.source() == engine::BundleSource::Kept && live_id(srv.host) == 1);
        CHECK(srv.last_good.told() == engine::BootTold::Kept);
        CHECK(srv.last_good.notice().empty());
        const std::string status = srv.last_good.status_json();
        CHECK(status.find("\"source\":\"kept\"") != std::string::npos &&
              status.find("\"notice\":\"\"") != std::string::npos &&
              status.find("ping.star") != std::string::npos);
    }
}

// The load order is the tree on disk, then the kept bundle, then the packaged floor; the floor is never kept.
void test_packaged_floor() {
    const fs::path root = fresh("packaged-floor");
    store::MemFs mem;
    std::unique_ptr<store::Store> s;
    CHECK(store::Store::open(mem, "store", store::OpenOptions{}, s).is_ok());

    // Nothing kept, the tree on disk refused: the floor goes live, and says so in its own words.
    write_tree(root, 1, Tree::Syntax);
    {
        FloorServer srv;
        const auto rep = srv.last_good.boot(srv.host, *s, root.string());
        CHECK(rep.ok && !rep.error.empty() && rep.error == srv.last_good.disk_error());
        CHECK(srv.last_good.source() == engine::BundleSource::Packaged && live_id(srv.host) == 7);
        CHECK(srv.last_good.told() == engine::BootTold::Packaged);
        CHECK(srv.last_good.kept_error() == "no_kept_bundle");
        CHECK(srv.last_good.notice().find("scripts this release ships") != std::string::npos);
        CHECK(srv.last_good.notice().find("ping.star") != std::string::npos);
        CHECK(srv.last_good.status_json().find("\"source\":\"packaged\"") != std::string::npos);
        // The floor is never the candidate, and an open writes nothing.
        CHECK(!srv.last_good.has_pending());
        srv.last_good.opened();
        CHECK(srv.last_good.keep(*s).is_ok());
        CHECK(!s->get(engine::kLastGoodKind, engine::kLastGoodKey));

        // A reload of the fixed tree puts it live from disk and keeps it.
        write_tree(root, 2, Tree::Good);
        bool changed = false;
        std::vector<starlark::ModuleSource> went_live;
        CHECK(srv.host.reload_game_tree_if_changed(root.string(), &changed, std::nullopt, &went_live).ok && changed);
        CHECK(srv.last_good.reloaded(std::move(went_live)) && srv.last_good.has_pending());
        CHECK(srv.last_good.keep(*s).is_ok() && kept_id(*s) == 2);
    }

    // A usable kept bundle comes before the floor.
    write_tree(root, 3, Tree::Syntax);
    {
        FloorServer srv;
        CHECK(srv.last_good.boot(srv.host, *s, root.string()).ok);
        CHECK(srv.last_good.source() == engine::BundleSource::Kept && live_id(srv.host) == 2);
    }

    // A kept bundle this build refuses (after an upgrade): the floor, and the refusal is named.
    CHECK(s->transact([&](store::Transaction& tx) {
        return tx.put(engine::kLastGoodKind, engine::kLastGoodKey,
                      engine::encode_kept_bundle(engine::canonical_game_root(root.string()),
                                                 {{"scripts/tools/ping.star", "def bundle_id(:\n"}}));
    }).is_ok());
    {
        FloorServer srv;
        CHECK(srv.last_good.boot(srv.host, *s, root.string()).ok);
        CHECK(srv.last_good.source() == engine::BundleSource::Packaged && live_id(srv.host) == 7);
        CHECK(srv.last_good.kept_error().find("the kept bundle was refused") != std::string::npos);
    }

    // A floor that does not compile (CI refuses such a build; here made by hand): nothing is live, each refusal named.
    {
        FloorServer srv(&broken_packaged);
        const auto rep = srv.last_good.boot(srv.host, *s, root.string());
        CHECK(!rep.ok && !srv.host.has_live());
        CHECK(srv.last_good.told() == engine::BootTold::NoKept);
        CHECK(srv.last_good.packaged_error().find("the packaged scripts were refused") != std::string::npos);
        CHECK(srv.host.last_error() == rep.error);
    }
    // A build that carries no floor says so.
    {
        FloorServer srv([] { return std::vector<starlark::ModuleSource>{}; });
        CHECK(!srv.last_good.boot(srv.host, *s, root.string()).ok);
        CHECK(srv.last_good.packaged_error() == "this build carries no packaged scripts");
    }
}

}  // namespace

int main() {
    test_record_round_trip_and_refusals();
    test_broken_boot_starts_on_kept();
    test_broken_boot_without_kept_refuses();
    test_kept_only_after_open();
    test_crash_while_keeping_leaves_usable_kept();
    test_reload_keeps_what_went_live();
    test_no_modules_never_kept();
    test_other_root_refused();
    test_notice_failure_still_starts();
    test_packaged_floor();
    return check::finish("app_engine_last_good_test");
}
