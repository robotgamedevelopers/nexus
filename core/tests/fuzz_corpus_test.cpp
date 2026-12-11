// Deterministic seed corpus replay harness: replays minimized LibFuzzer edge-covering corpora for all 5 Core
// fuzz targets in < 1s per OS without requiring -fsanitize=fuzzer or external libraries (runs in per-PR CI).
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "check.h"
#include "fuzz_boot_and_supervisor.h"
#include "fuzz_core_record.h"
#include "fuzz_crypto_ocb.h"
#include "fuzz_interface_frame.h"
#include "fuzz_link_packet.h"
#include "fuzz_rescue_vt.h"

namespace fs = std::filesystem;

namespace {

std::uint32_t read_le32(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

std::vector<std::vector<std::uint8_t>> load_corpus_bundle(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    CHECK(f.good());
    std::vector<std::uint8_t> raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    CHECK(raw.size() >= 12);
    CHECK(std::memcmp(raw.data(), "NXFCORP1", 8) == 0);
    const std::uint32_t count = read_le32(raw.data() + 8);
    CHECK(count > 0);
    std::size_t off = 12;
    std::vector<std::vector<std::uint8_t>> items;
    items.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        CHECK(off + 4 <= raw.size());
        const std::uint32_t len = read_le32(raw.data() + off);
        off += 4;
        CHECK(off + len <= raw.size());
        items.emplace_back(raw.data() + off, raw.data() + off + len);
        off += len;
    }
    CHECK(off == raw.size());
    return items;
}

template <typename Fn>
std::size_t replay_target(const char* name, const std::string& bundle_path, Fn fn) {
    const auto items = load_corpus_bundle(bundle_path);
    for (const auto& item : items) {
        const std::uint8_t* ptr = item.empty() ? nullptr : item.data();
        fn(ptr, item.size());
    }
    std::printf("-- replayed %s: %zu minimized inputs\n", name, items.size());
    return items.size();
}

}  // namespace

int main() {
    const std::string dir = NEXUS_FUZZ_CORPUS_DIR;
    std::size_t total = 0;

    total += replay_target("link_packet", dir + "/link_packet.corpus", [](const std::uint8_t* p, std::size_t n) {
        nexus::core::fuzz::fuzz_link_packet_one(p, n);
    });
    total += replay_target("interface_frame", dir + "/interface_frame.corpus", [](const std::uint8_t* p, std::size_t n) {
        nexus::core::fuzz::fuzz_interface_frame_one(p, n);
    });
    total += replay_target("core_record", dir + "/core_record.corpus", [](const std::uint8_t* p, std::size_t n) {
        nexus::core::fuzz::fuzz_core_record_one(p, n);
    });

    const std::string bs_work = "work_fuzz_bs";
    std::error_code ec;
    fs::remove_all(bs_work, ec);
    total += replay_target("boot_and_supervisor", dir + "/boot_and_supervisor.corpus",
                           [&](const std::uint8_t* p, std::size_t n) {
                               nexus::core::fuzz::fuzz_boot_and_supervisor_one(p, n, bs_work);
                           });
    fs::remove_all(bs_work, ec);

    total += replay_target("crypto_ocb", dir + "/crypto_ocb.corpus", [](const std::uint8_t* p, std::size_t n) {
        nexus::core::fuzz::fuzz_crypto_ocb_core_one(p, n);
    });

    // Explicit large boundary cases (8192-byte AAD + 16384-byte PT, 128 & 256 bit, in-place + bundled).
    const std::uint8_t max_case_256[] = {0x3E, 14, 16, 0, 18, 0, 0x35, 0x57, 7, 1, 2, 3};
    const std::uint8_t max_case_128[] = {0x3F, 0, 16, 0, 18, 0, 0x71, 0x23, 3, 9, 8, 7};
    nexus::core::fuzz::fuzz_crypto_ocb_core_one(max_case_256, sizeof(max_case_256));
    nexus::core::fuzz::fuzz_crypto_ocb_core_one(max_case_128, sizeof(max_case_128));
    total += 2;

    total += replay_target("rescue_vt", dir + "/rescue_vt.corpus", [](const std::uint8_t* p, std::size_t n) {
        nexus::core::fuzz::fuzz_rescue_vt_one(p, n);
    });

    std::printf("fuzz_corpus_test: %zu inputs replayed clean\n", total);
    return total > 0 ? 0 : 1;
}
