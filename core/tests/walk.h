// Shared TLA+ model walk harness (t-v2-one-walk-harness): seeded RNGs, CLI argument parser,
// TLA+ value formatters, and MODULE <name> trace writer.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <set>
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

// Deterministic 32-bit LCG for walks seeded on it (preserved for byte-identical TLA+ traces).
inline std::uint32_t next_rng(std::uint32_t& state) noexcept {
    state = state * 1664525u + 1013904223u;
    return state;
}

struct Args {
    std::uint32_t seed = 1;
    int steps = 0;
    std::string out;
    std::string faulty;
    std::string root;
};

inline bool parse(int argc, char** argv, Args& args, bool require_root = false,
                  std::vector<std::string>* extra_flags = nullptr) {
    args = Args{};
    std::vector<std::string> pos;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--root") {
            if (i + 1 >= argc) {
                return false;
            }
            args.root = argv[++i];
        } else if (a.rfind("--faulty-", 0) == 0) {
            args.faulty = a.substr(9);
        } else if (a.rfind("--", 0) == 0) {
            if (extra_flags == nullptr) {
                return false;
            }
            extra_flags->push_back(a);
        } else {
            pos.push_back(a);
        }
    }
    if (pos.size() < 3 || (require_root && args.root.empty())) {
        const char* prog = (argc > 0 && argv != nullptr && argv[0] != nullptr) ? argv[0] : "walk";
        std::fprintf(stderr, "usage: %s %sSEED STEPS OUT.tla [--faulty-KIND]\n", prog,
                     require_root ? "--root <repo> " : "");
        return false;
    }
    args.seed = static_cast<std::uint32_t>(std::strtoul(pos[0].c_str(), nullptr, 10));
    args.steps = std::atoi(pos[1].c_str());
    args.out = pos[2];
    return args.steps > 0;
}

inline std::string boolean(bool b) { return b ? "TRUE" : "FALSE"; }

inline std::string tla_set(const std::set<std::string>& items) {
    std::string out = "{";
    bool first = true;
    for (const auto& s : items) {
        if (!first) {
            out += ", ";
        }
        first = false;
        out += "\"" + s + "\"";
    }
    out += "}";
    return out;
}

// Writes MODULE <name> with Trace == << records >> and the definitions given; prints the record count (less the
// start) for tlc.cmake.
inline bool write(const std::string& path, const std::string& module, const std::vector<std::string>& records,
                  const std::string& definitions = {}, const std::string& extends = "Sequences, Integers") {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (f == nullptr) {
        std::fprintf(stderr, "cannot write %s\n", path.c_str());
        return false;
    }
    if (extends.empty()) {
        std::fprintf(f, "---- MODULE %s ----\n", module.c_str());
    } else {
        std::fprintf(f, "---- MODULE %s ----\nEXTENDS %s\n", module.c_str(), extends.c_str());
    }
    std::fprintf(f, "%s\nTrace == <<\n", definitions.c_str());
    for (std::size_t i = 0; i < records.size(); ++i) {
        std::fprintf(f, "  %s%s\n", records[i].c_str(), i + 1 < records.size() ? "," : "");
    }
    std::fprintf(f, ">>\n====\n");
    const bool ok = std::fclose(f) == 0;
    std::printf("records %zu\n", records.empty() ? std::size_t{0} : records.size() - 1);
    return ok;
}

}  // namespace walk
