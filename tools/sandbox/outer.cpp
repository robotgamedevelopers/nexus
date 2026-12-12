#include "sandbox.hpp"

namespace sandbox {

const char* const kOuterReadVariable = "NEXUS_WALL_READ";
const char* const kOuterWriteVariable = "NEXUS_WALL_WRITE";

namespace {

bool starts_with_prefix(const std::string& s, const std::string& prefix) {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

std::vector<std::string> outer_roots(const std::string& list) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (true) {
        const std::size_t colon = list.find(':', start);
        const std::string p = (colon == std::string::npos) ? list.substr(start) : list.substr(start, colon - start);
        if (!p.empty() && p[0] == '/') {
            out.push_back(clean_path(p));
            if (auto r = eval_symlinks(p)) {
                out.push_back(*r);
            }
        }
        if (colon == std::string::npos) break;
        start = colon + 1;
    }
    return out;
}

}  // namespace

std::optional<std::string> env_lookup(const std::vector<std::string>& env, const std::string& name) {
    const std::string prefix = name + "=";
    for (std::size_t i = env.size(); i > 0; --i) {
        const std::string& e = env[i - 1];
        if (starts_with_prefix(e, prefix)) {
            return e.substr(prefix.size());
        }
    }
    return std::nullopt;
}

std::optional<OuterWall> outer_wall_of(const std::vector<std::string>& env) {
    const auto r = env_lookup(env, kOuterReadVariable);
    const auto w = env_lookup(env, kOuterWriteVariable);
    if (!r && !w) {
        return std::nullopt;
    }
    OuterWall o;
    if (r) o.reads = outer_roots(*r);
    if (w) o.writes = outer_roots(*w);
    if (const auto home = env_lookup(env, "HOME"); home && !home->empty() && (*home)[0] == '/') {
        o.homes.push_back(clean_path(*home));
        if (auto resolved = eval_symlinks(*home)) {
            o.homes.push_back(*resolved);
        }
    }
    return o;
}

bool OuterWall::floor(const std::string& root) const {
    const std::string prefix = root + "/";
    for (const auto& h : homes) {
        if (h == root || starts_with_prefix(h, prefix)) {
            return true;
        }
    }
    return false;
}

bool OuterWall::holds(const std::string& resolved, const std::vector<std::string>& roots) const {
    for (const auto& r : roots) {
        if (r == "/" || floor(r)) {
            continue;
        }
        if (resolved == r || starts_with_prefix(resolved, r + "/")) {
            return true;
        }
    }
    return false;
}

std::vector<std::string> outer_env(const std::vector<std::string>& env) {
    std::vector<std::string> out;
    for (const char* name : {kOuterReadVariable, kOuterWriteVariable}) {
        if (const auto v = env_lookup(env, name)) {
            out.push_back(std::string(name) + "=" + *v);
        }
    }
    return out;
}

}  // namespace sandbox
