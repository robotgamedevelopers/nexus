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
//   pinned_store_against_swap   (row 5.3) --to swapped for a link before a kind writes its store: the store's lock,
//                               gate and records stay in the directory the run opened
//   root_listed_twice           (row 5.3) --to listed twice in one run reads whole both times (its descriptor's read
//                               position is shared with the run's)
//   hard_link_never_written_through  (row 5.3) a hard link planted as the store's log is refused, its target unchanged
//   no_roster                   a v1 with no roster imports as complete with a count of 0
//   overlap_by_identity         a --to inside v1, or holding it, under another spelling (a link; on macOS the
//                               /System/Volumes/Data firmlink) is refused, compared by (device, inode)
//   pinned_against_swap         --to renamed away and replaced by a link once the run has it open: every write lands
//                               in the directory the run opened, nothing through the link
//   existing_below_root_refused a directory below --to the run did not make, or a file written twice, is refused
//   marker_race                 another run's marker appearing first: this run is refused and writes nothing
//   device_leaf_not_opened      a pipe in place of a v1 file is refused by lstat, never opened
//
// No real time, no network; everything lives in a directory made under the test's own working directory.
#include "../importer.h"
#include "../v1_parsers.h"
#include "importer_test_fs.h"
#include "importer_v1_fixture.h"

#include "../../store/fs.h"
#include "../../store/store.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <sstream>
#include <set>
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

const std::string kBuild = "b1d0c0ffee000000000000000000000000000000000000000000000000000001";
const std::string kFormats = "format store-record 3 3\nformat store-snapshot 4 4\nformat config 2 2\n";
const std::string kEdges = "nexus-house-edges 1\nkind=report\tid=e1\tai=alder\n";

// A made-up v1 server directory: the roster, and the shapes a real one has: the `current` symbolic link through
// builds/active and a pair to a placed build (v1.0.80 build_manifest.h), the `house/` directory, a session store with no
// sessions in it (v1's binary snapshot, which the sessions kind reads, row 5.3) and the board's notes.
void make_v1(const std::string& v1, bool roster = true) {
    fs::create_directories(v1);
    if (roster) {
        put(v1 + "/nexus-config/accounts.json", kAccounts);
        put(v1 + "/nexus-config/ais.json", kAis);
    }
    put(v1 + "/builds/" + kBuild + "/formats", kFormats);
    fs::create_directories(v1 + "/builds/pair-" + kBuild + "-none");
    fs::create_symlink("../" + kBuild, v1 + "/builds/pair-" + kBuild + "-none/current");
    fs::create_symlink("pair-" + kBuild + "-none", v1 + "/builds/active");
    fs::create_symlink("builds/active/current", v1 + "/current");
    put(v1 + "/house/edges", kEdges);
    const auto snap = encode_v1_snapshot_file(1, encode_v1_snapshot_payload(V1StoreState{}));
    put(v1 + "/store/snapshot", std::string(snap.begin(), snap.end()));
    put(v1 + "/store/log", "");
    // With the epoch v1 draws when it begins its notes file: v1's server id comes from it, the same on every import.
    V1NotesState notes;
    notes.epoch = nexus::app::migration::testing::kFixtureEpoch;
    put(v1 + "/notes/notes", encode_v1_notes(notes));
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

// The tally of the kind named, or nullptr.
const KindTally* kind_of(const ImportReport& rep, const std::string& name) {
    for (const auto& [n, tally] : rep.kinds) {
        if (n == name) return &tally;
    }
    return nullptr;
}

using Wrap = std::function<nexus::app::store::Fs*(nexus::app::store::Fs&)>;

Status import(const std::string& from, const std::string& to, ImportReport& rep, Wrap wrap = {},
              std::vector<std::unique_ptr<ImportKind>>* kinds = nullptr) {
    ImportOptions o;
    o.from = from;
    o.to = to;
    o.wrap_v2_fs = std::move(wrap);
    o.kinds = kinds;
    return run_import(o, rep);
}

// A shim kept by the test, built on the run's pinned file system when the run calls the seam.
template <typename Shim, typename... Args>
Wrap keep(std::optional<Shim>& slot, Args... args) {
    return [&slot, args...](nexus::app::store::Fs& pinned) -> nexus::app::store::Fs* {
        slot.emplace(pinned, args...);
        return &*slot;
    };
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
    const KindTally* roster = kind_of(rep, "roster");
    check(roster != nullptr && roster->count == 2, "the report names the roster with its two AIs");
    check(rep.kinds.size() == default_import_kinds().size(), "and every kind");
    const std::string summed = std::string("nexus-config/accounts.json\n") + std::to_string(kAccounts.size()) + "\n" +
                               kAccounts + "nexus-config/ais.json\n" + std::to_string(kAis.size()) + "\n" + kAis;
    check(roster != nullptr && roster->sha256 == sha256_hex_str(summed), "the roster's checksum is over what it wrote");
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
    check(again.kinds.size() == rep.kinds.size(), "two imports of the same data carry the same kinds");
    for (std::size_t i = 0; i < again.kinds.size() && i < rep.kinds.size(); ++i) {
        check(again.kinds[i].first == rep.kinds[i].first && again.kinds[i].second.sha256 == rep.kinds[i].second.sha256 &&
                  again.kinds[i].second.count == rep.kinds[i].second.count,
              "two imports of the same data have the same count and checksum for " + rep.kinds[i].first);
    }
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
    for (const auto& r : rep.v1_reads) {
        if (r.sha256 != kV1Absent) read.push_back(r.rel_path);  // looked for and not there: not read
    }
    // The build's formats (through `current`), the roster, the house, v1's session store and its notes, however many kinds
    // read each. Nothing else of v1: not any other build, and no file no kind names.
    check(std::set<std::string>(read.begin(), read.end()) ==
              std::set<std::string>{"builds/" + kBuild + "/formats", "nexus-config/accounts.json", "nexus-config/ais.json",
                                    "house/", "house/edges", "store/snapshot", "store/log", "notes/notes"},
          "the importer read the files its kinds name and nothing else");
}

void nothing_outside_to() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_v1(v1);
    put(t.path + "/outside/LaunchAgents/com.example.unit.plist", "<plist/>\n");
    put(t.path + "/outside/systemd/user/example.service", "[Unit]\n");
    const std::string before = tree_hash(t.path, to);
    std::optional<RecordingFs> rec;
    ImportReport rep;
    const Status st = import(v1, to, rep, keep(rec));
    check(st.ok(), "import through the recorder succeeds: " + st.message);
    check(rec && !rec->ops.empty(), "the recorder saw the v2 writes");
    std::size_t mutating = 0;
    for (const auto& op : rec ? rec->ops : std::vector<RecordingFs::Op>{}) {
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
    std::size_t total = 0;
    std::size_t marker_at = 0;
    {
        std::optional<RecordingFs> rec;
        ImportReport rep;
        check(import(v1, t.path + "/whole", rep, keep(rec)).ok(), "a whole run succeeds");
        for (const auto& op : rec ? rec->ops : std::vector<RecordingFs::Op>{}) {
            if (!op.mutating) continue;
            ++total;
            if (op.op == "write_new" && op.path == t.path + "/whole/" + kImportMarkerName) marker_at = total;
        }
    }
    check(marker_at == 1, "the marker is the first thing written in --to");
    check(total >= 5, "a run makes at least five writes");
    for (std::size_t n = 1; n <= total; ++n) {
        const std::string to = t.path + "/cut-" + std::to_string(n);
        std::optional<FaultFs> fault;
        ImportReport rep;
        const Status st = import(v1, to, rep, keep(fault, static_cast<std::uint64_t>(n)));
        check(!st.ok() && fault && fault->failed, "the run cut at write " + std::to_string(n) + " fails");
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

// A shim that lets another import win the race for the marker: just before this run's exclusive create, the other
// run's marker appears.
class MarkerRaceFs final : public nexus::app::migration::testing::ShimFs {
public:
    using ShimFs::ShimFs;

protected:
    nexus::app::store::Status before(const char* op, const std::string& path, bool) override {
        const std::string marker = std::string("/") + kImportMarkerName;
        if (std::string(op) == "write_new" && path.size() > marker.size() &&
            path.compare(path.size() - marker.size(), marker.size(), marker) == 0) {
            const std::string other = "the other import\n";
            const nexus::app::store::ByteSpan bytes{reinterpret_cast<const std::uint8_t*>(other.data()), other.size()};
            return inner().write_new(path, bytes);
        }
        return nexus::app::store::Status::ok();
    }
};

// A kind for the pinned file system's rules: it makes a directory, then makes beneath it (allowed: this run made
// it), then meets a directory someone else made (refused), or writes the same file twice (refused).
class ProbeKind final : public ImportKind {
public:
    enum class Mode { PlantedDir, SameFileTwice };
    explicit ProbeKind(Mode mode) : mode_(mode) {}
    std::string_view name() const noexcept override { return "probe"; }
    Status read(V1Source&) override { return Status::Ok(); }
    Status write(V1Source&, ImportSink& v2) override {
        if (const Status st = v2.make_dirs("made"); !st.ok()) return st;
        if (const Status st = v2.make_dirs("made/below"); !st.ok()) return st;
        if (mode_ == Mode::PlantedDir) {
            fs::create_directories(v2.root() + "/planted");
            return v2.make_dirs("planted");
        }
        if (const Status st = v2.write_file("made/once", "1\n"); !st.ok()) return st;
        return v2.write_file("made/once", "2\n");
    }
    KindTally tally() const override { return {}; }

private:
    Mode mode_;
};

// Row 5.3: --to listed twice in one run (each kind that opens the store looks for it first) reads whole both times.
class ListTwiceKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return "list_twice"; }
    Status read(V1Source&) override { return Status::Ok(); }
    Status write(V1Source&, ImportSink& v2) override {
        for (int i = 0; i < 2; ++i) {
            std::vector<std::string> names;
            if (!v2.fs().list(v2.root(), names).is_ok()) return Status::IoError("list failed");
            seen.push_back(names);
        }
        return Status::Ok();
    }
    KindTally tally() const override { return {}; }
    std::vector<std::vector<std::string>> seen;
};

void root_listed_twice() {
    TempDir t;
    const std::string v1 = t.path + "/v1";
    make_v1(v1);
    std::vector<std::unique_ptr<ImportKind>> kinds;
    kinds.push_back(make_roster_kind());
    kinds.push_back(std::make_unique<ListTwiceKind>());
    auto* probe = static_cast<ListTwiceKind*>(kinds.back().get());
    ImportReport rep;
    check(import(v1, t.path + "/v2", rep, {}, &kinds).ok(), "the run with a kind that lists --to succeeds");
    const std::vector<std::string> want{kImportMarkerName, "nexus-config"};
    check(probe->seen.size() == 2 && probe->seen[0] == want && probe->seen[1] == want,
          "--to lists the marker and the roster's directory, both times");
}

void overlap_by_identity() {
    TempDir t;
    const std::string v1 = t.path + "/v1";
    make_v1(v1);
    // Another spelling of v1 through a link: --to under it is inside v1.
    fs::create_symlink(v1, t.path + "/alias");
    expect_refused(v1, t.path + "/alias/inside", "a --to inside v1 through a linked spelling");
    check(!fs::exists(v1 + "/inside"), "nothing was made inside v1 through the link");
    fs::create_symlink(t.path, t.path + "/holder-alias");
    expect_refused(v1, t.path + "/holder-alias", "a --to that holds v1, through a linked spelling");
#if defined(__APPLE__)
    // macOS: /System/Volumes/Data<path> is the same directory as <path> on the data volume (a firmlink), and
    // realpath leaves the longer spelling as it is. Compared by name the two do not overlap; by inode they do.
    const std::string firm = "/System/Volumes/Data" + v1;
    struct stat a{}, b{};
    if (::stat(firm.c_str(), &a) == 0 && ::stat(v1.c_str(), &b) == 0 && a.st_dev == b.st_dev && a.st_ino == b.st_ino) {
        expect_refused(v1, firm + "/inside-firm", "a --to inside v1 under its firmlink spelling");
        check(!fs::exists(v1 + "/inside-firm"), "nothing was made inside v1 under the firmlink spelling");
        expect_refused(v1, "/System/Volumes/Data" + t.path, "a --to holding v1 under its firmlink spelling");
        std::printf("overlap_by_identity: firmlink spelling checked (%s)\n", firm.c_str());
    } else {
        // /Users is always on the data volume: under it the firmlink spelling must exist, so the case must run.
        check(t.path.rfind("/Users/", 0) != 0, "under /Users, " + firm + " is the same directory (firmlink)");
        std::printf("overlap_by_identity: %s is not the same directory here; firmlink case not exercised\n",
                    firm.c_str());
    }
#endif
}

void pinned_against_swap() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_v1(v1);
    fs::create_directories(t.path + "/elsewhere");
    // Once the run has --to open, --to is renamed away and a link to elsewhere put in its place.
    ImportReport rep;
    const Status st = import(v1, to, rep, [&](nexus::app::store::Fs& pinned) -> nexus::app::store::Fs* {
        fs::rename(to, to + "-pinned");
        fs::create_directory_symlink(t.path + "/elsewhere", to);
        return &pinned;
    });
    check(st.ok(), "the run finishes in the directory it opened: " + st.message);
    check(fs::is_empty(t.path + "/elsewhere"), "nothing was written through the link put in --to's place");
    check(slurp(to + "-pinned/nexus-config/ais.json") == kAis, "the roster is in the directory the run opened");
    check(fs::exists(to + "-pinned/" + kImportReceiptName) && !fs::exists(to + "-pinned/" + kImportMarkerName),
          "the receipt is there and the marker gone");
}

// Row 5.3: a store written under --to (the sessions kind's) is locked through the directory the run opened. --to is
// swapped for a link to elsewhere once pinned: the store's lock, its gate and every record land in the directory the
// run opened, and nothing elsewhere (the lock once opened the store's directory again by name, through the link).
void pinned_store_against_swap() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    nexus::app::migration::testing::make_v1_with_sessions(v1);
    fs::create_directories(t.path + "/elsewhere");
    ImportReport rep;
    const Status st = import(v1, to, rep, [&](nexus::app::store::Fs& pinned) -> nexus::app::store::Fs* {
        fs::rename(to, to + "-pinned");
        fs::create_directory_symlink(t.path + "/elsewhere", to);
        return &pinned;
    });
    check(st.ok(), "the run with a store finishes in the directory it opened: " + st.message);
    check(fs::is_empty(t.path + "/elsewhere"), "no store, lock or gate was made through the link");
    auto os = nexus::app::store::make_os_fs();
    std::unique_ptr<nexus::app::store::Store> s2;
    nexus::app::store::OpenOptions opts;
    opts.create_if_missing = false;
    check(nexus::app::store::Store::open(*os, to + "-pinned/store", opts, s2).is_ok() && s2 &&
              s2->list("driver_session").size() == 3,
          "the sessions are in the store of the directory the run opened");
}

// Row 5.3: a file the store opens again without O_EXCL (its log) is never written through a hard link planted under
// --to: the run refuses it, and the file outside --to the link names is unchanged.
class PlantLinkFs final : public nexus::app::migration::testing::ShimFs {
public:
    PlantLinkFs(nexus::app::store::Fs& inner, std::string outside) : ShimFs(inner), outside_(std::move(outside)) {}
    bool planted = false;

protected:
    nexus::app::store::Status before(const char* op, const std::string& path, bool) override {
        const std::string tail = "/store/log";
        if (!planted && std::string(op) == "open_append" && path.size() > tail.size() &&
            path.compare(path.size() - tail.size(), tail.size(), tail) == 0) {
            planted = true;
            ::unlink(path.c_str());
            if (::link(outside_.c_str(), path.c_str()) != 0) planted = false;
        }
        return nexus::app::store::Status::ok();
    }

private:
    std::string outside_;
};

void hard_link_never_written_through() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2", outside = t.path + "/outside-log";
    nexus::app::migration::testing::make_v1_with_sessions(v1);
    put(outside, "not the store's\n");
    std::optional<PlantLinkFs> plant;
    ImportReport rep;
    const Status st = import(v1, to, rep, keep(plant, outside));
    check(plant && plant->planted, "a hard link to a file outside --to was planted as the store's log");
    check(!st.ok() && st.message.find("names") != std::string::npos,
          "the run refuses to write through it: " + st.message);
    check(slurp(outside) == "not the store's\n", "the file outside --to is unchanged");
    check(fs::exists(to + "/" + kImportMarkerName), "the run is left marked in progress");
}

void existing_below_root_refused() {
    TempDir t;
    const std::string v1 = t.path + "/v1";
    make_v1(v1);
    for (const auto mode : {ProbeKind::Mode::PlantedDir, ProbeKind::Mode::SameFileTwice}) {
        const std::string to = t.path + (mode == ProbeKind::Mode::PlantedDir ? "/planted" : "/twice");
        std::vector<std::unique_ptr<ImportKind>> kinds;
        kinds.push_back(std::make_unique<ProbeKind>(mode));
        ImportReport rep;
        const Status st = import(v1, to, rep, {}, &kinds);
        check(st.code == StatusCode::Refused, to + ": an existing directory or file below --to is refused: " +
                                                  st.message);
        check(fs::is_directory(to + "/made/below"), to + ": a directory under one the run made is allowed");
        check(state_of(to) == ImportState::InProgress, to + ": the refused write leaves the run marked");
    }
    check(slurp(t.path + "/twice/made/once") == "1\n", "the second write did not touch the first file");
}

void marker_race() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_v1(v1);
    std::optional<MarkerRaceFs> race;
    ImportReport rep;
    const Status st = import(v1, to, rep, keep(race));
    check(st.code == StatusCode::Refused && st.message.find("another import") != std::string::npos,
          "the run that loses the marker is refused: " + st.message);
    check(slurp(to + "/" + kImportMarkerName) == "the other import\n", "the winner's marker is untouched");
    check(!fs::exists(to + "/nexus-config") && !fs::exists(to + "/" + kImportReceiptName),
          "the losing run wrote nothing");
}

void device_leaf_not_opened() {
    TempDir t;
    const std::string v1 = t.path + "/v1";
    make_v1(v1);
    fs::remove(v1 + "/nexus-config/accounts.json");
    check(::mkfifo((v1 + "/nexus-config/accounts.json").c_str(), 0600) == 0, "a pipe in place of accounts.json");
    ImportReport rep;
    const Status st = import(v1, t.path + "/v2", rep);
    check(st.code == StatusCode::Refused && st.message.find("not a regular file") != std::string::npos,
          "a pipe is refused before it is opened: " + st.message);
    check(!fs::exists(t.path + "/v2"), "a refused v1 leaves --to absent");
}

void vendor_logins_seeded_per_ai() {
    // Case 1 (F1 + F2 + Nit 2):
    // - Shared codex-main across [stella, aurora] -> stella (first in roster) receives .codex/auth.json;
    //   aurora starts with NO copied codex login, and import-receipt records shared_login note.
    // - Shared account named "aurora" (muse) across [stella, aurora] -> aurora (name == account) receives
    //   .config/muse/auth.json; stella gets none, and import-receipt records shared_login note.
    // - Account named "johnny" (codex) assigned to "alice" where "johnny" is ANOTHER configured AI -> F1 forbids
    //   reading v1 harness/codex/johnny/.codex/auth.json into alice's home!
    // - Missing login (grok-missing) writes NO migration/login-seeded/grok-missing marker (Nit 2).
    // - Seed markers live in <to>/migration/login-seeded/<account> (outside every AI's home, F1).
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_v1(v1, false);
    const std::string acc_json =
        R"({"version":3,"owner":"casey","accounts":[)"
        R"({"name":"claude-main","provider":"claude","billing":"subscription"},)"
        R"({"name":"codex-main","provider":"codex","billing":"subscription"},)"
        R"({"name":"aurora","provider":"muse","billing":"subscription"},)"
        R"({"name":"johnny","provider":"codex","billing":"subscription"},)"
        R"({"name":"sec-shared","provider":"grok","billing":"subscription"},)"
        R"({"name":"orphan-sec","provider":"grok","billing":"subscription"},)"
        R"({"name":"grok-main","provider":"grok","billing":"subscription"},)"
        R"({"name":"grok-missing","provider":"grok","billing":"subscription"},)"
        R"({"name":"agy-main","provider":"antigravity","billing":"subscription"}]})"
        "\n";
    const std::string ais_json =
        R"({"version":2,"ais":[)"
        R"({"name":"rowan","accounts":["claude-main"],"admin":true},)"
        R"({"name":"stella","accounts":["codex-main"]},)"
        R"({"name":"skye","accounts":["codex-main"]},)"
        R"({"name":"vega","accounts":["aurora"]},)"
        R"({"name":"aurora","accounts":["aurora"]},)"
        R"({"name":"johnny","accounts":["grok-main"]},)"
        R"({"name":"alice","accounts":["johnny","sec-shared","orphan-sec"]},)"
        R"({"name":"bob","accounts":["sec-shared"]},)"
        R"({"name":"iris","accounts":["grok-missing"]},)"
        R"({"name":"emma","accounts":["agy-main"]}]})"
        "\n";
    put(v1 + "/nexus-config/accounts.json", acc_json);
    put(v1 + "/nexus-config/ais.json", ais_json);

    put(v1 + "/accounts/claude-main/verified-claude.json", R"({"email":"c@example.test"})");
    put(v1 + "/harness/codex/codex-main/.codex/auth.json", R"({"auth_mode":"chatgpt"})");
    put(v1 + "/harness/codex/codex-main/.codex/config.toml", "model = \"gpt-5\"\n");
    put(v1 + "/accounts/aurora/.config/muse/auth.json", R"({"providers":{"meta":{"mechanism":"oauth"}}})");
    // In v1.0.80, harness/codex/<name> is always keyed by account name: alice (primary "johnny") receives it.
    put(v1 + "/harness/codex/johnny/.codex/auth.json", R"({"auth_mode":"johnny-v1-acct"})");
    put(v1 + "/harness/grok/sec-shared/.grok/auth.json", R"({"oidc":"sec-for-bob"})");
    put(v1 + "/harness/grok/orphan-sec/.grok/auth.json", R"({"oidc":"orphan-no-primary"})");
    put(v1 + "/harness/grok/grok-main/.grok/auth.json", R"({"oidc":"xai"})");
    put(v1 + "/harness/grok/grok-main/nexus-agent.md", "old profile\n");
    put(v1 + "/harness/antigravity/agy-main/.gemini/antigravity-cli/antigravity-oauth-token",
        R"({"access_token":"ya29.test"})");
    put(v1 + "/harness/antigravity/agy-main/.gemini/antigravity-cli/settings.json", R"({"deny":[]})");

    ImportReport rep;
    const Status st = import(v1, to, rep);
    check(st.ok(), "vendor login seeding import succeeds: " + st.message);

    // F2 (roster order over primary accounts): stella gets codex-main, skye does NOT!
    const std::string stella_cx = to + "/harness/codex/stella/.codex/auth.json";
    check(slurp(stella_cx) == R"({"auth_mode":"chatgpt"})", "stella (first in roster) received codex auth.json");
    struct stat fst{};
    check(::lstat(stella_cx.c_str(), &fst) == 0 && S_ISREG(fst.st_mode) && (fst.st_mode & 0777) == 0600,
          "stella codex auth.json is regular 0600");
    // The person's settings of the account go to each AI on it (importer_homes.cpp); a login to one.
    check(fs::exists(to + "/harness/codex/stella/.codex/config.toml") &&
              fs::exists(to + "/harness/codex/skye/.codex/config.toml"),
          "both AIs on codex-main received its config.toml");
    check(!fs::exists(to + "/harness/codex/skye/.codex/auth.json"),
          "F2: second AI skye on shared codex-main starts with no copied codex login");
    check(!fs::exists(to + "/harness/codex/stella/.local"),
          "F1: no marker written inside AI-writable .local");
    check(slurp(to + "/migration/login-seeded/codex-main") == "stella\n",
          "F1: server-held marker records stella for codex-main");

    // F2 (name == account even when second in roster): aurora gets account "aurora" (muse), vega does NOT!
    check(slurp(to + "/harness/muse/aurora/.config/muse/auth.json") ==
              R"({"providers":{"meta":{"mechanism":"oauth"}}})",
          "F2: aurora (name == account, second in roster) received muse auth.json");
    check(!fs::exists(to + "/harness/muse/vega/.config/muse/auth.json"),
          "F2: vega (first in roster) did not receive shared account named aurora");
    check(slurp(to + "/migration/login-seeded/aurora") == "aurora\n",
          "server-held marker records aurora for account aurora");

    // Item 5: v1 harness/codex/johnny is an account folder in v1, so alice (primary "johnny") receives it!
    check(slurp(to + "/harness/codex/alice/.codex/auth.json") == R"({"auth_mode":"johnny-v1-acct"})",
          "alice received v1 account-keyed harness/codex/johnny auth.json");
    check(slurp(to + "/migration/login-seeded/johnny") == "alice\n",
          "server-held marker records alice for account johnny");

    // Item 2 (primary vs secondary): alice lists ["johnny","sec-shared","orphan-sec"] while bob has primary "sec-shared":
    // bob (primary) wins "sec-shared", NOT alice; and "orphan-sec" (no AI's primary) goes to alice, who lists it.
    check(slurp(to + "/harness/grok/bob/.grok/auth.json") == R"({"oidc":"sec-for-bob"})",
          "F2: bob (primary sec-shared) received grok auth.json instead of earlier secondary-holder alice");
    check(!fs::exists(to + "/harness/grok/alice/.grok/auth.json"),
          "F2: alice did not receive secondary account sec-shared or orphan-sec");
    check(slurp(to + "/migration/login-seeded/sec-shared") == "bob\n",
          "server-held marker records bob for sec-shared");
    check(slurp(to + "/harness-accounts/grok/alice/orphan-sec/.grok/auth.json") == R"({"oidc":"orphan-no-primary"})" &&
              slurp(to + "/migration/login-seeded/orphan-sec") == "alice\n",
          "an account no AI starts on goes to the one that lists it, in a home of its own");
    check(!fs::exists(to + "/harness-accounts/grok/alice/sec-shared/.grok/auth.json"), "and one that is another AI's does not");

    // Nit 2: missing login grok-missing writes no marker!
    check(!fs::exists(to + "/migration/login-seeded/grok-missing"),
          "Nit 2: missing v1 login writes no login-seeded marker");

    check(slurp(to + "/harness/grok/johnny/.grok/auth.json") == R"({"oidc":"xai"})",
          "johnny received grok auth.json");
    check(!fs::exists(to + "/harness/grok/johnny/nexus-agent.md"),
          "johnny did not receive non-login nexus-agent.md");
    check(slurp(to + "/harness/antigravity/emma/.gemini/antigravity-cli/antigravity-oauth-token") ==
              R"({"access_token":"ya29.test"})",
          "emma received antigravity-oauth-token");
    check(!fs::exists(to + "/harness/claude/rowan"),
          "Claude login stays out of writable harness/claude/rowan");

    // F2: import-receipt records shared_login notes!
    const std::string receipt = slurp(to + "/" + kImportReceiptName);
    check(receipt.find("note\tshared_login\tcodex-main\tcodex\tseeded=stella\tsign_in_required=skye\n") !=
              std::string::npos,
          "import-receipt notes shared codex-main seeded to stella with skye requiring sign-in");
    check(receipt.find("note\tshared_login\taurora\tmuse\tseeded=aurora\tsign_in_required=vega\n") !=
              std::string::npos,
          "import-receipt notes shared account aurora seeded to aurora with vega requiring sign-in");
    check(receipt.find("note\tshared_login\tsec-shared\tgrok\tseeded=bob\tsign_in_required=alice\n") !=
              std::string::npos,
          "import-receipt notes sec-shared seeded to bob with secondary holder alice requiring sign-in");

    // A vendor login file in v1 that is a symlink is never followed: that login is not carried, a notice says so.
    const std::string v1_sym = t.path + "/v1-sym", to_sym = t.path + "/v2-sym";
    make_v1(v1_sym, false);
    put(v1_sym + "/nexus-config/accounts.json", acc_json);
    put(v1_sym + "/nexus-config/ais.json", ais_json);
    put(t.path + "/outside-secret.json", "SECRET");
    fs::create_directories(v1_sym + "/harness/codex/codex-main/.codex");
    fs::create_symlink(t.path + "/outside-secret.json",
                       v1_sym + "/harness/codex/codex-main/.codex/auth.json");
    ImportReport sym_rep;
    const Status sym_st = import(v1_sym, to_sym, sym_rep);
    const auto left_out = [](const ImportReport& r) {
        return std::any_of(r.notices.begin(), r.notices.end(), [](const auto& n) {
            return n.second.rfind("account codex-main: its sign-in is not carried", 0) == 0;
        });
    };
    check(sym_st.ok() && left_out(sym_rep), "a symlinked vendor login file in v1 is a notice: " + sym_st.message);
    check(!fs::exists(to_sym + "/harness/codex/stella") && !fs::exists(to_sym + "/migration/login-seeded/codex-main"),
          "and nothing of it is carried");

    // Nit 3: a vendor login file over 1 MiB is left out by the stat bound, before reading into memory.
    const std::string v1_big = t.path + "/v1-big", to_big = t.path + "/v2-big";
    make_v1(v1_big, false);
    put(v1_big + "/nexus-config/accounts.json", acc_json);
    put(v1_big + "/nexus-config/ais.json", ais_json);
    put(v1_big + "/harness/codex/codex-main/.codex/auth.json", std::string(1048577, 'x'));
    ImportReport big_rep;
    const Status big_st = import(v1_big, to_big, big_rep);
    check(big_st.ok() && left_out(big_rep) && !fs::exists(to_big + "/harness/codex/stella"),
          "Nit 3: a >1 MiB vendor login file in v1 is a notice: " + big_st.message);
}
void no_roster() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_v1(v1, false);
    ImportReport rep;
    const Status st = import(v1, to, rep);
    check(st.ok(), "a v1 with no roster imports: " + st.message);
    check(kind_of(rep, "roster") != nullptr && kind_of(rep, "roster")->count == 0, "its roster count is 0");
    check(!fs::exists(to + "/nexus-config"), "no roster is written");
    check(state_of(to) == ImportState::Complete, "it is complete");
}

}  // namespace

// The directory's listing goes wrong once the store is written, and does not name it: the import is not sealed, and stays in progress.
class StoreUnlisted final : public nexus::app::migration::testing::ShimFs {
public:
    StoreUnlisted(nexus::app::store::Fs& inner, std::string to) : ShimFs(inner), to_(std::move(to)) {}
    nexus::app::store::Status list(const std::string& dir, std::vector<std::string>& names) override {
        const auto st = inner().list(dir, names);
        if (dir == to_) names.erase(std::remove(names.begin(), names.end(), std::string("store")), names.end());
        return st;
    }

protected:
    nexus::app::store::Status before(const char*, const std::string&, bool) override { return nexus::app::store::Status::ok(); }

private:
    std::string to_;
};

void store_not_listed() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_v1(v1);
    std::optional<StoreUnlisted> shim;
    ImportReport rep;
    const Status st = import(v1, to, rep, keep(shim, to));
    check(!st.ok() && st.message.find("not sealed") != std::string::npos, "an import whose store is not listed fails: " + st.message);
    check(state_of(to) == ImportState::InProgress && !fs::exists(to + "/" + std::string(kImportReceiptName)), "and has no receipt");
}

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
    overlap_by_identity();
    pinned_against_swap();
    pinned_store_against_swap();
    root_listed_twice();
    hard_link_never_written_through();
    existing_below_root_refused();
    marker_race();
    device_leaf_not_opened();
    vendor_logins_seeded_per_ai();
    store_not_listed();
    if (failures != 0) {
        std::fprintf(stderr, "app_migration_importer_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_migration_importer_test: all checks passed\n");
    return 0;
}
