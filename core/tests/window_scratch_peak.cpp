// Core's peak memory with many ring slots taking a child's external shm surfaces (Linux; core/window/linux.cpp):
//   functional  with no arguments: 6 slots (two application streams of kSurfaceRingCapacity each, every slot an
//               external surface can reach) each upload a 2048 x 2048 frame twice. Each slot keeps its own copy of
//               the frame (the ring), and the scratch the frame is read through is one for the whole host, so the
//               peak grows by about slots + 1 frames, where a scratch per slot grew it by 2 x slots. The check: at
//               most slots + 2 frames (a sanitizer's shadow memory is not the code's, so a sanitized build prints the
//               numbers and checks the uploads only).
//   bench       `core_window_scratch_peak SLOTS SIDE` prints the numbers for SLOTS slots of SIDE x SIDE frames.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

#include "check.h"
#include "window/internal.h"
#include "window/window.h"

#if defined(__linux__) && !defined(__ANDROID__)
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace iface = nexus::core::interface;
namespace platform = nexus::core::platform;
namespace win = nexus::core::window;

namespace {

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
constexpr bool kSanitizedBuild = true;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
constexpr bool kSanitizedBuild = true;
#else
constexpr bool kSanitizedBuild = false;
#endif
#else
constexpr bool kSanitizedBuild = false;
#endif

#if defined(__linux__) && !defined(__ANDROID__) && defined(SYS_memfd_create)
// VmHWM, the process's peak resident set, in bytes; 0 when it cannot be read.
std::uint64_t peak_rss_bytes() {
    std::FILE* f = std::fopen("/proc/self/status", "r");
    if (f == nullptr) return 0;
    char line[256];
    std::uint64_t kib = 0;
    while (std::fgets(line, sizeof line, f) != nullptr) {
        if (std::strncmp(line, "VmHWM:", 6) == 0) { kib = std::strtoull(line + 6, nullptr, 10); break; }
    }
    std::fclose(f);
    return kib * 1024u;
}

bool measure(std::size_t slots, std::uint32_t side, bool check_bound) {
    const std::size_t frame = static_cast<std::size_t>(side) * side * 4u;
    const int fd = static_cast<int>(::syscall(SYS_memfd_create, "nexus-scratch-peak", 1u));
    CHECK(fd >= 0);
    if (fd < 0) return false;
    {
        std::vector<std::uint8_t> row(static_cast<std::size_t>(side) * 4u);
        for (std::size_t i = 0; i < row.size(); ++i) row[i] = static_cast<std::uint8_t>(i * 7u + 1u);
        bool wrote = ::ftruncate(fd, static_cast<off_t>(frame)) == 0;
        for (std::uint32_t y = 0; wrote && y < side; ++y)
            wrote = ::pwrite(fd, row.data(), row.size(), static_cast<off_t>(y) * static_cast<off_t>(row.size())) ==
                    static_cast<ssize_t>(row.size());
        CHECK(wrote);
    }
    std::unique_ptr<win::BackendHost> host = win::make_backend_host();
    win::WindowOptions opts;
    opts.headless = true;
    win::WindowGeometry geom = opts.initial;
    CHECK_OK(host->open(opts, geom));
    std::vector<std::unique_ptr<win::SurfaceBacking>> backings(slots);
    const std::uint64_t before = peak_rss_bytes();
    bool all_ok = true;
    for (std::size_t pass = 0; pass < 2; ++pass) {
        for (std::size_t i = 0; i < slots; ++i) {
            const win::SurfaceDesc desc{static_cast<std::uint64_t>(pass * slots + i + 1), side, side, 1.0f,
                                        iface::SurfaceKind::shm, side * 4u, win::PixelFormat::rgba8};
            const platform::Status st = host->upload_surface(backings[i], desc, nullptr, platform::Handle(::dup(fd)));
            if (!st.ok()) {
                std::fprintf(stderr, "upload %zu: %s\n", i, st.what.c_str());
                all_ok = false;
            }
        }
    }
    CHECK(all_ok);
    const std::uint64_t after = peak_rss_bytes();
    CHECK(before > 0 && after >= before);
    const double mib = 1024.0 * 1024.0;
    const std::uint64_t grew = after - before;
    std::printf("scratch peak: slots %zu frame %ux%u (%.1f MiB): peak RSS %.1f -> %.1f MiB, grew %.1f MiB = %.2f frames\n",
                slots, side, side, static_cast<double>(frame) / mib, static_cast<double>(before) / mib,
                static_cast<double>(after) / mib, static_cast<double>(grew) / mib,
                static_cast<double>(grew) / static_cast<double>(frame));
    if (check_bound && !kSanitizedBuild) CHECK(grew <= (slots + 2u) * frame);
    host->close();
    ::close(fd);
    return all_ok;
}
#endif

}  // namespace

int main(int argc, char** argv) {
#if defined(__linux__) && !defined(__ANDROID__) && defined(SYS_memfd_create)
    if (argc == 3) {
        const std::size_t slots = std::strtoull(argv[1], nullptr, 10);
        const std::uint32_t side = static_cast<std::uint32_t>(std::strtoul(argv[2], nullptr, 10));
        if (slots == 0 || side == 0 || side > win::kMaxSurfaceDimension) return 2;
        (void)measure(slots, side, false);
    } else {
        (void)measure(2u * win::kSurfaceRingCapacity, 2048u, true);
    }
#else
    (void)argc; (void)argv;
#endif
    return check::finish("window_scratch_peak");
}
