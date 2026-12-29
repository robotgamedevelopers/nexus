// The made-up v1 of importer_v1_fixture.h is what v1.0.80 itself writes: each file our tests make of it is held to the bytes
// v1's own code wrote for the same state (v1_recorded/, made by record_store.cpp there), and v2's readers read those.
#include "../v1_parsers.h"
#include "importer_v1_fixture.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace nexus::app::migration;
using namespace nexus::app::migration::testing;

namespace {

int failures = 0;

void check(bool cond, const std::string& what) {
    if (!cond) {
        std::fprintf(stderr, "CHECK failed: %s\n", what.c_str());
        ++failures;
    }
}

std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::string text(const std::vector<std::uint8_t>& b) { return std::string(b.begin(), b.end()); }

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::string by_v1 = argv[1], ours = (std::filesystem::current_path() / "recorded-v1").string();
    std::filesystem::remove_all(ours);
    make_v1_whole(ours);

    // After the head (magic, format, seq, length, CRC: the number of steps v1 took is its own).
    const std::string snapshot = slurp(by_v1 + "/store.snapshot"), log = slurp(by_v1 + "/store.log");
    check(snapshot.size() > 24 && snapshot.substr(24) == text(encode_v1_snapshot_payload(fixture_store_whole())),
          "the store's snapshot is what v1 writes of that state");
    check(slurp(ours + "/store/snapshot").substr(24) == snapshot.substr(24), "and what the tests' v1 has");
    check(log.size() > 16 && slurp(ours + "/store/log").size() == log.size() &&
              slurp(ours + "/store/log").substr(16) == log.substr(16),
          "so is the record of its log");
    check(slurp(ours + "/notes/notes") == slurp(by_v1 + "/notes") && !slurp(by_v1 + "/notes").empty(), "the notes");
    check(slurp(ours + "/credits") == slurp(by_v1 + "/credits") && !slurp(by_v1 + "/credits").empty(), "the credits book");
    std::filesystem::remove_all(ours);
    if (failures != 0) {
        std::fprintf(stderr, "app_migration_importer_recorded_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_migration_importer_recorded_test: all checks passed\n");
    return 0;
}
