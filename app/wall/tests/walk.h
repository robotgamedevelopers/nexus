// The model walks' shared parts: a seeded generator that gives the same numbers on every standard library (the
// distributions are not specified, so none is used), and the trace module writer.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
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
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (f == nullptr) {
        std::fprintf(stderr, "cannot write %s\n", path.c_str());
        return false;
    }
    std::fprintf(f, "---- MODULE %s ----\nEXTENDS Sequences, Integers\n%s\nTrace == <<\n", module.c_str(), definitions.c_str());
    for (std::size_t i = 0; i < records.size(); ++i) {
        std::fprintf(f, "  %s%s\n", records[i].c_str(), i + 1 < records.size() ? "," : "");
    }
    std::fprintf(f, ">>\n====\n");
    bool ok = std::fclose(f) == 0;
    std::printf("records %zu\n", records.empty() ? 0 : records.size() - 1);
    return ok;
}

}  // namespace walk
