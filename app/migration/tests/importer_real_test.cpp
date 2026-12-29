// The importer on a real-shaped v1.0.80 directory (row 5.2): the `current` link, the house, files read as streams,
// and a v1 that writes while it is read.
//
//   stream_bounded              a file of several MiB streams in pieces of at most kV1StreamPiece bytes, whatever its
//                               size; the record's size and SHA-256 are the file's; a limit reads only that much
//   stream_takes_length_at_open bytes v1 appends during the read are not part of it; a file cut during the read is
//                               ConcurrentV1Mutation, never a short read taken as whole
//   resolve_current             v1's current -> builds/active/current -> pair -> ../<hash> resolves to builds/<hash>,
//                               every link recorded in order; an absolute target inside v1 is taken
//   resolve_refuses             a link out of v1 (absolute, or through ..), to v1 itself, to nothing, a loop, and a file
//                               in the middle of a path are refused; a missing first component is "not there"
//   build_kind                  the receipt names the build; a build that writes a newer store reader, a build without
//                               its formats, or a link out of v1 refuses with --to absent; no current: count 0
//   house_end_to_end            edges, turns, asked/started and a round are carried byte for byte, complete lines
//                               only; names v1 never reads are not read; counts and checksum are over what was written
//   house_left                  a house file without its header, a house that is a file, a link in the house
//   house_large                 a house file of many pieces carries every record, the unfinished last line left out
//   house_appended_during_run   v1 appends to a house file between the importer's read and its write: the import
//                               carries what it read and counts it the same
//   house_rewritten_during_run  v1 changes a house file in place after the importer read it: the snapshot's check
//                               sees it, every kind reads again, and the import carries the new bytes
//   changed_after_snapshot      v1 changes a house file after the snapshot is taken, before it is carried: the run
//                               fails, --to stays marked in progress, and the engine's gate refuses it
//   verify_each_change          V1Source::verify sees a file replaced by rename (same bytes), touched, grown when
//                               v1 replaces it, cut or rewritten when v1 appends to it, made where it was missing,
//                               removed, a directory's new entry and a link's new target; and not an append
//   sealed_reads                after the snapshot: a file not read before, a listing and a link are refused; a file
//                               read before is read no further than then, as it was then if v1 replaced it since, and
//                               a change in place is a change
//   snapshot_rereads            v1 replaces ais.json, adds a round, switches its current build or makes the roster
//                               after the importer read past them: read again, and the import carries what v1 then held
//   snapshot_refusal_rereads    files read at different moments that do not agree (an AI's account renamed between
//                               the two roster files): read again, never refused for a mix v1 never held
//   snapshot_gives_up           a v1 that changes under every read: refused after snapshot_attempts reads, --to
//                               never made
//   friends_json                a server directory not started since the AIs file's rename keeps friends.json: it is
//                               read in ais.json's place and written as ais.json
//   fd_limit (own process)      an import raises its soft open-file limit to the hard one; out of descriptors anyway,
//                               it is refused saying why, with nothing written
//   running_v1 (functional)     a thread plays v1 replacing its roster again and again while imports run: each import
//                               is either complete with a roster v1 held at one moment, or refused with nothing
//                               written; never a pair torn across a change
//   real_shaped_v1              a whole v1.0.80-shaped tree, with a FIFO where server.sock is and a dangling `.current-`
//                               link a switch left: it imports complete, reads none of them, and v1 is unchanged
//
// No real time, no network, no sockets: everything lives in a directory made under the test's own working directory.
#include "../importer.h"
#include "../v1_json.h"
#include "../v1_parsers.h"
#include "importer_v1_fixture.h"

#include "../../store/fs.h"
#include "../../../core/crypto/pq_sign.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <atomic>
#include <cstring>
#include <thread>

#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace nexus::app::migration;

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
        std::string tmpl = (fs::current_path() / "real-XXXXXX").string();
        if (char* made = ::mkdtemp(tmpl.data())) path = made;
        char buf[PATH_MAX];
        if (!path.empty() && ::realpath(path.c_str(), buf) != nullptr) path = buf;
    }
    ~TempDir() {
        if (path.empty()) return;
        std::error_code ec;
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

void append(const std::string& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::app);
    out << bytes;
}

std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

std::string tree_hash(const std::string& root) {
    std::vector<std::string> lines;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        const std::string p = it->path().string();
        struct stat st{};
        if (::lstat(p.c_str(), &st) != 0) continue;
        std::string line = p + " " + std::to_string(st.st_mode) + " " + std::to_string(st.st_size);
        if (S_ISLNK(st.st_mode)) line += " -> " + fs::read_symlink(p, ec).string();
        if (S_ISREG(st.st_mode)) line += " " + sha256_hex_str(slurp(p));
        lines.push_back(line);
    }
    std::sort(lines.begin(), lines.end());
    std::string all;
    for (const auto& l : lines) all += l + "\n";
    return all;
}

const std::string kBuild = "b1d0c0ffee000000000000000000000000000000000000000000000000000003";
const std::string kPrev = "b1d0c0ffee000000000000000000000000000000000000000000000000000004";
const std::string kFormats =
    "# made by nexus-server builds formats\nformat store-record 3 3\nformat store-snapshot 4 4\nformat config 2 2\n"
    "format link 7 6\n";

// v1.0.80's builds: two placed builds, the pair naming the current one and the previous, the pointer, and the stable
// link (src/server/build_manifest.h, builds.h).
void make_builds(const std::string& v1, const std::string& formats = kFormats) {
    put(v1 + "/builds/" + kBuild + "/formats", formats);
    put(v1 + "/builds/" + kBuild + "/manifest", "dir bin\n");
    put(v1 + "/builds/" + kPrev + "/formats", kFormats);
    const std::string pair = "pair-" + kBuild + "-" + kPrev;
    fs::create_directories(v1 + "/builds/" + pair);
    fs::create_symlink("../" + kBuild, v1 + "/builds/" + pair + "/current");
    fs::create_symlink("../" + kPrev, v1 + "/builds/" + pair + "/previous");
    fs::create_symlink(pair, v1 + "/builds/active");
    fs::create_symlink("builds/active/current", v1 + "/current");
}

const std::string kEdgesHead = "nexus-house-edges 1\n";
const std::string kEdgeRec = "kind=report\tid=e1\tai=alder\tdid=opened a tab\thappened=it hung\texpected=it opens\n";
const std::string kTurns = "nexus-house-turns 1\nkind=ok\tai=alder\tbuild=" + std::string(8, 'a') + "\tat=1000\n";
const std::string kStarted = "nexus-house-started 1\nkind=started\tat=1000\n";
const std::string kRound = "nexus-house-asked 1\nkind=round\tat=1000\tbuild=x\nkind=asked\tai=alder\tat=1001\n";

void make_house(const std::string& v1) {
    put(v1 + "/house/edges", kEdgesHead + kEdgeRec + kEdgeRec + "kind=report\tid=e2\tai=bi");  // the last unfinished
    put(v1 + "/house/turns", kTurns);
    put(v1 + "/house/asked/started", kStarted);
    put(v1 + "/house/asked/2026-12-01", kRound);
    put(v1 + "/house/asked/not-a-round", "nexus-house-asked 1\nkind=round\n");  // v1 never reads it
    put(v1 + "/house/notes.txt", "a person's own note\n");                       // nor this
}

const KindTally* kind_of(const ImportReport& rep, const std::string& name) {
    for (const auto& [n, tally] : rep.kinds) {
        if (n == name) return &tally;
    }
    return nullptr;
}

// Counts a run's steps, and acts at one of them.
class Steps final : public ImportObserver {
public:
    void on_step(std::string_view step, std::string_view kind) override {
        seen.push_back(std::string(step) + (kind.empty() ? "" : " " + std::string(kind)));
        if (at && step == at_step) at();
    }
    std::size_t count(const std::string& step) const {
        return static_cast<std::size_t>(std::count_if(seen.begin(), seen.end(), [&](const std::string& s) {
            return s == step || s.rfind(step + " ", 0) == 0;
        }));
    }
    std::vector<std::string> seen;
    std::string at_step;
    std::function<void()> at;
};

Status import(const std::string& from, const std::string& to, ImportReport& rep,
              std::vector<std::unique_ptr<ImportKind>>* kinds = nullptr, ImportObserver* observer = nullptr,
              int attempts = kImportSnapshotAttempts) {
    ImportOptions o;
    o.from = from;
    o.to = to;
    o.kinds = kinds;
    o.observer = observer;
    o.snapshot_attempts = attempts;
    return run_import(o, rep);
}

// As v1 writes a whole file: a new file beside it, renamed over it.
void replace(const std::string& path, const std::string& bytes) {
    put(path + ".tmp", bytes);
    fs::rename(path + ".tmp", path);
}

bool read_listed(const ImportReport& rep, const std::string& rel) {
    return std::any_of(rep.v1_reads.begin(), rep.v1_reads.end(), [&](const V1ReadRecord& r) { return r.rel_path == rel; });
}

std::unique_ptr<V1Source> open_v1(const std::string& dir) {
    std::unique_ptr<V1Source> v1;
    const Status st = V1Source::open(dir, v1);
    check(st.ok(), "V1Source opens " + dir + ": " + st.message);
    return v1;
}

// ---- Streams ----

void stream_bounded() {
    TempDir t;
    std::string big;
    big.reserve((5u << 20) + 123);
    for (std::size_t i = 0; i < (5u << 20) + 123; ++i) big.push_back(static_cast<char>((i * 2654435761u) >> 13));
    put(t.path + "/v1/store/snapshot", big);
    auto v1 = open_v1(t.path + "/v1");
    if (!v1) return;
    std::size_t pieces = 0;
    std::size_t largest = 0;
    std::size_t total = 0;
    nexus::core::crypto::Sha256Stream sum;
    bool exists = false;
    const Status st = v1->stream_file(
        "store/snapshot",
        [&](std::string_view piece) {
            ++pieces;
            largest = std::max(largest, piece.size());
            total += piece.size();
            sum.update(piece);
            return Status::Ok();
        },
        exists);
    check(st.ok() && exists, "a large file streams: " + st.message);
    check(largest <= kV1StreamPiece, "no piece is larger than kV1StreamPiece");
    check(pieces >= big.size() / kV1StreamPiece, "the file came in many pieces");
    check(total == big.size(), "every byte came");
    const std::string want = sha256_hex_str(big);
    check(sum.finish_hex() == want, "the pieces are the file");
    check(v1->reads().size() == 1 && v1->reads()[0].size == big.size() && v1->reads()[0].sha256 == want,
          "the stream is recorded with the file's size and SHA-256");

    std::string head;
    check(v1->stream_file(
                "store/snapshot",
                [&](std::string_view piece) {
                    head.append(piece.data(), piece.size());
                    return Status::Ok();
                },
                exists, 1000)
              .ok(),
          "a limited stream reads");
    check(head == big.substr(0, 1000), "a limit reads only that much from the start");
    check(v1->reads().back().size == 1000 && v1->reads().back().sha256 == sha256_hex_str(head),
          "the limited read is recorded as what it read");

    // A piece's refusal ends the read with it.
    std::size_t seen = 0;
    const Status stop = v1->stream_file(
        "store/snapshot",
        [&](std::string_view) {
            ++seen;
            return Status::Refused("enough");
        },
        exists);
    check(stop.code == StatusCode::Refused && stop.message == "enough" && seen == 1, "a piece's refusal ends the read");

    bool missing_exists = true;
    check(v1->stream_file("store/none", [](std::string_view) { return Status::Ok(); }, missing_exists).ok() &&
              !missing_exists,
          "a missing file is not there, and Ok");
}

void stream_takes_length_at_open() {
    TempDir t;
    const std::string log = t.path + "/v1/store/log";
    const std::string first(3 * kV1StreamPiece + 7, 'r');
    put(log, first);
    auto v1 = open_v1(t.path + "/v1");
    if (!v1) return;
    std::string got;
    bool exists = false;
    // v1 appends a record while the importer reads: the read ends where the file ended when it was opened.
    Status st = v1->stream_file(
        "store/log",
        [&](std::string_view piece) {
            if (got.empty()) append(log, std::string(5 * kV1StreamPiece, 'n'));
            got.append(piece.data(), piece.size());
            return Status::Ok();
        },
        exists);
    check(st.ok() && got == first, "bytes appended during the read are not part of it");
    check(v1->reads().back().size == first.size() && v1->reads().back().sha256 == sha256_hex_str(first),
          "the read is recorded at the length it had when opened");

    // v1 cuts the file during the read (a journal cutting a failed batch): the read is refused as changed.
    put(log, first);
    got.clear();
    st = v1->stream_file(
        "store/log",
        [&](std::string_view piece) {
            if (got.empty()) check(::truncate(log.c_str(), 10) == 0, "the test cuts the log");
            got.append(piece.data(), piece.size());
            return Status::Ok();
        },
        exists);
    check(st.code == StatusCode::ConcurrentV1Mutation, "a file cut during the read is a change under the read: " +
                                                           std::string(status_code_name(st.code)) + " " + st.message);
}

// ---- Links ----

void resolve_current() {
    TempDir t;
    const std::string v1dir = t.path + "/v1";
    make_builds(v1dir);
    auto v1 = open_v1(v1dir);
    if (!v1) return;
    std::string out;
    bool exists = false;
    Status st = v1->resolve("current", out, exists);
    check(st.ok() && exists && out == "builds/" + kBuild, "current resolves to the placed build: " + out + " " + st.message);
    const std::string pair = "pair-" + kBuild + "-" + kPrev;
    check(v1->links().size() == 3 && v1->links()[0].rel_path == "current" &&
              v1->links()[0].target == "builds/active/current" && v1->links()[1].rel_path == "builds/active" &&
              v1->links()[1].target == pair && v1->links()[2].rel_path == "builds/" + pair + "/current" &&
              v1->links()[2].target == "../" + kBuild,
          "each link on the way is recorded in order, with its target");
    std::string formats;
    check(v1->read_file(out + "/formats", formats, exists).ok() && formats == kFormats,
          "the resolved path is read with the no-follow readers");
    check(!v1->read_file("current/formats", formats, exists).ok(), "the readers themselves never follow current");

    // A path with no link in it resolves to itself; an absolute target inside v1 is taken.
    check(v1->resolve("builds/" + kBuild + "/formats", out, exists).ok() && out == "builds/" + kBuild + "/formats",
          "a path without links resolves to itself");
    fs::create_symlink(v1->root() + "/builds/" + kPrev, v1dir + "/previous-abs");
    st = v1->resolve("previous-abs", out, exists);
    check(st.ok() && out == "builds/" + kPrev, "an absolute target inside v1 is taken: " + st.message);
    bool none_exists = true;
    check(v1->resolve("not-there", out, none_exists).ok() && !none_exists, "a missing link is not there, and Ok");
}

void expect_resolve_refused(V1Source& v1, const std::string& rel, const std::string& what) {
    std::string out;
    bool exists = false;
    const Status st = v1.resolve(rel, out, exists);
    check(st.code == StatusCode::Refused, what + ": refused (got " + status_code_name(st.code) + " " + out + ")");
}

void resolve_refuses() {
    TempDir t;
    const std::string v1dir = t.path + "/v1";
    put(t.path + "/outside/formats", kFormats);
    put(v1dir + "/plain", "a file\n");
    fs::create_directories(v1dir + "/builds");
    fs::create_symlink(t.path + "/outside", v1dir + "/abs-out");
    fs::create_symlink("../outside", v1dir + "/rel-out");
    fs::create_symlink("../../outside", v1dir + "/builds/deep-out");
    fs::create_symlink("builds/../../outside", v1dir + "/through-out");
    fs::create_symlink(".", v1dir + "/self");
    fs::create_symlink("builds/..", v1dir + "/self2");
    fs::create_symlink("nowhere", v1dir + "/dangling");
    fs::create_symlink("loop-b", v1dir + "/loop-a");
    fs::create_symlink("loop-a", v1dir + "/loop-b");
    fs::create_symlink("plain/inside", v1dir + "/through-file");
    fs::create_symlink(v1dir + "-sibling", v1dir + "/prefix-sibling");
    auto v1 = open_v1(v1dir);
    if (!v1) return;
    expect_resolve_refused(*v1, "abs-out", "an absolute link out of v1");
    expect_resolve_refused(*v1, "abs-out/formats", "a path through an absolute link out of v1");
    expect_resolve_refused(*v1, "rel-out", "a relative link out of v1");
    expect_resolve_refused(*v1, "builds/deep-out", "a link out of v1 from a directory inside it");
    expect_resolve_refused(*v1, "through-out", "a link whose .. leaves v1 part way");
    expect_resolve_refused(*v1, "self", "a link to v1 itself");
    expect_resolve_refused(*v1, "self2", "a link back to v1 itself through ..");
    expect_resolve_refused(*v1, "dangling", "a link to nothing");
    expect_resolve_refused(*v1, "loop-a", "a loop");
    expect_resolve_refused(*v1, "through-file", "a link through a regular file");
    expect_resolve_refused(*v1, "prefix-sibling", "a link to a sibling whose name starts with v1's");
    expect_resolve_refused(*v1, "../v1/plain", "a .. in the path asked for");
    expect_resolve_refused(*v1, "/etc", "an absolute path asked for");
}

// ---- The v1 build kind ----

void build_kind() {
    TempDir t;
    {
        const std::string v1 = t.path + "/v1";
        make_builds(v1);
        ImportReport rep;
        const Status st = import(v1, t.path + "/v2", rep);
        check(st.ok(), "a v1 with a placed current build imports: " + st.message);
        const KindTally* b = kind_of(rep, "v1_build");
        check(b != nullptr && b->count == 1, "the build kind counts the build");
        check(b != nullptr && b->sha256 == sha256_hex_str("builds/" + kBuild + "\n" + std::to_string(kFormats.size()) +
                                                          "\n" + kFormats),
              "its checksum is over the build's path and formats");
        const std::string receipt = slurp(t.path + "/v2/" + kImportReceiptName);
        check(receipt.find("link\tcurrent\tbuilds/active/current\n") != std::string::npos,
              "the receipt lists the links followed");
        check(receipt.find("read\tbuilds/" + kBuild + "/formats\t") != std::string::npos,
              "the receipt lists the formats file read");
        check(!read_listed(rep, "builds/" + kPrev + "/formats"), "the previous build is not read");
    }
    {
        const std::string v1 = t.path + "/newer";
        make_builds(v1, "format store-record 5 4\nformat store-snapshot 4 4\n");
        ImportReport rep;
        const Status st = import(v1, t.path + "/v2-newer", rep);
        check(st.code == StatusCode::Refused, "a build writing records for a newer reader refuses: " + st.message);
        check(!fs::exists(t.path + "/v2-newer"), "and --to is never made");
    }
    {
        const std::string v1 = t.path + "/snapnewer";
        make_builds(v1, "format store-record 3 3\nformat store-snapshot 6 5\n");
        ImportReport rep;
        check(import(v1, t.path + "/v2-snap", rep).code == StatusCode::Refused,
              "a build writing snapshots for a newer reader refuses");
        check(!fs::exists(t.path + "/v2-snap"), "and --to is never made");
    }
    {
        const std::string v1 = t.path + "/badformats";
        make_builds(v1, "format store-record three 3\n");
        ImportReport rep;
        check(import(v1, t.path + "/v2-bad", rep).code == StatusCode::Refused, "an unreadable formats file refuses");
    }
    {
        const std::string v1 = t.path + "/noformats";
        make_builds(v1);
        fs::remove(v1 + "/builds/" + kBuild + "/formats");
        ImportReport rep;
        check(import(v1, t.path + "/v2-nof", rep).code == StatusCode::Refused, "a build without formats refuses");
        check(!fs::exists(t.path + "/v2-nof"), "and --to is never made");
    }
    {
        const std::string v1 = t.path + "/escape";
        put(t.path + "/elsewhere/formats", kFormats);
        fs::create_directories(v1);
        fs::create_symlink(t.path + "/elsewhere", v1 + "/current");
        ImportReport rep;
        const Status st = import(v1, t.path + "/v2-esc", rep);
        check(st.code == StatusCode::Refused, "a current that points outside v1 refuses: " + st.message);
        check(!fs::exists(t.path + "/v2-esc"), "and --to is never made");
        check(!read_listed(rep, "current/formats"), "nothing outside v1 is read");
    }
    {
        const std::string v1 = t.path + "/nobuild";
        fs::create_directories(v1);
        ImportReport rep;
        check(import(v1, t.path + "/v2-none", rep).ok(), "a v1 with no current imports");
        check(kind_of(rep, "v1_build") != nullptr && kind_of(rep, "v1_build")->count == 0, "its build count is 0");
    }
}

// ---- The house kind ----

void house_end_to_end() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_house(v1);
    ImportReport rep;
    const Status st = import(v1, to, rep);
    check(st.ok(), "a v1 with a house imports: " + st.message);
    check(slurp(to + "/house/edges") == kEdgesHead + kEdgeRec + kEdgeRec, "edges is carried, its complete lines only");
    check(slurp(to + "/house/turns") == kTurns, "turns is carried");
    check(slurp(to + "/house/asked/started") == kStarted, "asked/started is carried");
    check(slurp(to + "/house/asked/2026-12-01") == kRound, "a round is carried");
    check(!fs::exists(to + "/house/asked/not-a-round") && !fs::exists(to + "/house/notes.txt"),
          "what v1 never reads is not carried");
    check(!read_listed(rep, "house/asked/not-a-round") && !read_listed(rep, "house/notes.txt"),
          "and not even read");
    const KindTally* h = kind_of(rep, "house");
    check(h != nullptr && h->count == 2 + 1 + 1 + 2, "the count is the records: 2 edges, a turn, a start, 2 in the round");
    // The checksum: "<rel>\n<length>\n<bytes>" per file written, in the order written (asked/ first: v1's names sorted).
    std::string summed;
    for (const auto& [rel, bytes] : std::vector<std::pair<std::string, std::string>>{
             {"house/asked/2026-12-01", kRound},
             {"house/asked/started", kStarted},
             {"house/edges", kEdgesHead + kEdgeRec + kEdgeRec},
             {"house/turns", kTurns}}) {
        summed += rel + "\n" + std::to_string(bytes.size()) + "\n" + bytes;
    }
    check(h != nullptr && h->sha256 == sha256_hex_str(summed), "the checksum is over what was written");

    TempDir none;
    fs::create_directories(none.path + "/v1");
    ImportReport rep2;
    check(import(none.path + "/v1", none.path + "/v2", rep2).ok(), "a v1 with no house imports");
    check(kind_of(rep2, "house") != nullptr && kind_of(rep2, "house")->count == 0, "its house count is 0");
    check(!fs::exists(none.path + "/v2/house"), "and no house is written");
}

// A house file v1 would not read either stays in v1, and is said; the rest of v1 comes.
void house_left() {
    TempDir t;
    const auto said = [](const ImportReport& rep) {
        std::string out;
        for (const auto& [kind, line] : rep.notices) {
            if (kind == "house" && line.find(kCameWithout) == 0) out += line + "\n";
        }
        return out;
    };
    {
        const std::string v1 = t.path + "/a";
        put(v1 + "/house/edges", "nexus-house-turns 1\nkind=ok\n");
        ImportReport rep;
        const Status st = import(v1, t.path + "/a2", rep);
        check(st.ok() && said(rep).find("house/edges does not start with") != std::string::npos, "edges without its header: " + st.message + said(rep));
        check(!fs::exists(t.path + "/a2/house/edges"), "and it is not carried");
    }
    {
        const std::string v1 = t.path + "/b";
        put(v1 + "/house/asked/2026-12-02", "something else\nkind=round\n");
        ImportReport rep;
        check(import(v1, t.path + "/b2", rep).ok() && !said(rep).empty(), "a round without its header");
    }
    {
        const std::string v1 = t.path + "/c";
        put(v1 + "/house", "a file, not v1's house\n");
        ImportReport rep;
        check(import(v1, t.path + "/c2", rep).ok() && !said(rep).empty(), "a house that is a file");
    }
    {
        const std::string v1 = t.path + "/d";
        put(t.path + "/elsewhere-edges", kEdgesHead + kEdgeRec);
        fs::create_directories(v1 + "/house");
        fs::create_symlink(t.path + "/elsewhere-edges", v1 + "/house/edges");
        ImportReport rep;
        check(import(v1, t.path + "/d2", rep).ok() && !said(rep).empty() && !fs::exists(t.path + "/d2/house/edges"), "a house file that is a link");
        check(!read_listed(rep, "house/edges"), "and the link is not followed");
    }
    {
        // A file with no complete line yet (v1's first write, cut): nothing to carry, and no header to check.
        const std::string v1 = t.path + "/e";
        put(v1 + "/house/edges", "nexus-hou");
        ImportReport rep;
        check(import(v1, t.path + "/e2", rep).ok(), "a house file with no complete line imports");
        check(!fs::exists(t.path + "/e2/house/edges"), "and is not carried");
    }
}

void house_large() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    std::string edges = kEdgesHead;
    std::size_t records = 0;
    while (edges.size() < 6 * kV1StreamPiece + 100) {
        edges += "kind=told\tid=e" + std::to_string(records) + "\tai=alder\n";
        ++records;
    }
    put(v1 + "/house/edges", edges + "kind=told\tid=cut");
    ImportReport rep;
    check(import(v1, to, rep).ok(), "a large house file imports");
    check(slurp(to + "/house/edges") == edges, "every complete record is carried, across many pieces");
    check(kind_of(rep, "house") != nullptr && kind_of(rep, "house")->count == records, "and counted");
}

// A kind that acts as v1 does while the importer runs: its read() changes a v1 file after the kinds before it have
// read theirs (a run reads every kind before it writes any).
class V1Writer final : public ImportKind {
public:
    explicit V1Writer(std::function<void()> act) : act_(std::move(act)) {}
    std::string_view name() const noexcept override { return "v1_writer"; }
    Status read(V1Source&) override {
        act_();
        return Status::Ok();
    }
    Status write(V1Source&, ImportSink&) override { return Status::Ok(); }
    KindTally tally() const override { return {0, sha256_hex_str("")}; }

private:
    std::function<void()> act_;
};

void house_appended_during_run() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    put(v1 + "/house/edges", kEdgesHead + kEdgeRec);
    std::vector<std::unique_ptr<ImportKind>> kinds;
    kinds.push_back(make_house_kind());
    kinds.push_back(std::make_unique<V1Writer>([&] { append(v1 + "/house/edges", kEdgeRec + kEdgeRec); }));
    ImportReport rep;
    const Status st = import(v1, to, rep, &kinds);
    check(st.ok(), "an import while v1 appends to a house file succeeds: " + st.message);
    check(slurp(to + "/house/edges") == kEdgesHead + kEdgeRec, "it carries what it read, not what came after");
    check(kind_of(rep, "house") != nullptr && kind_of(rep, "house")->count == 1, "and counts the same");
}

void house_rewritten_during_run() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    put(v1 + "/house/edges", kEdgesHead + kEdgeRec);
    std::string other = kEdgesHead + kEdgeRec;
    other[kEdgesHead.size()] = 'K';
    std::vector<std::unique_ptr<ImportKind>> kinds;
    kinds.push_back(make_house_kind());
    kinds.push_back(std::make_unique<V1Writer>([&] {
        // Same length, other bytes, in place: only the bytes themselves can tell.
        const int fd = ::open((v1 + "/house/edges").c_str(), O_WRONLY | O_CLOEXEC);
        check(fd >= 0 && ::pwrite(fd, other.data(), other.size(), 0) == static_cast<ssize_t>(other.size()),
              "the test rewrites edges in place");
        if (fd >= 0) ::close(fd);
    }));
    Steps steps;
    ImportReport rep;
    const Status st = import(v1, to, rep, &kinds, &steps);
    check(st.ok(), "a house file rewritten after it was read is read again: " + st.message);
    check(steps.count("v1_changed") == 1, "the snapshot's check saw the change once");
    check(slurp(to + "/house/edges") == other, "the import carries the bytes v1 held when the snapshot was taken");
}

void changed_after_snapshot() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    put(v1 + "/house/edges", kEdgesHead + kEdgeRec);
    Steps steps;
    steps.at_step = "verified";
    steps.at = [&] {
        std::string other = kEdgesHead + kEdgeRec;
        other[kEdgesHead.size()] = 'K';
        const int fd = ::open((v1 + "/house/edges").c_str(), O_WRONLY | O_CLOEXEC);
        check(fd >= 0 && ::pwrite(fd, other.data(), other.size(), 0) == static_cast<ssize_t>(other.size()),
              "the test rewrites edges in place");
        if (fd >= 0) ::close(fd);
    };
    ImportReport rep;
    const Status st = import(v1, to, rep, nullptr, &steps);
    check(st.code == StatusCode::ConcurrentV1Mutation, "a house file rewritten after the snapshot fails the run: " +
                                                          std::string(status_code_name(st.code)) + " " + st.message);
    ImportState s = ImportState::NotStarted;
    auto os = nexus::app::store::make_os_fs();
    check(import_state_of(*os, to, s).ok() && s == ImportState::InProgress, "--to stays marked in progress");
    check(!check_state_dir_openable(to).ok(), "and the engine's gate refuses it");
}

// ---- The snapshot ----

// Reads `rel` whole as `growth`; true when it was there.
bool take(V1Source& v1, const std::string& rel, V1Growth growth = V1Growth::Replaced) {
    bool exists = false;
    const Status st = v1.stream_file(rel, [](std::string_view) { return Status::Ok(); }, exists, kV1WholeFile, growth);
    check(st.ok(), "reads " + rel + ": " + st.message);
    return exists;
}

std::string changed_in(V1Source& v1) {
    std::string changed;
    const Status st = v1.verify(changed);
    check(st.ok(), "verify runs: " + st.message);
    return changed;
}

void verify_each_change() {
    TempDir t;
    const std::string v1dir = t.path + "/v1";
    auto fresh = [&](const std::function<void(V1Source&)>& read, const std::function<void()>& change,
                     const std::string& want, const std::string& what) {
        fs::remove_all(v1dir);
        put(v1dir + "/a.json", "{\"a\":1}\n");
        put(v1dir + "/log", "record 1\nrecord 2\n");
        put(v1dir + "/dir/x", "x\n");
        fs::create_symlink("dir", v1dir + "/link");
        auto v1 = open_v1(v1dir);
        if (!v1) return;
        read(*v1);
        check(changed_in(*v1).empty(), what + ": nothing changed before the change");
        change();
        check(changed_in(*v1) == want, what + ": verify names " + want + " (got \"" + changed_in(*v1) + "\")");
    };
    const auto read_a = [&](V1Source& v1) { take(v1, "a.json"); };
    const auto read_log = [&](V1Source& v1) { take(v1, "log", V1Growth::Appends); };
    fresh(read_a, [&] { replace(v1dir + "/a.json", "{\"a\":1}\n"); }, "a.json", "replaced by rename, same bytes");
    fresh(read_a, [&] { append(v1dir + "/a.json", " "); }, "a.json", "a replaced-whole file grown in place");
    fresh(read_a, [&] {
        struct timespec times[2] = {{0, UTIME_OMIT}, {1234567, 0}};
        check(::utimensat(AT_FDCWD, (v1dir + "/a.json").c_str(), times, 0) == 0, "the test sets a.json's time");
    }, "a.json", "touched");
    fresh(read_a, [&] { fs::remove(v1dir + "/a.json"); }, "a.json", "removed");
    fresh(read_log, [&] { append(v1dir + "/log", "record 3\n"); }, "", "an append to an append-only file");
    fresh([&](V1Source& v1) {
        std::string out;
        bool exists = false;
        check(v1.read_file("log", out, exists, V1Growth::Appends).ok() && exists, "read_file reads log as appended");
    }, [&] { append(v1dir + "/log", "record 3\n"); }, "", "an append to a file read_file read as append-only");
    fresh(read_log, [&] { check(::truncate((v1dir + "/log").c_str(), 4) == 0, "the test cuts log"); }, "log",
          "an append-only file cut");
    fresh(read_log, [&] {
        const int fd = ::open((v1dir + "/log").c_str(), O_WRONLY | O_CLOEXEC);
        check(fd >= 0 && ::pwrite(fd, "R", 1, 0) == 1, "the test rewrites log in place");
        if (fd >= 0) ::close(fd);
    }, "log", "an append-only file rewritten in place");
    fresh([&](V1Source& v1) { check(!take(v1, "new.json"), "new.json is not there yet"); },
          [&] { put(v1dir + "/new.json", "{}\n"); }, "new.json", "a missing file made");
    fresh([&](V1Source& v1) {
        std::vector<V1DirEntry> e;
        bool exists = false;
        check(v1.list_dir("dir", e, exists).ok() && exists && e.size() == 1, "dir lists");
    }, [&] { put(v1dir + "/dir/y", "y\n"); }, "dir", "a directory's new entry");
    fresh([&](V1Source& v1) {
        std::string out;
        bool exists = false;
        check(v1.resolve("link", out, exists).ok() && out == "dir", "link resolves");
    }, [&] {
        fs::create_directories(v1dir + "/dir2");
        fs::create_symlink("dir2", v1dir + "/link.new");
        fs::rename(v1dir + "/link.new", v1dir + "/link");
    }, "link", "a link given a new target");
    fresh(read_a, [&] {
        fs::remove(v1dir + "/a.json");
        fs::create_symlink("dir/x", v1dir + "/a.json");
    }, "a.json", "a file replaced by a link");
}

void sealed_reads() {
    TempDir t;
    const std::string v1dir = t.path + "/v1";
    put(v1dir + "/a.json", "{\"a\":1}\n");
    put(v1dir + "/b.json", "{\"b\":1}\n");
    put(v1dir + "/log", "record 1\n");
    fs::create_directories(v1dir + "/dir");
    auto v1 = open_v1(v1dir);
    if (!v1) return;
    take(*v1, "a.json");
    take(*v1, "log", V1Growth::Appends);
    check(changed_in(*v1).empty(), "nothing changed");
    v1->seal();
    std::string out;
    bool exists = false;
    check(v1->read_file("b.json", out, exists).code == StatusCode::Refused, "a file not read before is refused");
    std::vector<V1DirEntry> e;
    check(v1->list_dir("dir", e, exists).code == StatusCode::Refused, "a listing is refused");
    check(v1->resolve("dir", out, exists).code == StatusCode::Refused, "a link is refused");
    append(v1dir + "/log", "record 2\n");
    check(v1->read_file("log", out, exists).ok() && out == "record 1\n", "a file read before is read no further");
    replace(v1dir + "/a.json", "{\"a\":2}\n");
    check(v1->read_file("a.json", out, exists).ok() && out == "{\"a\":1}\n",
          "a file v1 replaced after the snapshot is read as it was in the snapshot (from the file held open)");
    const int fd = ::open((v1dir + "/log").c_str(), O_WRONLY | O_CLOEXEC);
    check(fd >= 0 && ::pwrite(fd, "R", 1, 0) == 1, "the test rewrites log in place");
    if (fd >= 0) ::close(fd);
    check(v1->read_file("log", out, exists).code == StatusCode::ConcurrentV1Mutation,
          "a file v1 changed in place after the snapshot is a change");
}

void snapshot_rereads() {
    TempDir t;
    {
        // ais.json replaced (an AI added) after the roster read it.
        const std::string v1 = t.path + "/a", to = t.path + "/a2";
        put(v1 + "/nexus-config/accounts.json",
            "{\"version\":3,\"owner\":\"casey\",\"accounts\":[{\"name\":\"acct-north\",\"provider\":\"claude\"}]}\n");
        put(v1 + "/nexus-config/ais.json", "{\"version\":2,\"ais\":[{\"name\":\"alder\",\"accounts\":[\"acct-north\"]}]}\n");
        const std::string two = "{\"version\":2,\"ais\":[{\"name\":\"alder\",\"accounts\":[\"acct-north\"]},"
                                "{\"name\":\"birch\",\"accounts\":[\"acct-north\"]}]}\n";
        Steps steps;
        steps.at_step = "read_kind";
        bool done = false;
        steps.at = [&] {
            if (done || steps.seen.back() != "read_kind roster") return;
            replace(v1 + "/nexus-config/ais.json", two);
            done = true;
        };
        ImportReport rep;
        const Status st = import(v1, to, rep, nullptr, &steps);
        check(st.ok(), "an import while v1 replaces ais.json completes: " + st.message);
        check(steps.count("v1_changed") == 1, "after one more read");
        check(slurp(to + "/nexus-config/ais.json") == two, "and carries the ais.json v1 then held");
        check(kind_of(rep, "roster") != nullptr && kind_of(rep, "roster")->count == 2, "with both AIs");
    }
    {
        // A round added to house/asked after the house was read.
        const std::string v1 = t.path + "/b", to = t.path + "/b2";
        make_house(v1);
        Steps steps;
        steps.at_step = "read_kind";
        bool done = false;
        steps.at = [&] {
            if (done || steps.seen.back() != "read_kind house") return;
            put(v1 + "/house/asked/2026-12-08", kRound);
            done = true;
        };
        ImportReport rep;
        check(import(v1, to, rep, nullptr, &steps).ok(), "an import while v1 starts a round completes");
        check(steps.count("v1_changed") == 1 && slurp(to + "/house/asked/2026-12-08") == kRound,
              "after one more read, with the new round");
    }
    {
        // v1 switches its current build after the build kind followed `current`.
        const std::string v1 = t.path + "/c", to = t.path + "/c2";
        make_builds(v1);
        Steps steps;
        steps.at_step = "read_kind";
        bool done = false;
        steps.at = [&] {
            if (done || steps.seen.back() != "read_kind v1_build") return;
            const std::string pair = "pair-" + kPrev + "-" + kBuild;
            fs::create_directories(v1 + "/builds/" + pair);
            fs::create_symlink("../" + kPrev, v1 + "/builds/" + pair + "/current");
            fs::create_symlink(pair, v1 + "/builds/.active-1");
            fs::rename(v1 + "/builds/.active-1", v1 + "/builds/active");
            done = true;
        };
        ImportReport rep;
        check(import(v1, to, rep, nullptr, &steps).ok(), "an import while v1 switches builds completes");
        check(steps.count("v1_changed") == 1, "after one more read");
        check(std::any_of(rep.v1_reads.begin(), rep.v1_reads.end(),
                          [&](const V1ReadRecord& r) { return r.rel_path == "builds/" + kPrev + "/formats"; }),
              "and names the build v1 switched to");
    }
    {
        // v1 places its first build, and its `current`, after the build kind found none.
        const std::string v1 = t.path + "/e", to = t.path + "/e2";
        fs::create_directories(v1);
        Steps steps;
        steps.at_step = "read_kind";
        bool done = false;
        steps.at = [&] {
            if (done || steps.seen.back() != "read_kind v1_build") return;
            make_builds(v1);
            done = true;
        };
        ImportReport rep;
        check(import(v1, to, rep, nullptr, &steps).ok(), "an import while v1 places its first build completes");
        check(steps.count("v1_changed") == 1, "after one more read: a missing current is part of the snapshot");
        check(kind_of(rep, "v1_build") != nullptr && kind_of(rep, "v1_build")->count == 1, "and names the build");
    }
    {
        // The roster made after the importer found it missing.
        const std::string v1 = t.path + "/d", to = t.path + "/d2";
        fs::create_directories(v1);
        Steps steps;
        steps.at_step = "read_kind";
        bool done = false;
        steps.at = [&] {
            if (done || steps.seen.back() != "read_kind roster") return;
            put(v1 + "/nexus-config/accounts.json",
                "{\"version\":3,\"owner\":\"casey\",\"accounts\":[{\"name\":\"acct-north\",\"provider\":\"claude\"}]}\n");
            put(v1 + "/nexus-config/ais.json",
                "{\"version\":2,\"ais\":[{\"name\":\"alder\",\"accounts\":[\"acct-north\"]}]}\n");
            done = true;
        };
        ImportReport rep;
        check(import(v1, to, rep, nullptr, &steps).ok(), "an import while v1 writes its first roster completes");
        check(kind_of(rep, "roster") != nullptr && kind_of(rep, "roster")->count == 1, "and carries it");
    }
}

// The roster as two versions whose files only agree with each other: each AI names its own version's account.
std::string accounts_v(char v) {
    return std::string("{\"version\":3,\"owner\":\"casey\",\"accounts\":[{\"name\":\"acct-") + v +
           "\",\"provider\":\"claude\"}]}\n";
}
std::string ais_v(char v) {
    return std::string("{\"version\":2,\"ais\":[{\"name\":\"alder\",\"accounts\":[\"acct-") + v + "\"]}]}\n";
}

// A roster read as the roster kind reads it, with v1 acting between its read of accounts.json and of ais.json.
class MixedRead final : public ImportKind {
public:
    explicit MixedRead(std::function<void()> act) : act_(std::move(act)) {}
    std::string_view name() const noexcept override { return "mixed"; }
    Status read(V1Source& v1) override {
        // Read accounts.json, let v1 move to version b, then read ais.json: a mix v1 never held.
        std::string accounts;
        std::string ais;
        bool exists = false;
        if (const Status st = v1.read_file("nexus-config/accounts.json", accounts, exists); !st.ok()) return st;
        act_();
        if (const Status st = v1.read_file("nexus-config/ais.json", ais, exists); !st.ok()) return st;
        V1Registry reg;
        if (const Status st = parse_v1_accounts_json(accounts, reg); !st.ok()) return st;
        if (const Status st = parse_v1_ais_json(ais, reg); !st.ok()) return st;
        if (const Status st = validate_v1_registry(reg, ""); !st.ok()) return Status::Refused(st.message);
        accounts_ = accounts;
        return Status::Ok();
    }
    Status write(V1Source&, ImportSink&) override { return Status::Ok(); }
    KindTally tally() const override { return {1, sha256_hex_str(accounts_)}; }

private:
    std::function<void()> act_;
    std::string accounts_;
};

void snapshot_refusal_rereads() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    put(v1 + "/nexus-config/accounts.json", accounts_v('a'));
    put(v1 + "/nexus-config/ais.json", ais_v('a'));
    int acts = 0;
    std::vector<std::unique_ptr<ImportKind>> kinds;
    kinds.push_back(std::make_unique<MixedRead>([&] {
        if (acts++ > 0) return;  // v1 moves to version b once
        replace(v1 + "/nexus-config/accounts.json", accounts_v('b'));
        replace(v1 + "/nexus-config/ais.json", ais_v('b'));
    }));
    Steps steps;
    ImportReport rep;
    const Status st = import(v1, to, rep, &kinds, &steps);
    check(st.ok(), "a refusal over a mix v1 never held is read again, and then imports: " + st.message);
    check(steps.count("v1_changed") == 1 && steps.count("refuse") == 0, "after one more read, never refused");
    check(kind_of(rep, "mixed") != nullptr && kind_of(rep, "mixed")->sha256 == sha256_hex_str(accounts_v('b')),
          "and carries version b whole");

    // The same refusal with v1 unchanged stands.
    put(v1 + "/nexus-config/ais.json", ais_v('z'));
    std::vector<std::unique_ptr<ImportKind>> again;
    again.push_back(std::make_unique<MixedRead>([] {}));
    ImportReport rep2;
    check(import(v1, t.path + "/v2-bad", rep2, &again).code == StatusCode::Refused,
          "a roster that does not agree with itself, v1 unchanged, is refused");
    check(!fs::exists(t.path + "/v2-bad"), "and --to is never made");
}

void snapshot_gives_up() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    put(v1 + "/nexus-config/accounts.json", accounts_v('a'));
    put(v1 + "/nexus-config/ais.json", ais_v('a'));
    Steps steps;
    steps.at_step = "read_kind";
    steps.at = [&] {
        if (steps.seen.back() == "read_kind roster") replace(v1 + "/nexus-config/ais.json", ais_v('a'));
    };
    ImportReport rep;
    const Status st = import(v1, to, rep, nullptr, &steps, 2);
    check(st.code == StatusCode::ConcurrentV1Mutation, "a v1 that changes under every read is refused: " +
                                                          std::string(status_code_name(st.code)) + " " + st.message);
    check(steps.count("v1_changed") == 1 && steps.count("refuse") == 1 && steps.count("start") == 0,
          "after the reads it was given, with nothing written");
    check(!fs::exists(to), "and --to is never made");
}

// A message arrives in v1's log after the sessions kind read it and before the bus messages kind does. The append is no
// change to what was read, so v1 is not read again; but both kinds must see the same log, or v2's bus would hold a
// message no transcript has.
void log_appended_between_kinds() {
    namespace fx = nexus::app::migration::testing;
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    fx::make_v1_with_sessions(v1);
    const auto whole = fs::file_size(v1 + "/store/log");
    Steps steps;
    steps.at_step = "read_kind";
    bool done = false;
    steps.at = [&] {
        if (done || steps.seen.back() != "read_kind sessions") return;
        fx::v1_appends_message(v1, 3);
        done = true;
    };
    ImportReport rep;
    const Status st = import(v1, to, rep, nullptr, &steps);
    check(st.ok() && done, "an import while a message arrives in v1's log completes: " + st.message);
    check(steps.count("v1_changed") == 0, "with no second read: an append is not a change");
    std::size_t logs = 0;
    for (const auto& r : rep.v1_reads) {
        if (r.rel_path != "store/log") continue;
        ++logs;
        check(r.size == whole, "every read of the log is as long as the first (" + std::to_string(r.size) + ")");
    }
    check(logs == 1, "the log is read once, for every kind that needs it (" + std::to_string(logs) + ")");
    check(kind_of(rep, "bus_messages") != nullptr && kind_of(rep, "bus_messages")->count == 1,
          "the message that came between them is in neither");
    ImportReport next;
    check(import(v1, t.path + "/v2-next", next).ok() && kind_of(next, "bus_messages") != nullptr &&
              kind_of(next, "bus_messages")->count == 2,
          "and the next import carries it");
}

// The window's directory and the home: read in the same snapshot, by the same rules; and v1's lock says whether it runs.
class OthersKind final : public ImportKind {
public:
    explicit OthersKind(std::function<void()> act = {}) : act_(std::move(act)) {}
    std::string_view name() const noexcept override { return "others"; }
    Status read(V1Source& v1) override {
        stopped = v1.stopped();
        has_client = v1.client() != nullptr;
        has_home = v1.home() != nullptr;
        bool exists = false;
        if (has_client) {
            if (const Status st = v1.client()->read_file("tab-order.txt", client, exists); !st.ok()) return st;
        }
        if (has_home) {
            std::string first;
            const Status st = v1.home()->read_file("notes.txt", first, exists,
                                                   stopped ? V1Growth::Still : V1Growth::Replaced);
            if (!st.ok()) return st;
            if (!stopped) still = v1.home()->read_file("other.txt", first, exists, V1Growth::Still).code;
        }
        if (act_) std::exchange(act_, {})();
        return Status::Ok();
    }
    Status write(V1Source& v1, ImportSink&) override {
        bool exists = false;
        return has_home ? v1.home()->read_file("notes.txt", home, exists) : Status::Ok();
    }
    KindTally tally() const override { return {1, sha256_hex_str(client + home)}; }
    bool stopped = false, has_client = false, has_home = false;
    StatusCode still = StatusCode::Ok;
    std::string client, home;

private:
    std::function<void()> act_;
};

void other_directories() {
    TempDir t;
    const std::string v1 = t.path + "/home/v1", client = t.path + "/client", home = t.path + "/home";
    put(v1 + "/store/log", "");
    put(client + "/tab-order.txt", "alder\n");
    put(home + "/notes.txt", "one\n");
    put(home + "/other.txt", "x\n");
    const auto run = [&](const std::string& to, OthersKind*& kind, ImportReport& rep, std::function<void()> act = {},
                         Steps* steps = nullptr, bool given = true) {
        auto owned = std::make_unique<OthersKind>(std::move(act));
        kind = owned.get();
        static std::vector<std::unique_ptr<ImportKind>> kinds;
        kinds.clear();
        kinds.push_back(std::move(owned));
        ImportOptions o;
        o.from = v1;
        o.to = to;
        if (given) {
            o.client_dir = client;
            o.home_dir = home;
        }
        o.kinds = &kinds;
        o.observer = steps;
        return run_import(o, rep);
    };
    OthersKind* k = nullptr;
    ImportReport rep;
    // --to inside the home, as ~/.nexus-v2 is.
    Status st = run(home + "/v2", k, rep);
    check(st.ok() && k->stopped && k->client == "alder\n" && k->home == "one\n",
          "both directories are read, and a v1 whose lock is free is stopped: " + st.message);
    check(read_listed(rep, "client:tab-order.txt") && read_listed(rep, "home:notes.txt"), "the receipt names them");
    st = run(t.path + "/v2-none", k, rep, {}, nullptr, false);
    check(st.ok() && !k->has_client && !k->has_home, "not given, a kind sees none");
    // Changed after it was read, before the check: read again, with what it then holds.
    Steps steps;
    st = run(t.path + "/v2-again", k, rep, [&] { replace(home + "/notes.txt", "two\n"); }, &steps);
    check(st.ok() && steps.count("v1_changed") == 1 && k->home == "two\n", "a change there is a change: " + st.message);
    // Changed after the snapshot: a file read as Still is not held open, so the run fails rather than take the new one.
    Steps after;
    after.at_step = "verified";
    after.at = [&] { replace(home + "/notes.txt", "three\n"); };
    st = run(t.path + "/v2-late", k, rep, {}, &after);
    check(st.code == StatusCode::ConcurrentV1Mutation, "changed after the snapshot, it is a change: " + st.message);
    {
        const int fd = ::open((v1 + "/store").c_str(), O_RDONLY | O_DIRECTORY);
        check(fd >= 0 && ::flock(fd, LOCK_EX | LOCK_NB) == 0, "the runs let v1's lock go; a stand-in v1 takes it");
        st = run(t.path + "/v2-running", k, rep);
        check(st.ok() && !k->stopped && k->still == StatusCode::Refused,
              "a v1 that holds its lock is not stopped, and nothing is read as Still: " + st.message);
        ::close(fd);
    }
    check(run(client + "/v2", k, rep).code == StatusCode::Refused, "--to inside the window's directory is refused");
    check(!fs::exists(client + "/v2"), "and never made");
}

void friends_json() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    const std::string friends =
        "{\"version\":2,\"friends\":[{\"name\":\"alder\",\"accounts\":[\"acct-north\"]}]}\n";
    put(v1 + "/nexus-config/accounts.json",
        "{\"version\":3,\"owner\":\"casey\",\"accounts\":[{\"name\":\"acct-north\",\"provider\":\"claude\"}]}\n");
    put(v1 + "/nexus-config/friends.json", friends);
    ImportReport rep;
    const Status st = import(v1, to, rep);
    check(st.ok(), "a roster still in friends.json imports: " + st.message);
    check(slurp(to + "/nexus-config/ais.json") == friends, "friends.json is written as ais.json, byte for byte");
    check(!fs::exists(to + "/nexus-config/friends.json"), "and not under its old name");
    check(kind_of(rep, "roster") != nullptr && kind_of(rep, "roster")->count == 1, "with its AI counted");

    // With sessions too: the kinds that read the roster again take it from friends.json as well.
    namespace fx = nexus::app::migration::testing;
    const std::string v1s = t.path + "/v1-sessions";
    fx::make_v1_with_sessions(v1s);
    std::string old = slurp(v1s + "/nexus-config/ais.json");
    old.replace(old.find("\"ais\""), 5, "\"friends\"");
    fs::remove(v1s + "/nexus-config/ais.json");
    put(v1s + "/nexus-config/friends.json", old);
    ImportReport with_sessions;
    const Status sts = import(v1s, t.path + "/v2-sessions", with_sessions);
    check(sts.ok(), "a roster in friends.json imports with sessions: " + sts.message);
    check(kind_of(with_sessions, "sessions") != nullptr && kind_of(with_sessions, "sessions")->count == 3,
          "and carries them");

    // Both names at once: v1 refuses to start so (config_repo.cpp moveOldAIsFile), and so does the import.
    put(v1 + "/nexus-config/ais.json", ais_v('a'));
    ImportReport both;
    const Status st2 = import(v1, t.path + "/v2-both", both);
    check(st2.code == StatusCode::Refused, "friends.json beside ais.json is refused: " + st2.message);
    check(!fs::exists(t.path + "/v2-both"), "and --to is never made");
}

// Functional: a thread plays v1, replacing its roster again and again while imports run, as v1 does: accounts.json
// first, then ais.json, each by rename. Three versions a -> b -> c -> a, every one valid with every other (each
// accounts.json lists all three accounts, in its own order; each ais.json links its own), so the roster never refuses.
// What v1 holds at any moment is then (x, x) or (next(x), x): accounts.json already moved on, ais.json not yet. A read
// torn across a change, accounts.json taken before it and ais.json after, would be (x, next(x)), which v1 never held;
// so would a read with ais.json from one change and accounts.json from two later. Each import must carry a pair v1 held,
// or be refused (v1 kept changing) with nothing written. Bounded by counts, not time.
std::string accounts_cycle(int v) {
    static const char* const orders[] = {"abc", "bca", "cab"};
    std::string out = "{\"version\":3,\"owner\":\"casey\",\"accounts\":[";
    for (int i = 0; i < 3; ++i) {
        out += std::string(i == 0 ? "" : ",") + "{\"name\":\"acct-" + orders[v][i] + "\",\"provider\":\"claude\"}";
    }
    return out + "]}\n";
}
std::string ais_cycle(int v) { return ais_v("abc"[v]); }

void running_v1() {
    TempDir t;
    const std::string v1 = t.path + "/v1";
    put(v1 + "/nexus-config/accounts.json", accounts_cycle(0));
    put(v1 + "/nexus-config/ais.json", ais_cycle(0));
    make_house(v1);
    std::atomic<bool> stop{false};
    std::atomic<int> rounds{0};
    std::atomic<bool> ended{false};
    std::thread writer([&] {
        for (int i = 1; i <= 20000 && !stop.load(); ++i) {
            replace(v1 + "/nexus-config/accounts.json", accounts_cycle(i % 3));
            replace(v1 + "/nexus-config/ais.json", ais_cycle(i % 3));
            append(v1 + "/house/turns", "kind=ok\tai=alder\tbuild=x\tat=" + std::to_string(i) + "\n");
            rounds.fetch_add(1);
            // Room between changes, as a real v1 leaves (counted, never timed): some reads then see none.
            for (int y = 0; y < 500 && !stop.load(); ++y) std::this_thread::yield();
        }
        ended.store(true);
    });
    int complete = 0;
    int gave_up = 0;
    std::size_t changes = 0;
    for (int run = 0; run < 40; ++run) {
        const std::string to = t.path + "/v2-" + std::to_string(run);
        ImportReport rep;
        Steps steps;
        if (run == 0) {
            // Whatever the scheduler does, one read meets a change: the first import, its roster read, waits for v1 to
            // begin and end a round (two counted: the first may have begun before). The wait ends with the writer.
            steps.at_step = "read_kind";
            bool waited = false;
            steps.at = [&, waited]() mutable {
                if (waited || steps.seen.back() != "read_kind roster") return;
                waited = true;
                const int from = rounds.load();
                while (rounds.load() < from + 2 && !ended.load()) std::this_thread::yield();
            };
        }
        const Status st = import(v1, to, rep, nullptr, &steps, 50);
        changes += steps.count("v1_changed");
        if (st.ok()) {
            ++complete;
            const std::string accounts = slurp(to + "/nexus-config/accounts.json");
            const std::string ais = slurp(to + "/nexus-config/ais.json");
            bool held = false;
            for (int x = 0; x < 3; ++x) {
                const bool moved_on = accounts == accounts_cycle((x + 1) % 3);
                held = held || (ais == ais_cycle(x) && (accounts == accounts_cycle(x) || moved_on));
            }
            check(held, "run " + std::to_string(run) + " carries a roster v1 held at one moment");
            const std::string turns = slurp(to + "/house/turns");
            check(!turns.empty() && turns.back() == '\n', "run " + std::to_string(run) + " carries whole turns only");
        } else {
            ++gave_up;
            check(st.code == StatusCode::ConcurrentV1Mutation,
                  "run " + std::to_string(run) + " is refused only for a v1 that kept changing: " +
                      status_code_name(st.code) + " " + st.message);
            check(!fs::exists(to), "run " + std::to_string(run) + " wrote nothing");
        }
    }
    stop.store(true);
    writer.join();
    std::printf("running_v1: %d complete, %d gave up, %zu reads again\n", complete, gave_up, changes);
    // A test that every run gave up on, or that never met a change, proves nothing.
    check(complete > 0, "at least one import completed while v1 wrote");
    check(changes > 0, "at least one read of v1 met a change and was read again");
}

// ---- A whole real-shaped v1 ----

void real_shaped_v1() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_builds(v1);
    make_house(v1);
    nexus::app::migration::testing::make_v1_data(v1, nexus::app::migration::testing::fixture_store());
    put(v1 + "/config", "machine studio\ndashboard http://board.example:8080/ Sprint board\n");
    put(v1 + "/drivers", "claude drivers/claude\n");
    put(v1 + "/nova-registry.json", "{\"dsn\": \"postgres://reader@db.example/fleet\"}\n");
    put(v1 + "/server.log", "started\n");
    put(v1 + "/accounts/acct-north/token", "made-up-not-a-secret\n");
    // Where the control socket is: a FIFO stands for it (no sockets in a unit test). Opening it to read would block.
    check(::mkfifo((v1 + "/server.sock").c_str(), 0600) == 0, "the test makes a FIFO where server.sock goes");
    // A switch cut off between its symlink() and its rename() leaves a link to the next pointer.
    fs::create_symlink("builds/active/current", v1 + "/.current-0123abcd");
    const std::string before = tree_hash(v1);
    ImportReport rep;
    const Status st = import(v1, to, rep);
    check(st.ok(), "a real-shaped v1 imports: " + st.message);
    check(tree_hash(v1) == before, "and v1 is byte for byte unchanged");
    for (const char* never : {"server.sock", "server.log", "accounts/acct-north/token"}) {
        check(!read_listed(rep, never), std::string("the importer did not read ") + never);
    }
    ImportState s = ImportState::NotStarted;
    auto os = nexus::app::store::make_os_fs();
    check(import_state_of(*os, to, s).ok() && s == ImportState::Complete, "the import is complete");
    const std::pair<const char*, std::uint64_t> want[] = {{"v1_build", 1}, {"roster", 2},       {"house", 6},
                                                          {"sessions", 3}, {"bus_messages", 1}, {"board", 2},
                                                          {"timers", 2},   {"dashboards", 1},   {"registry", 1}};
    for (const auto& [k, n] : want) {
        const KindTally* got = kind_of(rep, k);
        check(got != nullptr && got->count == n, std::string("the report counts ") + k + ": " +
                                                     (got ? std::to_string(got->count) : std::string("none")));
    }
}

}  // namespace

// The open-file limit (its own test process: it lowers the hard limit, which cannot be raised again). Every v1 file
// read is held open for the snapshot: an import raises its soft limit to the hard one first, and running out of
// descriptors anyway is a refusal that says so, with nothing written.
void fd_limit() {
    TempDir t;
    const std::string v1 = t.path + "/v1";
    put(v1 + "/house/edges", kEdgesHead + kEdgeRec);
    for (int i = 0; i < 100; ++i) {
        char round[24];
        std::snprintf(round, sizeof round, "2026-01-%02d-%d", 1 + i % 28, 2 + i / 28);
        put(v1 + "/house/asked/" + round, kRound);
    }
    struct rlimit lim{};
    check(::getrlimit(RLIMIT_NOFILE, &lim) == 0, "getrlimit");
    // A soft limit below what the import needs, under a hard limit that has room: the import raises it and completes.
    struct rlimit low = lim;
    low.rlim_max = lim.rlim_max == RLIM_INFINITY || lim.rlim_max > 512 ? 512 : lim.rlim_max;
    low.rlim_cur = 40;
    check(::setrlimit(RLIMIT_NOFILE, &low) == 0, "the test lowers the soft limit to 40");
    ImportReport rep;
    Status st = import(v1, t.path + "/v2-raised", rep);
    check(st.ok(), "an import under a low soft limit raises it and completes: " + st.message);
    struct rlimit after{};
    check(::getrlimit(RLIMIT_NOFILE, &after) == 0 && after.rlim_cur == low.rlim_max, "the soft limit is the hard one");
    // A hard limit too low for the files held: refused, saying why, nothing written.
    struct rlimit tight{40, 40};
    check(::setrlimit(RLIMIT_NOFILE, &tight) == 0, "the test lowers the hard limit to 40");
    st = import(v1, t.path + "/v2-tight", rep);
    check(st.code == StatusCode::Refused && st.message.find("file descriptors") != std::string::npos,
          "out of descriptors is a refusal that says why: " + std::string(status_code_name(st.code)) + " " + st.message);
    check(!fs::exists(t.path + "/v2-tight"), "and --to is never made");
}

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--fd-limit") == 0) {
        fd_limit();
        if (failures != 0) {
            std::fprintf(stderr, "app_migration_importer_fd_limit: %d check(s) failed\n", failures);
            return 1;
        }
        std::printf("app_migration_importer_fd_limit: all checks passed\n");
        return 0;
    }
    if (argc > 1 && std::strcmp(argv[1], "--functional") == 0) {
        running_v1();
        if (failures != 0) {
            std::fprintf(stderr, "app_migration_importer_running_v1: %d check(s) failed\n", failures);
            return 1;
        }
        std::printf("app_migration_importer_running_v1: all checks passed\n");
        return 0;
    }
    stream_bounded();
    stream_takes_length_at_open();
    resolve_current();
    resolve_refuses();
    build_kind();
    house_end_to_end();
    house_left();
    house_large();
    house_appended_during_run();
    house_rewritten_during_run();
    changed_after_snapshot();
    real_shaped_v1();
    verify_each_change();
    sealed_reads();
    snapshot_rereads();
    snapshot_refusal_rereads();
    snapshot_gives_up();
    log_appended_between_kinds();
    other_directories();
    friends_json();
    if (failures != 0) {
        std::fprintf(stderr, "app_migration_importer_real_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_migration_importer_real_test: all checks passed\n");
    return 0;
}
