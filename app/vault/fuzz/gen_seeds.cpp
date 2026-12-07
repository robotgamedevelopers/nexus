#include "fuzz_vault_envelope.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 2) return 1;
    const std::string dir = argv[1];
    std::filesystem::create_directories(dir);

    auto write_seed = [&](const char* name, std::uint8_t mode, const std::vector<std::uint8_t>& body) {
        std::ofstream f(dir + "/" + name, std::ios::binary);
        f.put(static_cast<char>(mode));
        if (!body.empty()) {
            f.write(reinterpret_cast<const char*>(body.data()), static_cast<std::streamsize>(body.size()));
        }
    };

    const auto& blob = nexus::app::vault::fuzz::sample_sealed_blob();
    write_seed("seed_blob_raw", 0, blob);
    write_seed("seed_blob_mut", 1, {0, 1, 2, 10, 0x55});

    const std::string rec = nexus::app::vault::fuzz::cached_fuzz_identity().pub.bech32;
    write_seed("seed_recip", 2, std::vector<std::uint8_t>(rec.begin(), rec.end()));

    const std::string priv = nexus::app::vault::encode_private_identity(nexus::app::vault::fuzz::cached_fuzz_identity());
    write_seed("seed_priv", 2, std::vector<std::uint8_t>(priv.begin(), priv.end()));

    const std::string text = "Bearer sk-ant-api03-abcdefghijklm -----BEGIN PRIVATE KEY-----\nabc\n-----END PRIVATE KEY-----";
    write_seed("seed_redact", 3, std::vector<std::uint8_t>(text.begin(), text.end()));

    std::printf("vault fuzz seeds generated in %s\n", dir.c_str());
    return 0;
}
