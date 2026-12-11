#include "wall.h"

namespace nexus::nova {
namespace {

std::string realPathOrClean(const std::string& p, const RealpathFn& realpathFn) {
    if (realpathFn) {
        if (auto r = realpathFn(p)) {
            return *r;
        }
    }
    return cleanPath(p);
}

bool floorRoot(const std::string& root, const std::vector<std::string>& homes) {
    for (const auto& home : homes) {
        if (home == root || startsWith(home, root + "/")) {
            return true;
        }
    }
    return root == "/";
}

bool within(const std::string& path, const std::vector<std::string>& roots, const std::vector<std::string>& homes,
            const RealpathFn& realpathFn) {
    for (const auto& r : roots) {
        const std::string real = realPathOrClean(r, realpathFn);
        if (floorRoot(r, homes) || floorRoot(real, homes)) {
            continue;
        }
        for (const std::string& root : {r, real}) {
            if (path == root || startsWith(path, root + "/")) {
                return true;
            }
        }
    }
    return false;
}

std::string joinSpace(const std::vector<std::string>& items) {
    std::string out;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i > 0) {
            out.push_back(' ');
        }
        out.append(items[i]);
    }
    return out;
}

}  // namespace

std::string envValue(const std::vector<std::string>& env, std::string_view name) {
    const std::string prefix = std::string(name) + "=";
    for (std::size_t i = env.size(); i > 0; --i) {
        const std::string& kv = env[i - 1];
        if (startsWith(kv, prefix)) {
            return kv.substr(prefix.size());
        }
    }
    return {};
}

bool wallList(const std::vector<std::string>& env, std::string_view name, std::vector<std::string>& out) {
    out.clear();
    const std::string prefix = std::string(name) + "=";
    for (std::size_t i = env.size(); i > 0; --i) {
        const std::string& kv = env[i - 1];
        if (startsWith(kv, prefix)) {
            const std::string_view val = std::string_view(kv).substr(prefix.size());
            for (const auto& p : splitColon(val)) {
                if (isAbs(p)) {
                    out.push_back(cleanPath(p));
                }
            }
            return true;
        }
    }
    return false;
}

std::vector<std::string> resolvedGrants(const std::vector<std::string>& args, const RealpathFn& realpathFn) {
    std::vector<std::string> out = args;
    for (std::size_t i = 0; i + 1 < out.size() && out[i] != "--"; ++i) {
        if (out[i] == "--read" || out[i] == "--write") {
            out[i + 1] = realPathOrClean(cleanPath(out[i + 1]), realpathFn);
            ++i;
        }
    }
    return out;
}

std::vector<std::string> withDenies(const std::vector<std::string>& args, const std::vector<std::string>& env) {
    std::vector<std::string> denies;
    wallList(env, kWallDenyVariable, denies);
    std::vector<std::string> out;
    out.reserve(denies.size() * 2 + args.size());
    for (const auto& d : denies) {
        out.push_back("--deny");
        out.push_back(d);
    }
    out.insert(out.end(), args.begin(), args.end());
    return out;
}

std::string grantedDir(const std::vector<std::string>& args) {
    std::string readDir;
    for (std::size_t i = 0; i + 1 < args.size() && args[i] != "--"; ++i) {
        if (args[i] == "--write") {
            return args[i + 1];
        }
        if (args[i] == "--read") {
            if (readDir.empty()) {
                readDir = args[i + 1];
            }
            ++i;
        }
    }
    return readDir;
}

std::vector<std::string> wallEnv(const std::vector<std::string>& env) {
    std::vector<std::string> out;
    for (std::string_view name : {kWallReadVariable, kWallWriteVariable}) {
        const std::string prefix = std::string(name) + "=";
        for (std::size_t i = env.size(); i > 0; --i) {
            if (startsWith(env[i - 1], prefix)) {
                out.push_back(env[i - 1]);
                break;
            }
        }
    }
    return out;
}

bool wallHolds(const std::vector<std::string>& reads, const std::vector<std::string>& writes,
               const std::vector<std::string>& env, const RealpathFn& realpathFn, std::string& errOut) {
    errOut.clear();
    if (reads.empty() && writes.empty()) {
        return true;
    }
    std::vector<std::string> readRoots;
    std::vector<std::string> writeRoots;
    const bool okR = wallList(env, kWallReadVariable, readRoots);
    const bool okW = wallList(env, kWallWriteVariable, writeRoots);
    if (!okR || !okW) {
        errOut = std::string("this server named no process wall (") + std::string(kWallReadVariable) + ", " +
                 std::string(kWallWriteVariable) + "), so nexus_sandbox grants no directory; run it with no read or write";
        return false;
    }
    std::vector<std::string> homes;
    if (const std::string home = envValue(env, "HOME"); isAbs(home)) {
        homes.push_back(cleanPath(home));
        homes.push_back(realPathOrClean(home, realpathFn));
    }
    std::vector<std::string> denies;
    wallList(env, kWallDenyVariable, denies);
    std::vector<std::string> denied;
    denied.reserve(denies.size() * 2);
    for (const auto& d : denies) {
        denied.push_back(d);
        denied.push_back(realPathOrClean(d, realpathFn));
    }

    auto check = [&](std::string_view flag, const std::vector<std::string>& grants,
                     const std::vector<std::string>& roots) -> bool {
        for (const auto& g : grants) {
            if (!isAbs(g)) {
                errOut = std::string(flag) + " " + g + " is not an absolute path";
                return false;
            }
            const std::string clean = cleanPath(g);
            const std::string resolved = realPathOrClean(clean, realpathFn);
            for (const std::string& p : {clean, resolved}) {
                for (const auto& d : denied) {
                    if (p == d || startsWith(p, d + "/")) {
                        errOut = std::string(flag) + " " + g + " is inside " + d + ", a directory this AI is kept out of";
                        return false;
                    }
                }
            }
            if (!within(clean, roots, homes, realpathFn) || !within(resolved, roots, homes, realpathFn)) {
                errOut = std::string(flag) + " " + g +
                         " is outside the process wall (docs/policy.md \"The process wall\"); " + std::string(flag) +
                         " is limited to: " + joinSpace(roots);
                return false;
            }
        }
        return true;
    };

    if (!check("--read", reads, readRoots)) {
        return false;
    }
    return check("--write", writes, writeRoots);
}

}  // namespace nexus::nova
