// Only synthetic bytes in a directory of this test's own. No transport or device.
#include "link/device_file.h"

#include <filesystem>
#include <fstream>
#include <iterator>

namespace {

int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #cond); ++failures; } } while (0)

std::string contents(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

int calls = 0;
ssize_t fragmented(int fd, const void* bytes, std::size_t n) {
    if (++calls == 1) {
        errno = EINTR;
        return -1;
    }
    return ::write(fd, bytes, n > 2 ? 2 : n);
}

int failSync(int) {
    errno = EIO;
    return -1;
}

int failDirectorySync(int fd) {
    struct stat st{};
    if (::fstat(fd, &st) != 0) return -1;
    return S_ISDIR(st.st_mode) ? failSync(fd) : nexus::link::syncDeviceFile(fd);
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    using nexus::link::writeFile;
    namespace fs = std::filesystem;
    std::string dir = std::string(argv[1]) + "/file-XXXXXX";
    if (!::mkdtemp(dir.data())) return 2;
    const auto path = dir + "/sample";
    const auto stale = path + ".new." + std::to_string(::getpid()) + ".0";
    std::ofstream(stale) << "older";
    std::string why;
    const auto mask = ::umask(0777);
    const bool saved = writeFile(path, "first", 0600, &why);
    ::umask(mask);
    CHECK(saved);
    struct stat st{};
    CHECK(::stat(path.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
    CHECK(contents(path) == "first");
    CHECK(contents(stale) == "older");

    const std::string data("one\0two", 7);
    CHECK(writeFile(path, data, 0600, &why, fragmented));
    CHECK(calls == 5);
    CHECK(contents(path) == data);
    CHECK(!writeFile(path, "partial", 0600, &why, [](int, const void*, std::size_t) -> ssize_t { return 0; }));
    CHECK(why.find("write") != std::string::npos && contents(path) == data);
    CHECK(!writeFile(path, "unsynced", 0600, &why, ::write, failSync));
    CHECK(why.find("sync") != std::string::npos && contents(path) == data);
    CHECK(!writeFile(path, "published", 0600, &why, ::write, failDirectorySync));
    CHECK(why.find("sync directory") != std::string::npos && contents(path) == "published");
    CHECK(writeFile(path, "public", 0644, &why));
    CHECK(::stat(path.c_str(), &st) == 0 && (st.st_mode & 0777) == 0644);
    CHECK(fs::remove(stale));
    CHECK(fs::remove(path));
    CHECK(fs::remove(dir)); // no abandoned temporary
    return failures == 0 ? 0 : 1;
}
