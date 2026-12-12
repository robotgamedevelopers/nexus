// Run against each platform's real stderr descriptor in the test's own directory.
#pragma once

#include "client_log.h"

#include <fstream>
#include <iterator>

inline bool clientLogCases(const std::string& path) {
    using namespace nexus;
    namespace fs = std::filesystem;
    const std::string previous = path + ".1";
    const auto read = [](const std::string& name) {
        std::ifstream in(name);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    };
    std::ofstream(previous) << "older generation\n";
    const std::string original = read(path);
    std::string why;
    if (!rotateClientLog(path, &why) || read(previous) != "older generation\n") return false;
    fs::resize_file(path, kClientLogBytes);
    if (!rotateClientLog(path, &why) || fs::file_size(previous) != kClientLogBytes ||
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
    if (!rotateClientLog(path, &why) || !read(previous).starts_with(lines) || fs::exists(previous + ".1")) return false;
    std::fprintf(stderr, "still logging\n");
    return read(path) == "still logging\n";
}
