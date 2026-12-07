#include "fuzz_bus_codec_scanner.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

int main(int argc, char** argv) {
    if (argc < 2) return 1;
    const std::string dir = argv[1];
    std::filesystem::create_directories(dir);

    auto write_seed = [&](const char* name, std::uint8_t mode, const std::string& body) {
        std::ofstream f(dir + "/" + name, std::ios::binary);
        f.put(static_cast<char>(mode));
        f.write(body.data(), static_cast<std::streamsize>(body.size()));
    };

    const auto& enc = nexus::app::bus::fuzz::sample_encoded_bus_state();
    write_seed("seed_nxbus_valid", 0, enc);
    write_seed("seed_nxbus_mut", 1, "2026-12-06T12:00:00Z");
    write_seed("seed_scanner_bearer", 2, "Authorization: Bearer AbCdEfGhIjKlMnOpQr123 api_key=supersecretvalue123");
    write_seed("seed_scanner_pem", 2, "-----BEGIN OPENSSH PRIVATE KEY-----\nabcdef\n-----END OPENSSH PRIVATE KEY-----");

    std::printf("app_bus fuzz seeds generated in %s\n", dir.c_str());
    return 0;
}
