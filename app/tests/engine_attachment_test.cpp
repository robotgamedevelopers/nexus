// Placing an attachment the window sent (app/engine/attachment_receive.h) on real files and folders, in this test's
// own working directory, which stands in for the session's working directory; never the real home. The rules are
// v1.0.80's tools/nexus-receive, and these cases are its own (tests/server/receive_test.py: what is synced before the
// path comes back) and the ones its code refuses. A crafted upload reaches this code with any name it likes, so each
// refusal here is one a window can no longer turn into a write outside incoming/.
#include "app/engine/attachment_receive.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using nexus::app::engine::AttachmentPlacement;
using nexus::app::engine::AttachmentTarget;
using nexus::app::engine::attachment_name_ok;
using nexus::app::engine::kMaxAttachmentBytes;
using nexus::app::engine::place_attachment;

namespace {

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

std::vector<std::uint8_t> bytes_of(const std::string& s) { return std::vector<std::uint8_t>(s.begin(), s.end()); }

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::pair<std::uint64_t, std::uint64_t> node(const fs::path& p) {
    struct stat st{};
    if (::lstat(p.c_str(), &st) != 0) return {0, 0};
    return {static_cast<std::uint64_t>(st.st_dev), static_cast<std::uint64_t>(st.st_ino)};
}

std::size_t entries(const fs::path& dir) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return 0;
    return static_cast<std::size_t>(std::distance(fs::directory_iterator(dir), fs::directory_iterator()));
}

mode_t mode_of(const fs::path& p) {
    struct stat st{};
    if (::lstat(p.c_str(), &st) != 0) return 0;
    return st.st_mode & 07777;
}

struct Recorder {
    std::set<std::pair<std::uint64_t, std::uint64_t>> synced;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> order;
};

AttachmentTarget target_for(const fs::path& working, Recorder* rec = nullptr) {
    AttachmentTarget t;
    t.working_dir = working.string();
    if (rec != nullptr) {
        t.on_sync = [rec](std::uint64_t dev, std::uint64_t ino) {
            rec->synced.insert({dev, ino});
            rec->order.push_back({dev, ino});
        };
    }
    return t;
}

// receive_test.py's two attempts: incoming/ made, then incoming/ there. The file holds what was sent, and the file,
// its folder, incoming/ and (when it was made) the working directory were each synced before the path came back.
void test_durable_path(const fs::path& root) {
    const fs::path working = root / "durable" / "ai";
    fs::create_directories(working);
    for (const bool made : {true, false}) {
        Recorder rec;
        const auto placed = place_attachment(target_for(working, &rec), "shot.png", bytes_of("attachment bytes"));
        CHECK(placed.ok);
        if (!placed.ok) continue;
        CHECK(placed.path.rfind("incoming/", 0) == 0);
        CHECK(placed.path.size() == std::string("incoming/").size() + 24 + std::string("/shot.png").size());
        CHECK(placed.path.substr(placed.path.size() - 9) == "/shot.png");
        const fs::path file = working / placed.path;
        CHECK(read_file(file) == "attachment bytes");
        CHECK(rec.synced.count(node(file)) == 1);
        CHECK(rec.synced.count(node(file.parent_path())) == 1);
        CHECK(rec.synced.count(node(working / "incoming")) == 1);
        CHECK(rec.synced.count(node(working)) == (made ? 1u : 0u));
        // The folder and incoming/ are the person's and the AI's alone; the file too.
        CHECK(mode_of(file.parent_path()) == 0700);
        CHECK(mode_of(file) == 0600);
        if (made) CHECK(mode_of(working / "incoming") == 0700);
        // No temporary file is left beside it.
        CHECK(entries(file.parent_path()) == 1);
    }
    // Each attachment in a folder of its own: the same name twice is two files.
    const auto a = place_attachment(target_for(working), "same.txt", bytes_of("one"));
    const auto b = place_attachment(target_for(working), "same.txt", bytes_of("two"));
    CHECK(a.ok && b.ok && a.path != b.path);
    CHECK(read_file(working / a.path) == "one");
    CHECK(read_file(working / b.path) == "two");
}

// v1's name check: not empty, not . or .., at most 255 bytes, no control character, no / \ or DEL. Nothing is made.
void test_names(const fs::path& root) {
    const fs::path working = root / "names";
    fs::create_directories(working);
    const std::vector<std::string> bad = {
        "", ".", "..", "a/b", "../escape", "/abs", "a\\b", std::string("nul\0x", 5), "tab\tname", "line\nfeed",
        std::string("del\x7f", 4), std::string(256, 'n')};
    for (const auto& name : bad) {
        CHECK(!attachment_name_ok(name));
        const auto placed = place_attachment(target_for(working), name, bytes_of("x"));
        CHECK(!placed.ok && placed.refusal == "bad-name");
    }
    CHECK(!fs::exists(working / "incoming"));
    CHECK(attachment_name_ok(std::string(255, 'n')));
    CHECK(attachment_name_ok("pasted.txt"));
    CHECK(attachment_name_ok(".hidden"));
    CHECK(attachment_name_ok("caf\xc3\xa9 photo.png"));
    CHECK(place_attachment(target_for(working), std::string(255, 'n'), bytes_of("x")).ok);
}

// The size: an empty file is an attachment (v1: 0 <= size); one past 32 MiB is refused before anything is made.
void test_sizes(const fs::path& root) {
    const fs::path working = root / "sizes";
    fs::create_directories(working);
    const auto empty = place_attachment(target_for(working), "empty.txt", {});
    CHECK(empty.ok);
    if (empty.ok) CHECK(fs::file_size(working / empty.path) == 0);
    std::vector<std::uint8_t> at_bound(kMaxAttachmentBytes, 'a');
    const auto full = place_attachment(target_for(working), "full.bin", at_bound);
    CHECK(full.ok);
    if (full.ok) CHECK(fs::file_size(working / full.path) == kMaxAttachmentBytes);
    at_bound.push_back('a');
    const auto entries_before = entries(working / "incoming");
    const auto over = place_attachment(target_for(working), "over.bin", at_bound);
    CHECK(!over.ok && over.refusal == "too-large");
    CHECK(entries(working / "incoming") == entries_before);
}

// The working directory: absolute and without `..`, and walked with no symlink followed: one at the last step or on
// the way is refused, and nothing is written where it points. incoming/ itself a symlink is refused too.
void test_working_directory(const fs::path& root) {
    const fs::path base = root / "walk";
    const fs::path elsewhere = base / "elsewhere";
    fs::create_directories(elsewhere);
    fs::create_directories(base / "real" / "ai");

    auto refused = [&](const std::string& working, const char* code) {
        AttachmentTarget t;
        t.working_dir = working;
        const auto placed = place_attachment(t, "f.txt", bytes_of("x"));
        CHECK(!placed.ok && placed.refusal == code);
    };
    refused("", "workspace-not-absolute");
    refused("relative/ai", "workspace-not-absolute");
    refused((base / "real" / ".." / "real" / "ai").string(), "workspace-not-absolute");
    refused((base / "missing").string(), "no-workspace");

    // The last step a symlink to elsewhere.
    fs::create_directory_symlink(elsewhere, base / "link-last");
    refused((base / "link-last").string(), "no-workspace");
    // A folder on the way a symlink.
    fs::create_directory_symlink(base / "real", base / "link-way");
    refused((base / "link-way" / "ai").string(), "no-workspace");
    // A file where a folder should be.
    { std::ofstream(base / "plain-file") << "x"; }
    refused((base / "plain-file").string(), "no-workspace");
    CHECK(entries(elsewhere) == 0);

    // incoming/ a symlink out: refused, nothing written there.
    const fs::path ai = base / "real" / "ai";
    fs::create_directory_symlink(elsewhere, ai / "incoming");
    const auto placed = place_attachment(target_for(ai), "f.txt", bytes_of("x"));
    CHECK(!placed.ok && placed.refusal == "unwritable");
    CHECK(entries(elsewhere) == 0);
    fs::remove(ai / "incoming");

    // `.` parts and doubled slashes fold away, as Python's Path folds them.
    AttachmentTarget dotted;
    dotted.working_dir = base.string() + "//real/./ai/";
    const auto folded = place_attachment(dotted, "f.txt", bytes_of("x"));
    CHECK(folded.ok);
    if (folded.ok) CHECK(read_file(ai / folded.path) == "x");
}

// The AI swapping a folder on the way for a symlink after the walk: the file still lands in the folder the walk
// opened (held by descriptor), never where the symlink points. The fault is guarded to have fired.
void test_swap_after_walk(const fs::path& root) {
    const fs::path base = root / "swap";
    const fs::path elsewhere = base / "elsewhere";
    fs::create_directories(elsewhere);
    fs::create_directories(base / "volume" / "ai");
    AttachmentTarget t;
    t.working_dir = (base / "volume" / "ai").string();
    bool fired = false;
    t.before_write = [&] {
        fs::rename(base / "volume", base / "moved");
        fs::create_directory_symlink(elsewhere, base / "volume");
        fs::create_directory(elsewhere / "ai");
        fired = true;
    };
    const auto placed = place_attachment(t, "f.txt", bytes_of("held"));
    CHECK(fired);
    CHECK(placed.ok);
    if (placed.ok) CHECK(read_file(base / "moved" / "ai" / placed.path) == "held");
    CHECK(entries(elsewhere / "ai") == 0);
}

// A failure after the folder is made takes the folder and the temporary file away: a folder name already there
// (the random source repeating) is refused and leaves incoming/ as it was; a working directory the server cannot
// write is refused with the system's words.
void test_cleanup(const fs::path& root) {
    const fs::path working = root / "cleanup";
    fs::create_directories(working);
    AttachmentTarget t = target_for(working);
    t.folder_name = [] { return std::string("0123456789abcdef01234567"); };
    const auto first = place_attachment(t, "a.txt", bytes_of("a"));
    CHECK(first.ok);
    const auto again = place_attachment(t, "b.txt", bytes_of("b"));
    CHECK(!again.ok && again.refusal == "unwritable" && !again.detail.empty());
    CHECK(entries(working / "incoming") == 1);
    CHECK(entries(working / "incoming" / "0123456789abcdef01234567") == 1);

    // A folder name that is not 24 hex digits is never used.
    AttachmentTarget bad = target_for(working);
    bad.folder_name = [] { return std::string("../../escape"); };
    const auto escaped = place_attachment(bad, "c.txt", bytes_of("c"));
    CHECK(!escaped.ok && escaped.refusal == "unwritable");
    CHECK(!fs::exists(root / "escape"));

    if (::geteuid() != 0) {
        const fs::path locked = root / "locked";
        fs::create_directories(locked);
        fs::permissions(locked, fs::perms::owner_read | fs::perms::owner_exec);
        const auto denied = place_attachment(target_for(locked), "d.txt", bytes_of("d"));
        CHECK(!denied.ok && denied.refusal == "unwritable" && !denied.detail.empty());
        fs::permissions(locked, fs::perms::owner_all);
        CHECK(entries(locked) == 0);
    }
}

}  // namespace

int main() {
    const fs::path root = fs::current_path() / "attachments";
    std::error_code ec;
    fs::permissions(root / "locked", fs::perms::owner_all, ec);
    fs::remove_all(root, ec);
    fs::create_directories(root);
    test_durable_path(root);
    test_names(root);
    test_sizes(root);
    test_working_directory(root);
    test_swap_after_walk(root);
    test_cleanup(root);
    if (failures != 0) {
        std::fprintf(stderr, "app_engine_attachment_test: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("app_engine_attachment_test: ok\n");
    return 0;
}
