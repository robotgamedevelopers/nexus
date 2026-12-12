// Run against each platform's real stderr descriptor in the test's own directory.
#pragma once

#include "client_log.h"

#include <fstream>

inline bool clientLogCases(const std::string& path) {
    using namespace nexus;
    namespace fs = std::filesystem;
    const std::string previous = path + ".1";
    const auto read = [](const std::string& name) {
        std::ifstream in(name);
        char prefix[512];
        in.read(prefix, sizeof prefix);
        return std::string(prefix, static_cast<std::size_t>(in.gcount()));
    };
    std::ofstream(previous) << "older generation\n";
    const std::string original = read(path);
    ClientLog log;
    log.path = path;
    if (!log.check(true).empty() || read(previous) != "older generation\n") return false;
    fs::resize_file(path, kClientLogBytes);
    if (!log.check(false).empty() || fs::file_size(path) != kClientLogBytes ||
        read(previous) != "older generation\n") return false;
    if (!log.check(true).empty() || fs::file_size(previous) != kClientLogBytes ||
        !read(previous).starts_with(original) || !read(path).empty()) return false;

    MachineList list;
    list.calm = "no fleet machine list";
    logMachineList(list);
    list.calm.clear();
    list.machines.resize(2);
    logMachineList(list);
    list.error = "machine list unavailable";
    logMachineList(list);
    const std::string lines = "nexus: no fleet machine list\nnexus: 2 machines from nova-config\n"
                              "nexus: machine list unavailable\n";
    if (read(path) != lines) return false;
    fs::resize_file(path, kClientLogBytes + 1);
    if (!log.check(true).empty() || !read(previous).starts_with(lines) || fs::exists(previous + ".1")) return false;
    std::fprintf(stderr, "still logging\n");
    if (read(path) != "still logging\n") return false;

    // A failed /restart child has rotated the file. The reclaiming parent's descriptor still points to .1.
    fs::rename(path, previous);
    std::ofstream(path) << "child\n";
    if (!log.check(true).empty()) return false;
    std::fprintf(stderr, "parent\n");
    if (read(path) != "child\nparent\n" || read(previous) != "still logging\n") return false;

    // An outside move left no file at the expected name. Reopen it without rotating the moved file.
    const auto moved = path + ".moved";
    fs::rename(path, moved);
    if (!log.check(true).empty()) return false;
    std::fprintf(stderr, "after move\n");
    if (read(path) != "after move\n" || read(moved) != "child\nparent\n") return false;
    fs::remove(moved);

    // A failed rename leaves stderr and the current log intact and reports the failure only once.
    fs::remove(previous);
    fs::create_directory(previous);
    fs::resize_file(path, kClientLogBytes);
    const auto problem = log.check(true);
    const auto repeated = log.check(true);
    fs::remove(previous);
    if (problem.empty() || !repeated.empty()) return false;
    std::fprintf(stderr, "kept\n");
    if (fs::file_size(path) <= kClientLogBytes) return false;

    // Rename succeeded, but the new file could not be opened. Put the old name back and retry next time.
    const auto refuse = [](const std::string&) { return false; };
    if (log.check(true, refuse).empty() || fs::exists(previous) || !read(path).starts_with("after move\n")) return false;
    if (!log.check(true).empty() || !read(path).empty() || !read(previous).starts_with("after move\n")) return false;
    return true;
}
