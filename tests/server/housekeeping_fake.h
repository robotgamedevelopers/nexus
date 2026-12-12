// An in-memory housekeeping::Fs for the unit tests and the walk (tests/server/housekeeping_test.cpp,
// housekeeping_walk.cpp): each directory is its path and the facts the real Fs would find, set by the test. No files,
// no processes, no time.
#pragma once

#include <map>
#include <string>
#include <vector>

#include "server/housekeeping.h"

namespace nexus::housekeeping {

class FakeFs : public Fs {
public:
    // A directory with these facts (exists and resolved are filled in), and every directory above it up to a root.
    Facts& add(const std::string& path, Facts f = {}) {
        f.exists = true;
        if (f.resolved.empty()) f.resolved = path;
        for (auto p = parent(path); p.size() > 1; p = parent(p)) {
            if (nodes.count(p)) continue;
            Facts d;
            d.exists = true;
            d.resolved = p;
            nodes[p] = d;
        }
        return nodes[path] = f;
    }
    bool has(const std::string& path) const { return nodes.count(path) != 0; }

    std::vector<std::string> dirs(const std::string& dir) override {
        std::vector<std::string> out;
        for (const auto& [p, f] : nodes)
            if (parent(p) == dir) out.push_back(p.substr(dir.size() + 1));
        return out;
    }
    // As the real Fs: a clone's clean and pushed are known only when git is asked for (and the clone is not refused).
    Facts facts(const std::string& path, bool, bool git) override {
        ++looks;
        const auto it = nodes.find(path);
        if (it == nodes.end()) return Facts{};
        Facts f = it->second;
        if (git && f.git) gitAsked.push_back(path);
        if (!git || !f.gitRefused.empty()) f.clean = f.pushed = false;
        return f;
    }
    bool setAside(const std::string& path, const std::string& aside, std::string* why) override {
        if (failAside) {
            *why = "refused by the test";
            return false;
        }
        std::map<std::string, Facts> moved;
        for (auto it = nodes.begin(); it != nodes.end();) {
            if (within(it->first, path)) {
                Facts f = it->second;
                const std::string to = aside + it->first.substr(path.size());
                f.resolved = to;
                moved[to] = f;
                it = nodes.erase(it);
            } else {
                ++it;
            }
        }
        nodes.insert(moved.begin(), moved.end());
        asides.push_back(path);
        return true;
    }
    bool erase(const std::string& path, std::string*) override {
        for (auto it = nodes.begin(); it != nodes.end();)
            it = within(it->first, path) ? nodes.erase(it) : std::next(it);
        erased.push_back(path);
        return true;
    }

    static std::string parent(const std::string& path) {
        const auto slash = path.rfind('/');
        return slash == std::string::npos || slash == 0 ? std::string("/") : path.substr(0, slash);
    }

    std::map<std::string, Facts> nodes;
    std::vector<std::string> asides, erased, gitAsked;
    bool failAside = false;
    int looks = 0;
};

} // namespace nexus::housekeeping
