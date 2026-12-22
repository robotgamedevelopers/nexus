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
//   house_refuses               a house file without its header, a house that is a file, a link in the house
//   house_large                 a house file of many pieces carries every record, the unfinished last line left out
//   house_appended_during_run   v1 appends to a house file between the importer's read and its write: the import
//                               carries what it read and counts it the same
//   house_rewritten_during_run  v1 changes a house file in place between read and write: the run fails, --to stays
//                               marked in progress, and the engine's gate refuses it
//   real_shaped_v1              a whole v1.0.80-shaped tree, with a FIFO where server.sock is and a dangling `.current-`
//                               link a switch left: it imports complete, reads none of them, and v1 is unchanged
//
// No real time, no network, no sockets: everything lives in a directory made under the test's own working directory.
#include "../importer.h"
#include "../v1_parsers.h"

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

#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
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

Status import(const std::string& from, const std::string& to, ImportReport& rep,
              std::vector<std::unique_ptr<ImportKind>>* kinds = nullptr) {
    ImportOptions o;
    o.from = from;
    o.to = to;
    o.kinds = kinds;
    return run_import(o, rep);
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

void house_refuses() {
    TempDir t;
    {
        const std::string v1 = t.path + "/a";
        put(v1 + "/house/edges", "nexus-house-turns 1\nkind=ok\n");
        ImportReport rep;
        const Status st = import(v1, t.path + "/a2", rep);
        check(st.code == StatusCode::Refused, "edges without its header refuses, as v1 does: " + st.message);
        check(!fs::exists(t.path + "/a2"), "and --to is never made");
    }
    {
        const std::string v1 = t.path + "/b";
        put(v1 + "/house/asked/2026-12-02", "something else\nkind=round\n");
        ImportReport rep;
        check(import(v1, t.path + "/b2", rep).code == StatusCode::Refused, "a round without its header refuses");
    }
    {
        const std::string v1 = t.path + "/c";
        put(v1 + "/house", "a file, not v1's house\n");
        ImportReport rep;
        check(import(v1, t.path + "/c2", rep).code == StatusCode::Refused, "a house that is a file refuses");
    }
    {
        const std::string v1 = t.path + "/d";
        put(t.path + "/elsewhere-edges", kEdgesHead + kEdgeRec);
        fs::create_directories(v1 + "/house");
        fs::create_symlink(t.path + "/elsewhere-edges", v1 + "/house/edges");
        ImportReport rep;
        check(import(v1, t.path + "/d2", rep).code == StatusCode::Refused, "a house file that is a link refuses");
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
    std::vector<std::unique_ptr<ImportKind>> kinds;
    kinds.push_back(make_house_kind());
    kinds.push_back(std::make_unique<V1Writer>([&] {
        // Same length, other bytes: only the checksum can tell.
        std::string other = kEdgesHead + kEdgeRec;
        other[kEdgesHead.size()] = 'K';
        const int fd = ::open((v1 + "/house/edges").c_str(), O_WRONLY | O_CLOEXEC);
        check(fd >= 0 && ::pwrite(fd, other.data(), other.size(), 0) == static_cast<ssize_t>(other.size()),
              "the test rewrites edges in place");
        if (fd >= 0) ::close(fd);
    }));
    ImportReport rep;
    const Status st = import(v1, to, rep, &kinds);
    check(st.code == StatusCode::ConcurrentV1Mutation, "a house file rewritten during the run fails the run: " +
                                                          std::string(status_code_name(st.code)) + " " + st.message);
    ImportState s = ImportState::NotStarted;
    auto os = nexus::app::store::make_os_fs();
    check(import_state_of(*os, to, s).ok() && s == ImportState::InProgress, "--to stays marked in progress");
    check(!check_state_dir_openable(to).ok(), "and the engine's gate refuses it");
}

// ---- A whole real-shaped v1 ----

void real_shaped_v1() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_builds(v1);
    make_house(v1);
    put(v1 + "/nexus-config/accounts.json",
        "{\"version\":3,\"owner\":\"casey\",\"accounts\":[{\"name\":\"acct-north\",\"provider\":\"claude\"}]}\n");
    put(v1 + "/nexus-config/ais.json", "{\"version\":2,\"ais\":[{\"name\":\"alder\",\"accounts\":[\"acct-north\"]}]}\n");
    put(v1 + "/config", "machine studio\n");
    put(v1 + "/drivers", "claude drivers/claude\n");
    put(v1 + "/store/snapshot", std::string(70000, 's'));
    put(v1 + "/store/log", std::string(9000, 'l'));
    put(v1 + "/notes/notes", "nexus-notes 2\n");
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
    for (const char* never : {"server.sock", "store/snapshot", "store/log", "notes/notes", "server.log",
                              "accounts/acct-north/token", "config", "drivers"}) {
        check(!read_listed(rep, never), std::string("the importer did not read ") + never);
    }
    ImportState s = ImportState::NotStarted;
    auto os = nexus::app::store::make_os_fs();
    check(import_state_of(*os, to, s).ok() && s == ImportState::Complete, "the import is complete");
    for (const char* k : {"v1_build", "roster", "house"}) {
        check(kind_of(rep, k) != nullptr, std::string("the report names ") + k);
    }
}

}  // namespace

int main() {
    stream_bounded();
    stream_takes_length_at_open();
    resolve_current();
    resolve_refuses();
    build_kind();
    house_end_to_end();
    house_refuses();
    house_large();
    house_appended_during_run();
    house_rewritten_during_run();
    real_shaped_v1();
    if (failures != 0) {
        std::fprintf(stderr, "app_migration_importer_real_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_migration_importer_real_test: all checks passed\n");
    return 0;
}
