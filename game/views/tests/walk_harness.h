// Game Layer S3/S9 (t-v2-one-walk-harness): Shared TLA+ walk argument parser, deterministic LCG RNG,
// TLA+ value formatters, and MODULE <Name> trace writer for game/views walks.
#pragma once

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <set>
#include <string>
#include <vector>

namespace nexus::views::walk {

struct WalkArgs {
    std::string repo_root;
    uint32_t seed = 1;
    size_t steps = 20;
    std::string out_path;
    std::string faulty;
};

inline bool parse_walk_args(int argc, char** argv, const char* prog_name, WalkArgs& out) {
    out = WalkArgs{};
    std::vector<std::string> pos;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--root" && i + 1 < argc) {
            out.repo_root = argv[++i];
        } else if (a.rfind("--faulty-", 0) == 0) {
            out.faulty = a.substr(9);
        } else {
            pos.push_back(a);
        }
    }
    if (pos.size() < 3 || out.repo_root.empty()) {
        std::cerr << "usage: " << prog_name << " --root <repo> <seed> <steps> <out.tla> [--faulty-...]\n";
        return false;
    }
    out.seed = static_cast<uint32_t>(std::stoul(pos[0]));
    out.steps = static_cast<size_t>(std::stoul(pos[1]));
    out.out_path = pos[2];
    return true;
}

inline uint32_t next_rng(uint32_t& state) noexcept {
    state = state * 1664525u + 1013904223u;
    return state;
}

inline std::string tla_bool(bool b) { return b ? "TRUE" : "FALSE"; }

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

inline bool write_tla_trace(const std::string& module_name,
                            const std::vector<std::string>& recs,
                            const std::string& out_path) {
    std::ofstream out(out_path, std::ios::out | std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        std::cerr << "unable to write " << out_path << "\n";
        return false;
    }
    out << "---- MODULE " << module_name << " ----\n"
        << "EXTENDS Sequences, Integers\n"
        << "Trace == <<\n";
    for (size_t i = 0; i < recs.size(); ++i) {
        out << "  " << recs[i] << (i + 1 < recs.size() ? "," : "") << "\n";
    }
    out << ">>\n====\n";
    out.flush();
    return out.good();
}

}  // namespace nexus::views::walk
