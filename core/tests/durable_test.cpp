// Unit tests of durable_replace and read_file (core/platform): every outcome, every crash point and every refusal, in
// the test's own working directory.
#include <filesystem>
#if !defined(_WIN32)
#include <sys/stat.h>
#endif
#include <fstream>

#include "check.h"
#include "platform/internal.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#include <vector>
#endif
#endif

#if defined(__linux__)
static bool g_record_fsync = false;
static std::vector<int> g_fsync_is_dir;
extern "C" int fsync(int fd) {
    if (g_record_fsync) {
        struct stat st{};
        g_fsync_is_dir.push_back((::fstat(fd, &st) == 0 && S_ISDIR(st.st_mode)) ? 1 : 0);
    }
    return static_cast<int>(::syscall(SYS_fsync, fd));
}
#endif

using namespace nexus::core::platform;
namespace fs = std::filesystem;

namespace {

void phase(const char* name) {
    std::printf("-- %s\n", name);
    std::fflush(stdout);
}

std::string read(const std::string& path) {
    std::string out;
    Status s = read_file(path, 1 << 24, out);
    return s.ok() ? out : "<" + s.what + ">";
}

Status replace(const std::string& path, const std::string& bytes) { return durable_replace(path, bytes.data(), bytes.size()); }

void writes_and_replaces() {
    CHECK_OK(replace("work/target", "one"));
    CHECK(read("work/target") == "one");
    CHECK_OK(replace("work/target", "two, longer"));
    CHECK(read("work/target") == "two, longer");
    CHECK_OK(replace("work/target", "3"));
    CHECK(read("work/target") == "3");
    CHECK(!fs::exists(internal::temp_path("work/target")));
    CHECK_OK(replace("work/empty", ""));
    CHECK(read("work/empty").empty());
    std::string big(3 * 1024 * 1024 + 7, '\0');
    for (std::size_t i = 0; i < big.size(); ++i) big[i] = static_cast<char>(i * 131 + 7);
    CHECK_OK(replace("work/big", big));
    CHECK(read("work/big") == big);
    // A path with no directory part is in the working directory.
    CHECK_OK(replace("here", "here"));
    CHECK(read("here") == "here");
    fs::remove("here");
#if !defined(_WIN32)
    struct stat st;
    CHECK(::stat("work/target", &st) == 0 && (st.st_mode & 0777) == 0600);
#endif
}

// Stopped after each step as a process that died there: the target is the old bytes until the rename and the new
// ones from it, and the leftover temporary (before the rename) is overwritten by the next replace, even when it was
// longer than what comes next.
void every_crash_point() {
    for (int step = internal::open_temp; step <= internal::sync_dir; ++step) {
        CHECK_OK(replace("work/crash", "old bytes, the longer ones"));
        const std::string fresh = "new " + std::to_string(step);
        Status s = internal::durable_replace_until("work/crash", fresh.data(), fresh.size(), step);
        CHECK(!s.ok() && s.what.find("stopped after step " + std::to_string(step)) != std::string::npos);
        CHECK(read("work/crash") == (step >= internal::rename_temp ? fresh : std::string("old bytes, the longer ones")));
        CHECK(fs::exists(internal::temp_path("work/crash")) == (step < internal::rename_temp));
        CHECK_OK(replace("work/crash", "after"));
        CHECK(read("work/crash") == "after");
        CHECK(!fs::exists(internal::temp_path("work/crash")));
    }
    // A leftover temporary longer than the next write: truncated, not mixed.
    std::ofstream(internal::temp_path("work/leftover"), std::ios::binary) << "a long leftover from a writer that died";
    CHECK_OK(replace("work/leftover", "ab"));
    CHECK(read("work/leftover") == "ab");
}

void refusals() {
    CHECK_REFUSED(replace("", "x"), Code::invalid);
    CHECK_REFUSED(replace(std::string("work/a\0b", 8), "x"), Code::invalid);
    CHECK_REFUSED(replace("work/", "x"), Code::invalid);
    CHECK_REFUSED(replace("work/no/such/directory/file", "x"), Code::not_found);
    fs::create_directories("work/a-directory");
    CHECK_REFUSED(replace("work/a-directory", "x"), Code::invalid);
    CHECK(fs::is_directory("work/a-directory"));

    std::string out = "untouched";
    CHECK_REFUSED(read_file("", 10, out), Code::invalid);
    CHECK_REFUSED(read_file(std::string("work/a\0b", 8), 10, out), Code::invalid);
    CHECK_REFUSED(read_file("work/missing", 10, out), Code::not_found);
    CHECK_REFUSED(read_file("work/a-directory", 10, out), Code::invalid);
    CHECK_OK(replace("work/ten", "0123456789"));
    CHECK_REFUSED(read_file("work/ten", 9, out), Code::too_long);
    CHECK(out == "untouched");
    CHECK_OK(read_file("work/ten", 10, out));
    CHECK(out == "0123456789");

    // The OS's own refusal.
#if defined(_WIN32)
    // A target another process holds open without sharing delete cannot be renamed over.
    CHECK_OK(replace("work/held", "held"));
    HANDLE h = CreateFileW(L"work\\held", GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE);
    Status held = replace("work/held", "new");
    CHECK(!held.ok() && (held.code == Code::os || held.code == Code::busy));
    CloseHandle(h);
    CHECK(read("work/held") == "held");
    CHECK(!fs::exists("work/held.tmp"));
#else
    // A directory the process may not write in. Root may write anywhere, so this test must not run as root.
    CHECK(::geteuid() != 0);
    fs::create_directories("work/read-only");
    fs::permissions("work/read-only", fs::perms::owner_read | fs::perms::owner_exec);
    CHECK_REFUSED(replace("work/read-only/file", "x"), Code::os);
    fs::permissions("work/read-only", fs::perms::owner_all);
#endif
}

// An executable file (layer 2 places core builds so), and a directory whose entry is flushed into its parent.
void executables_and_directories() {
    CHECK_OK(durable_replace("work/program", "#!/bin/sh\n", 10, true));
    CHECK(read("work/program") == "#!/bin/sh\n");
#if !defined(_WIN32)
    struct stat st;
    CHECK(::stat("work/program", &st) == 0 && (st.st_mode & 0777) == 0700);
    // A leftover temporary made with another mode: the replace gives the mode asked for, either way.
    std::ofstream(internal::temp_path("work/program"), std::ios::binary) << "leftover";
    ::chmod(internal::temp_path("work/program").c_str(), 0644);
    CHECK_OK(durable_replace("work/program", "x", 1, true));
    CHECK(::stat("work/program", &st) == 0 && (st.st_mode & 0777) == 0700);
    CHECK_OK(durable_replace("work/program", "y", 1));
    CHECK(::stat("work/program", &st) == 0 && (st.st_mode & 0777) == 0600);
#endif

    CHECK_OK(durable_make_directory("work/made"));
    CHECK(fs::is_directory("work/made"));
    CHECK_OK(durable_make_directory("work/made"));  // found: flushed again, not refused
    CHECK_OK(durable_make_directory("work/made/inner/"));
    CHECK(fs::is_directory("work/made/inner"));
    CHECK_OK(replace("work/made/inner/file", "reached"));
    CHECK(read("work/made/inner/file") == "reached");
#if !defined(_WIN32)
    CHECK(::stat("work/made", &st) == 0 && (st.st_mode & 0777) == 0700);
#endif
    CHECK_REFUSED(durable_make_directory(""), Code::invalid);
    CHECK_REFUSED(durable_make_directory(std::string("work/a\0b", 8)), Code::invalid);
    CHECK_REFUSED(durable_make_directory("work/no/such/parent"), Code::not_found);
    CHECK_OK(replace("work/a-file", "x"));
    CHECK_REFUSED(durable_make_directory("work/a-file"), Code::exists);

    // The process's own standard handles, for a child; none past 2.
    CHECK(standard_handle(3) == invalid_handle && standard_handle(-1) == invalid_handle);
    CHECK(standard_handle(2) != invalid_handle);
#if defined(_WIN32)
    const std::string drive_root = fs::current_path().root_name().string() + "\\";
    if (!drive_root.empty() && drive_root != "\\") CHECK_OK(durable_make_directory(drive_root));
    HANDLE saved_out = GetStdHandle(STD_OUTPUT_HANDLE);
    SetStdHandle(STD_OUTPUT_HANDLE, nullptr);
    const bool null_invalid = standard_handle(1) == invalid_handle;
    SetStdHandle(STD_OUTPUT_HANDLE, saved_out);
    CHECK(null_invalid);
    Handle pair_a, pair_b;
    CHECK_OK(local_pair(pair_a, pair_b));
    SetStdHandle(STD_OUTPUT_HANDLE, reinterpret_cast<HANDLE>(pair_a.get()));
    const bool overlapped_invalid = standard_handle(1) == invalid_handle;
    SetStdHandle(STD_OUTPUT_HANDLE, saved_out);
    CHECK(overlapped_invalid);
#endif
}

void fsync_ordering() {
#if defined(__linux__)
    CHECK_OK(durable_make_directory("work/fsync_dir"));
    g_fsync_is_dir.clear();
    g_record_fsync = true;
    Status s = durable_replace("work/fsync_dir/target", "payload", 7);
    g_record_fsync = false;
    CHECK_OK(s);
    CHECK(g_fsync_is_dir == (std::vector<int>{0, 1}));
#endif
}


void preallocate_basics() {
    const std::string p = "work/prealloc.bin";
    CHECK_OK(preallocate_file(p, 4096));
    std::uint64_t sz = 0;
    CHECK_OK(file_size(p, sz));
    CHECK(sz == 4096);
    CHECK_OK(durable_replace(p, "ABCD", 4));
    CHECK_OK(preallocate_file(p, 8192));
    CHECK_OK(file_size(p, sz));
    CHECK(sz == 8192);
    std::string raw;
    CHECK_OK(read_file(p, 16384, raw));
    CHECK(raw.size() == 8192 && raw.substr(0, 4) == "ABCD" && raw[4] == '\0' && raw[8191] == '\0');
    CHECK_OK(durable_make_directory("work/prealloc_dir"));
    CHECK_REFUSED(preallocate_file("work/prealloc_dir", 4096), Code::invalid);
    // M5: a failed grow on an existing file must truncate back to its original size; on a new file it must remove it.
    const std::string pf = "work/prealloc_fail.bin";
    CHECK_OK(durable_replace(pf, "ABCD", 4));
    Status fs_err = internal::preallocate_file_until(pf, 65536, 1);
    CHECK(!fs_err.ok() && is_no_space(fs_err));
    CHECK_OK(file_size(pf, sz));
    CHECK(sz == 4);
    CHECK(read(pf) == "ABCD");
    const std::string pn = "work/prealloc_new_fail.bin";
    Status fn_err = internal::preallocate_file_until(pn, 65536, 1);
    CHECK(!fn_err.ok() && is_no_space(fn_err));
    CHECK(!fs::exists(pn));
}

void remove_tree_nofollow() {
    // core.md M8: remove_tree uses fd-anchored openat(O_NOFOLLOW | O_DIRECTORY) + unlinkat and never follows symlinks.
    CHECK_OK(durable_make_directory("work/rt_tree"));
    CHECK_OK(durable_make_directory("work/rt_tree/sub"));
    CHECK_OK(durable_replace("work/rt_tree/sub/a.txt", "hi", 2));
    CHECK_OK(durable_make_directory("work/rt_outside"));
    CHECK_OK(durable_replace("work/rt_outside/keep.txt", "safe", 4));
#if !defined(_WIN32)
    fs::create_directory_symlink(fs::absolute("work/rt_outside"), "work/rt_tree/sub/escape");
    fs::create_directory_symlink(fs::absolute("work/rt_outside"), "work/rt_root_link");
    // Removing a symlink root (with or without trailing slash) removes only the symlink, preserving target.
    CHECK_OK(remove_tree("work/rt_root_link"));
    CHECK(fs::symlink_status("work/rt_root_link").type() == fs::file_type::not_found);
    fs::create_directory_symlink(fs::absolute("work/rt_outside"), "work/rt_root_link_slash");
    CHECK_OK(remove_tree("work/rt_root_link_slash/"));
    CHECK(fs::symlink_status("work/rt_root_link_slash").type() == fs::file_type::not_found);
    // Dangling symlinks (at root and nested) are unlinked cleanly without error.
    fs::create_symlink("work/rt_missing_target", "work/rt_dangling_root");
    CHECK_OK(remove_tree("work/rt_dangling_root"));
    CHECK(fs::symlink_status("work/rt_dangling_root").type() == fs::file_type::not_found);
    fs::create_symlink("work/rt_missing_target", "work/rt_tree/sub/dangling");
    // FIFO is unlinked without blocking on open.
    CHECK(::mkfifo("work/rt_fifo", 0600) == 0);
    CHECK_OK(remove_tree("work/rt_fifo"));
    CHECK(fs::symlink_status("work/rt_fifo").type() == fs::file_type::not_found);
    CHECK(fs::exists("work/rt_outside/keep.txt"));
    CHECK(read("work/rt_outside/keep.txt") == "safe");
#endif
    // Multiple-slash root and dot-component paths are refused fail-closed.
    CHECK(remove_tree("/").code == Code::invalid);
    CHECK(remove_tree("///").code == Code::invalid);
    CHECK(remove_tree(".").code == Code::invalid);
    CHECK(remove_tree("work/.").code == Code::invalid);
    CHECK(remove_tree("work/..").code == Code::invalid);
    // Removing a tree containing a nested symlink removes the tree and symlink, preserving target directory contents.
    CHECK_OK(remove_tree("work/rt_tree"));
    CHECK(!fs::exists("work/rt_tree"));
    CHECK(fs::exists("work/rt_outside/keep.txt"));
    CHECK(read("work/rt_outside/keep.txt") == "safe");
    // Removing a non-existent path is a clean no-op.
    CHECK_OK(remove_tree("work/rt_does_not_exist"));
}

}  // namespace

int main() {    fs::remove_all("work");
    fs::create_directories("work");
    phase("writes_and_replaces");
    writes_and_replaces();
    phase("every_crash_point");
    every_crash_point();
    phase("refusals");
    refusals();
    phase("executables_and_directories");
    executables_and_directories();
    phase("fsync_ordering");
    fsync_ordering();
    phase("preallocate_basics");
    preallocate_basics();
    phase("remove_tree_nofollow");
    remove_tree_nofollow();
    fs::remove_all("work");
    return check::finish("core_durable_test");
}
