// The side-by-side importer (row 5.1): the roster end to end, and the three guarantees.
//
//   roster_end_to_end           v1's accounts.json and ais.json land in <to>/nexus-config byte for byte; the receipt
//                               holds the kind's count and checksum and every v1 file read; the marker is gone
//   v1_unchanged                every v1 file, directory and symbolic link (v1's `current` link and `house/`
//                               directory included) has the same type, mode, size, mtime, bytes and target after
//   v1_read_only                the same with the v1 tree made read-only first
//   reads_only_what_it_needs    the importer reads the files its kinds name (the roster, the session store, the
//                               notes) and nothing else of v1
//   nothing_outside_to          a recording file system sees no operation outside --to, and the rest of the test's
//                               directory hashes the same before and after
//   root_guard                  the guard refuses every path outside its root, before the wrapped file system sees it
//   second_run_refuses          into a complete import, a directory with a stray file, a regular file, or a --to that
//                               overlaps --from: refused, and --to hashes the same
//   interrupted_at_every_write  a run cut off at each write in turn leaves --to either untouched (no marker yet) or
//                               marked in progress; marked, the engine's gate refuses it and a re-run refuses
//   bad_v1_writes_nothing       an unparsable roster, or one file without the other, refuses before --to exists
//   no_roster                   a v1 with no roster imports as complete with a count of 0
//
// No real time, no network; everything lives in a directory made under the test's own working directory.
#include "../importer.h"
#include "../v1_parsers.h"
#include "importer_test_fs.h"

#include "../../store/fs.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include <limits.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace nexus::app::migration;
using nexus::app::migration::testing::FaultFs;
using nexus::app::migration::testing::RecordingFs;

namespace {

int failures = 0;

void check(bool cond, const std::string& what) {
    if (!cond) {
        std::fprintf(stderr, "CHECK failed: %s\n", what.c_str());
        ++failures;
    }
}

struct TempDir {
    std::string path;
    TempDir() {
        std::string tmpl = (fs::current_path() / "importer-XXXXXX").string();
        if (char* made = ::mkdtemp(tmpl.data())) path = made;
        char buf[PATH_MAX];
        if (!path.empty() && ::realpath(path.c_str(), buf) != nullptr) path = buf;
    }
    ~TempDir() {
        if (path.empty()) return;
        std::error_code ec;
        // A test may have left the tree read-only; give it back before removing.
        for (auto it = fs::recursive_directory_iterator(path, ec); !ec && it != fs::recursive_directory_iterator();
             it.increment(ec)) {
            if (!it->is_symlink()) fs::permissions(it->path(), fs::perms::owner_all, fs::perm_options::add, ec);
        }
        fs::remove_all(path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

void put(const std::string& path, const std::string& bytes) {
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << bytes;
}

std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

const std::string kAccounts =
    "{\"version\":3,\"owner\":\"casey\",\"accounts\":[{\"name\":\"acct-north\",\"provider\":\"claude\","
    "\"billing\":\"subscription\"}]}\n";
const std::string kAis =
    "{\"version\":2,\"ais\":[{\"name\":\"alder\",\"accounts\":[\"acct-north\"],\"admin\":true},"
    "{\"name\":\"birch\",\"accounts\":[\"acct-north\"],\"admin\":false}]}\n";

// A made-up v1 server directory: the roster, and the shapes a real one has that the roster kind must step around:
// the `current` symbolic link, the `house/` directory, a session store with no sessions in it (v1's binary snapshot,
// which the sessions kind reads, row 5.3) and the board's notes.
void make_v1(const std::string& v1, bool roster = true) {
    fs::create_directories(v1);
    if (roster) {
        put(v1 + "/nexus-config/accounts.json", kAccounts);
        put(v1 + "/nexus-config/ais.json", kAis);
    }
    put(v1 + "/builds/active/current/VERSION", "1.0.80\n");
    fs::create_symlink("builds/active/current", v1 + "/current");
    put(v1 + "/house/rough-edges", "edge 1\n");
    const auto snap = encode_v1_snapshot_file(1, encode_v1_snapshot_payload(V1StoreState{}));
    put(v1 + "/store/snapshot", std::string(snap.begin(), snap.end()));
    put(v1 + "/notes/notes", "nexus-notes 2\n");
}

// Every entry under `root` by lstat: path, type, mode, size, mtime, and the bytes' hash or the link's target.
// `skip` (absolute) is left out with everything under it.
std::string tree_hash(const std::string& root, const std::string& skip = {}) {
    std::vector<std::string> lines;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(root, fs::directory_options::none, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const std::string p = it->path().string();
        if (!skip.empty() && (p == skip || p.rfind(skip + "/", 0) == 0)) {
            if (it->is_directory() && !it->is_symlink()) it.disable_recursion_pending();
            continue;
        }
        struct stat st{};
        if (::lstat(p.c_str(), &st) != 0) {
            lines.push_back(p + " lstat-failed");
            continue;
        }
#if defined(__APPLE__)
        const long long mtime = static_cast<long long>(st.st_mtimespec.tv_sec) * 1000000000LL + st.st_mtimespec.tv_nsec;
#else
        const long long mtime = static_cast<long long>(st.st_mtim.tv_sec) * 1000000000LL + st.st_mtim.tv_nsec;
#endif
        std::string line = p.substr(root.size()) + " mode=" + std::to_string(st.st_mode) +
                           " size=" + std::to_string(st.st_size) + " mtime=" + std::to_string(mtime);
        if (S_ISLNK(st.st_mode)) {
            line += " link=" + fs::read_symlink(p, ec).string();
        } else if (S_ISREG(st.st_mode)) {
            line += " sha=" + sha256_hex_str(slurp(p));
        }
        lines.push_back(line);
    }
    std::sort(lines.begin(), lines.end());
    std::string all;
    for (const auto& l : lines) all += l + "\n";
    return all;
}

void set_tree_read_only(const std::string& root, bool read_only) {
    std::error_code ec;
    std::vector<fs::path> entries;
    for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        if (!it->is_symlink()) entries.push_back(it->path());
    }
    entries.push_back(root);
    for (const auto& p : entries) {
        const bool dir = fs::is_directory(p);
        const auto perms = read_only ? (dir ? fs::perms(0555) : fs::perms(0444)) : (dir ? fs::perms(0755) : fs::perms(0644));
        fs::permissions(p, perms, fs::perm_options::replace, ec);
    }
}

Status import(const std::string& from, const std::string& to, ImportReport& rep, nexus::app::store::Fs* fsx = nullptr) {
    ImportOptions o;
    o.from = from;
    o.to = to;
    o.v2_fs = fsx;
    return run_import(o, rep);
}

ImportState state_of(const std::string& dir) {
    auto os = nexus::app::store::make_os_fs();
    ImportState s = ImportState::Foreign;
    check(import_state_of(*os, dir, s).ok(), "import_state_of reads " + dir);
    return s;
}

void roster_end_to_end() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_v1(v1);
    ImportReport rep;
    const Status st = import(v1, to, rep);
    check(st.ok(), "roster import succeeds: " + st.message);
    check(slurp(to + "/nexus-config/accounts.json") == kAccounts, "accounts.json is carried byte for byte");
    check(slurp(to + "/nexus-config/ais.json") == kAis, "ais.json is carried byte for byte");
    check(!fs::exists(to + "/" + kImportMarkerName), "the marker is gone after a complete run");
    check(state_of(to) == ImportState::Complete, "the directory reads as complete");
    check(check_state_dir_openable(to).ok(), "the engine's gate opens a complete import");
    check(rep.kinds.size() == default_import_kinds().size() && rep.kinds[0].first == "roster" &&
              rep.kinds[0].second.count == 2,
          "the report names every kind, the roster first with its two AIs");
    const std::string summed = std::string("nexus-config/accounts.json\n") + std::to_string(kAccounts.size()) + "\n" +
                               kAccounts + "nexus-config/ais.json\n" + std::to_string(kAis.size()) + "\n" + kAis;
    check(!rep.kinds.empty() && rep.kinds[0].second.sha256 == sha256_hex_str(summed),
          "the roster's checksum is over what it wrote");
    const std::string receipt = slurp(to + "/" + kImportReceiptName);
    check(receipt.rfind("nexus-import 1\n", 0) == 0, "the receipt has its header");
    check(receipt.find("kind\troster\t2\t" + sha256_hex_str(summed) + "\n") != std::string::npos,
          "the receipt holds the roster's count and checksum");
    check(receipt.find("read\tnexus-config/ais.json\t" + std::to_string(kAis.size()) + "\t" + sha256_hex_str(kAis)) !=
              std::string::npos,
          "the receipt holds each v1 file read, with its hash");
    // Two imports of the same v1 data agree.
    ImportReport again;
    check(import(v1, t.path + "/v2-again", again).ok(), "a second import into a new directory succeeds");
    check(!again.kinds.empty() && !rep.kinds.empty() && again.kinds[0].second.sha256 == rep.kinds[0].second.sha256,
          "two imports of the same data have the same checksum");
}

void v1_unchanged(bool read_only) {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_v1(v1);
    if (read_only) set_tree_read_only(v1, true);
    const std::string before = tree_hash(v1);
    ImportReport rep;
    const Status st = import(v1, to, rep);
    check(st.ok(), std::string(read_only ? "read-only " : "") + "v1 imports: " + st.message);
    check(tree_hash(v1) == before, std::string(read_only ? "read-only " : "") + "v1 is byte for byte unchanged");
    check(fs::is_symlink(v1 + "/current"), "v1's current link is still a link");
    if (read_only) set_tree_read_only(v1, false);
}

void reads_only_what_it_needs() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_v1(v1);
    ImportReport rep;
    check(import(v1, to, rep).ok(), "import for the read list succeeds");
    std::vector<std::string> read;
    for (const auto& r : rep.v1_reads) read.push_back(r.rel_path);
    // The roster kind reads the roster files; the sessions kind (row 5.3) v1's session store, the notes (for the
    // epoch v1's server id is made from) and the roster again; the bus messages kind the store and the notes; the
    // board and timers kinds the notes (this v1's board has no files). Nothing else: not the link, the house or the
    // builds.
    check(read == std::vector<std::string>{"nexus-config/accounts.json", "nexus-config/ais.json", "store/snapshot",
                                           "notes/notes", "nexus-config/accounts.json", "nexus-config/ais.json",
                                           "store/snapshot", "notes/notes", "notes/notes", "notes/notes"},
          "the importer read the files its kinds name and nothing else");
}

void nothing_outside_to() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_v1(v1);
    put(t.path + "/outside/LaunchAgents/com.example.unit.plist", "<plist/>\n");
    put(t.path + "/outside/systemd/user/example.service", "[Unit]\n");
    const std::string before = tree_hash(t.path, to);
    auto os = nexus::app::store::make_os_fs();
    RecordingFs rec(*os);
    ImportReport rep;
    const Status st = import(v1, to, rep, &rec);
    check(st.ok(), "import through the recorder succeeds: " + st.message);
    check(!rec.ops.empty(), "the recorder saw the v2 writes");
    std::size_t mutating = 0;
    for (const auto& op : rec.ops) {
        check(path_within_root(to, op.path), "operation " + op.op + " on " + op.path + " is inside --to");
        if (op.mutating) ++mutating;
    }
    check(mutating >= 4, "the recorder saw the marker, the roster, the receipt and the unmark");
    check(tree_hash(t.path, to) == before, "nothing outside --to changed");
}

void root_guard() {
    check(path_within_root("/a/to", "/a/to"), "the root is within itself");
    check(path_within_root("/a/to", "/a/to/x/y"), "a path beneath is within");
    check(!path_within_root("/a/to", "/a/to-evil/x"), "a sibling with the root as a prefix is not within");
    check(!path_within_root("/a/to", "/a/to/../x"), "a .. component is refused");
    check(!path_within_root("/a/to", "/a/to/./x"), "a . component is refused");
    check(!path_within_root("/a/to", "/a/to//x"), "an empty component is refused");
    check(!path_within_root("/a/to", "a/to/x"), "a relative path is refused");
    check(!path_within_root("/a/to/", "/a/to/x"), "a root with a trailing slash is refused");
    check(!path_within_root("", "/a"), "an empty root holds nothing");

    TempDir t;
    const std::string to = t.path + "/to";
    fs::create_directories(to);
    auto os = nexus::app::store::make_os_fs();
    RecordingFs rec(*os);
    auto guard = make_rooted_fs(rec, to);
    const std::uint8_t b = 'x';
    const nexus::app::store::ByteSpan one{&b, 1};
    check(!guard->make_dir(t.path + "/elsewhere").is_ok(), "make_dir outside is refused");
    check(!guard->write_new(to + "/../escape", one).is_ok(), "write through .. is refused");
    check(!guard->write_new(t.path + "/to-evil", one).is_ok(), "write to a prefix sibling is refused");
    check(!guard->write_new("relative", one).is_ok(), "a relative write is refused");
    check(!guard->write_new(to, one).is_ok(), "the root itself is not a file");
    check(!guard->remove(to).is_ok(), "the root is never removed");
    check(guard->write_new(to + "/inside", one).is_ok(), "a write inside goes through");
    check(!guard->rename(to + "/inside", t.path + "/moved").is_ok(), "a rename out is refused");
    std::unique_ptr<nexus::app::store::FileLock> lk;
    check(!guard->adopt_lock(to, 0, lk).is_ok(), "a lock from elsewhere is refused");
    check(rec.ops.size() == 1 && rec.ops[0].op == "write_new" && rec.ops[0].path == to + "/inside",
          "only the write inside reached the wrapped file system");
    check(!fs::exists(t.path + "/elsewhere") && !fs::exists(t.path + "/escape") && !fs::exists(t.path + "/to-evil") &&
              !fs::exists(t.path + "/moved"),
          "nothing was made outside the root");
}

void expect_refused(const std::string& from, const std::string& to, const std::string& what) {
    const std::string before = fs::exists(to) ? (fs::is_directory(to) ? tree_hash(to) : slurp(to)) : "absent";
    ImportReport rep;
    const Status st = import(from, to, rep);
    check(st.code == StatusCode::Refused, what + ": refused (got " + status_code_name(st.code) + " " + st.message + ")");
    const std::string after = fs::exists(to) ? (fs::is_directory(to) ? tree_hash(to) : slurp(to)) : "absent";
    check(after == before, what + ": --to unchanged");
}

void second_run_refuses() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_v1(v1);
    ImportReport rep;
    check(import(v1, to, rep).ok(), "the first run succeeds");
    expect_refused(v1, to, "a second run into a complete import");
    put(t.path + "/stray/note.txt", "not an import\n");
    expect_refused(v1, t.path + "/stray", "a run into a directory with a stray file");
    put(t.path + "/plain-file", "a file\n");
    expect_refused(v1, t.path + "/plain-file", "a run into a regular file");
    expect_refused(v1, v1, "a run into v1 itself");
    expect_refused(v1, v1 + "/v2-inside", "a run into a directory inside v1");
    check(!fs::exists(v1 + "/v2-inside"), "nothing was made inside v1");
    expect_refused(v1, t.path, "a run into a directory holding v1");
    expect_refused(v1, t.path + "/no-parent/v2", "a run whose --to has no parent");
}

void interrupted_at_every_write() {
    TempDir t;
    const std::string v1 = t.path + "/v1";
    make_v1(v1);
    // One whole run, recorded, says how many writes a run makes and which one places the marker.
    auto os = nexus::app::store::make_os_fs();
    std::size_t total = 0;
    std::size_t marker_at = 0;
    {
        RecordingFs rec(*os);
        ImportReport rep;
        check(import(v1, t.path + "/whole", rep, &rec).ok(), "a whole run succeeds");
        for (const auto& op : rec.ops) {
            if (!op.mutating) continue;
            ++total;
            if (op.op == "write_new" && op.path == t.path + "/whole/" + kImportMarkerName) marker_at = total;
        }
    }
    check(marker_at == 2, "the marker is the first thing written after --to itself is made");
    check(total >= 5, "a run makes at least five writes");
    for (std::size_t n = 1; n <= total; ++n) {
        const std::string to = t.path + "/cut-" + std::to_string(n);
        FaultFs fault(*os, n);
        ImportReport rep;
        const Status st = import(v1, to, rep, &fault);
        check(!st.ok() && fault.failed, "the run cut at write " + std::to_string(n) + " fails");
        const ImportState s = state_of(to);
        if (n <= marker_at) {
            check(s == ImportState::NotStarted, "cut before the marker: --to is untouched (" + std::to_string(n) + ")");
            ImportReport again;
            check(import(v1, to, again).ok(), "cut before the marker: a re-run succeeds (" + std::to_string(n) + ")");
            check(state_of(to) == ImportState::Complete, "the re-run completes (" + std::to_string(n) + ")");
        } else {
            check(s == ImportState::InProgress, "cut after the marker: --to is in progress (" + std::to_string(n) + ")");
            check(!check_state_dir_openable(to).ok(), "the engine's gate refuses it (" + std::to_string(n) + ")");
            expect_refused(v1, to, "a re-run into a cut-off import (" + std::to_string(n) + ")");
        }
    }
}

void bad_v1_writes_nothing() {
    TempDir t;
    const std::string v1 = t.path + "/v1";
    make_v1(v1);
    put(v1 + "/nexus-config/ais.json", "{\"version\":2,\"ais\":[{\"name\":\"../up\"}]}");
    ImportReport rep;
    Status st = import(v1, t.path + "/v2", rep);
    check(st.code == StatusCode::Refused, "an unparsable roster refuses: " + st.message);
    check(!fs::exists(t.path + "/v2"), "an unparsable roster leaves --to absent");

    fs::remove(v1 + "/nexus-config/ais.json");
    st = import(v1, t.path + "/v2b", rep);
    check(st.code == StatusCode::Refused, "accounts.json without ais.json refuses: " + st.message);
    check(!fs::exists(t.path + "/v2b"), "a half roster leaves --to absent");

    fs::remove(v1 + "/nexus-config/accounts.json");
    fs::create_symlink("../elsewhere.json", v1 + "/nexus-config/ais.json");
    fs::create_symlink("../elsewhere.json", v1 + "/nexus-config/accounts.json");
    put(v1 + "/elsewhere.json", kAis);
    st = import(v1, t.path + "/v2c", rep);
    check(st.code == StatusCode::Refused, "a roster file that is a symbolic link refuses: " + st.message);
    check(!fs::exists(t.path + "/v2c"), "a linked roster leaves --to absent");
}

void no_roster() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_v1(v1, false);
    ImportReport rep;
    const Status st = import(v1, to, rep);
    check(st.ok(), "a v1 with no roster imports: " + st.message);
    check(!rep.kinds.empty() && rep.kinds[0].second.count == 0, "its roster count is 0");
    check(!fs::exists(to + "/nexus-config"), "no roster is written");
    check(state_of(to) == ImportState::Complete, "it is complete");
}

}  // namespace

int main() {
    roster_end_to_end();
    v1_unchanged(false);
    v1_unchanged(true);
    reads_only_what_it_needs();
    nothing_outside_to();
    root_guard();
    second_run_refuses();
    interrupted_at_every_write();
    bad_v1_writes_nothing();
    no_roster();
    if (failures != 0) {
        std::fprintf(stderr, "app_migration_importer_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_migration_importer_test: all checks passed\n");
    return 0;
}
