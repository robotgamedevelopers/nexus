// The model walks' shared parts: a seeded generator that gives the same numbers on every standard library (the
// distributions are not specified, so none is used), and the trace module writer.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <cstring>
#include <random>
#include <string>
#include <vector>

namespace walk {

class Random {
public:
    explicit Random(std::uint32_t seed) : engine_(seed) {}
    unsigned below(unsigned n) { return static_cast<unsigned>(engine_() % n); }

private:
    std::mt19937 engine_;
};

struct Args {
    std::uint32_t seed = 1;
    int steps = 0;
    std::string out;
    std::string faulty;
};

inline bool parse(int argc, char** argv, Args& args) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: %s SEED STEPS OUT.tla [--faulty-KIND]\n", argv[0]);
        return false;
    }
    args.seed = static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10));
    args.steps = std::atoi(argv[2]);
    args.out = argv[3];
    if (argc > 4 && std::strncmp(argv[4], "--faulty-", 9) == 0) args.faulty = argv[4] + 9;
    return args.steps > 0;
}

inline std::string boolean(bool b) { return b ? "TRUE" : "FALSE"; }

// Writes MODULE <name> with Trace == << records >> and the definitions given; prints the record count (less the
// start) for tlc.cmake.
inline bool write(const std::string& path, const std::string& module, const std::vector<std::string>& records,
                  const std::string& definitions) {
    std::ofstream f(path, std::ios::binary);
    if (!f) {
        std::fprintf(stderr, "cannot write %s\n", path.c_str());
        return false;
    }
    f << "---- MODULE " << module << " ----\nEXTENDS Sequences, Integers\n" << definitions << "\nTrace == <<\n";
    for (std::size_t i = 0; i < records.size(); ++i) {
        f << "  " << records[i] << (i + 1 < records.size() ? "," : "") << "\n";
    }
    f << ">>\n====\n";
    f.close();
    bool ok = static_cast<bool>(f);
    std::printf("records %zu\n", records.empty() ? 0 : records.size() - 1);
    return ok;
}

}  // namespace walk
