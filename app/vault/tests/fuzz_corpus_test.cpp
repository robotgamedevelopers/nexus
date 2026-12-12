#include "fuzz_vault_envelope.h"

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

// Explicit checks, not assert(): the test is built with NDEBUG (Release/RelWithDebInfo), where assert() vanished
// and a missing, empty or truncated corpus was read out of bounds or "replayed 0 inputs clean".
bool load_corpus(const std::string& path, std::vector<std::vector<std::uint8_t>>& items) {
    std::ifstream f(path, std::ios::binary);
    if (!f.good()) return false;
    std::vector<std::uint8_t> raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (raw.size() < 12 || std::memcmp(raw.data(), "NXFCORP1", 8) != 0) return false;
    const std::uint32_t count = read_le32(raw.data() + 8);
    if (count == 0) return false;
    std::size_t off = 12;
    for (std::uint32_t i = 0; i < count; ++i) {
        if (raw.size() - off < 4) return false;
        const std::uint32_t len = read_le32(raw.data() + off);
        off += 4;
        if (raw.size() - off < len) return false;
        items.emplace_back(raw.data() + off, raw.data() + off + len);
        off += len;
    }
    return off == raw.size();
}

} // namespace

int main(int argc, char** argv) {
    const std::string path =
        argc > 1 ? std::string(argv[1]) : std::string(NEXUS_VAULT_FUZZ_CORPUS_DIR) + "/vault_envelope.corpus";
    std::vector<std::vector<std::uint8_t>> items;
    if (!load_corpus(path, items)) {
        std::fprintf(stderr, "vault_fuzz_corpus_test: missing, empty or malformed corpus bundle %s\n", path.c_str());
        return 1;
    }
    for (const auto& item : items) {
        const std::uint8_t* ptr = item.empty() ? nullptr : item.data();
        nexus::app::vault::fuzz::fuzz_vault_envelope_one(ptr, item.size());
    }
    std::printf("vault_fuzz_corpus_test: replayed %zu minimized inputs clean\n", items.size());
    return 0;
}
