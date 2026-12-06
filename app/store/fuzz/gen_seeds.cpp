#include "fuzz_store_journal.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

int main(int argc, char** argv) {
    if (argc < 2) return 1;
    const std::string dir = argv[1];
    std::filesystem::create_directories(dir);

    auto write_seed = [&](const char* name, const nexus::app::store::Bytes& b) {
        std::ofstream f(dir + "/" + name, std::ios::binary);
        f.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
    };

    nexus::app::store::Bytes snap, log;
    nexus::app::store::fuzz::make_sample_store_bytes(true, snap, log);

    nexus::app::store::Bytes s0 = {0, 1, static_cast<std::uint8_t>((snap.size() + 4) & 0xFFu),
                                   static_cast<std::uint8_t>(((snap.size() + 4) >> 8) & 0xFFu)};
    s0.insert(s0.end(), snap.begin(), snap.end());
    s0.insert(s0.end(), log.begin(), log.end());
    write_seed("seed_raw_valid", s0);

    nexus::app::store::Bytes s1 = {1, 5, 0, 0, 0, 8, 1, 0};
    write_seed("seed_mutate_crc", s1);

    nexus::app::store::Bytes s2 = {2, 1, 0, 0, 10, 0, 1, 8, 0x41, 2, 1, 0, 0, 3, 2, 0, 0};
    write_seed("seed_crash_plan", s2);

    std::printf("app_store fuzz seeds generated in %s\n", dir.c_str());
    return 0;
}
