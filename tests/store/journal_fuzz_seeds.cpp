// Writes the seed corpus of the journal's fuzz target (journal_fuzz_check.h seeds(), made from a real store's records)
// into the directory it is given, one file per shape of store directory.
//
//   usage: journal_fuzz_seeds <directory>

#include "journal_fuzz_check.h"

#include <cstdio>
#include <fstream>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: journal_fuzz_seeds <directory>\n");
        return 1;
    }
    const std::string dir = argv[1];
    const auto seeds = nexus::store::fuzz::seeds();
    for (const auto& [name, input] : seeds) {
        std::ofstream f(dir + "/" + name, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(input.data()), std::streamsize(input.size()));
        if (!f) {
            std::fprintf(stderr, "journal_fuzz_seeds: could not write %s/%s\n", dir.c_str(), name.c_str());
            return 1;
        }
    }
    std::printf("journal_fuzz_seeds: %zu seeds in %s\n", seeds.size(), dir.c_str());
    return 0;
}
