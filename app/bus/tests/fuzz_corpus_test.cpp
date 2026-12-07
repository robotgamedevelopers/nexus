#include "fuzz_bus_codec_scanner.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace {

std::uint32_t read_le32(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

std::vector<std::vector<std::uint8_t>> load_corpus(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    assert(f.good() && "missing corpus bundle");
    std::vector<std::uint8_t> raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    assert(raw.size() >= 12);
    assert(std::memcmp(raw.data(), "NXFCORP1", 8) == 0);
    const std::uint32_t count = read_le32(raw.data() + 8);
    assert(count > 0);
    std::size_t off = 12;
    std::vector<std::vector<std::uint8_t>> items;
    items.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        assert(off + 4 <= raw.size());
        const std::uint32_t len = read_le32(raw.data() + off);
        off += 4;
        assert(off + len <= raw.size());
        items.emplace_back(raw.data() + off, raw.data() + off + len);
        off += len;
    }
    assert(off == raw.size());
    return items;
}

} // namespace

int main() {
    const std::string path = std::string(NEXUS_BUS_FUZZ_CORPUS_DIR) + "/bus_codec_scanner.corpus";
    const auto items = load_corpus(path);
    for (const auto& item : items) {
        const std::uint8_t* ptr = item.empty() ? nullptr : item.data();
        nexus::app::bus::fuzz::fuzz_bus_codec_scanner_one(ptr, item.size());
    }
    std::printf("app_bus_fuzz_corpus_test: replayed %zu minimized inputs clean\n", items.size());
    return 0;
}
