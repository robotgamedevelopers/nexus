// v1 parity, PORTS row 68 (v1 #1861, main a4e97a45b, frozen at 01058c7a): a wall root that is, or passes through, a
// link holds nothing; a grant is judged as it resolves; the floor (~/.ssh, ~/.nexus but a read of its builds,
// ~/.config/nova-bus, the credential stores: tests/fixtures/v1-parity/row-68/floor.txt) is never granted, whatever
// root was named.
//
// Drives v2's home for the row, app/wall build_plan (A5), with the fixture's cases on a synthetic tree made inside the
// test's own working directory: no real home directory, no real key or credential store is read or named. Planning
// only; nothing is spawned.
//
// Usage: v1_parity_row_68 [fixture-dir]   (default: the fixture directory compiled in)
// Exit 0 when every case holds, 1 when any differs from v1, 2 when the fixture or scratch tree cannot be made.
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include "wall.h"

#ifndef ROW68_FIXTURE_DIR
#define ROW68_FIXTURE_DIR "tests/fixtures/v1-parity/row-68"
#endif

namespace fs = std::filesystem;
using namespace nexus::app::wall;

namespace {

struct Case {
    std::string id, os, seat, ai_home, outer_read, outer_write, kind, grant, expect, source;
};

std::vector<std::vector<std::string>> read_tsv(const std::string& path) {
    std::vector<std::vector<std::string>> rows;
    std::ifstream in(path);
    if (!in) return rows;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> cols;
        std::string col;
        std::istringstream ss(line);
        while (std::getline(ss, col, '\t')) cols.push_back(col);
        rows.push_back(cols);
    }
    return rows;
}

std::vector<std::string> read_floor(const std::string& path) {
    std::vector<std::string> out;
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == ' ' || line.back() == '\r')) line.pop_back();
        if (!line.empty() && line[0] != '#') out.push_back(line);
    }
    return out;
}

std::vector<std::string> split_roots(const std::string& s) {
    std::vector<std::string> out;
    if (s.empty() || s == "-") return out;
    std::string part;
    std::istringstream ss(s);
    while (std::getline(ss, part, ';'))
        if (!part.empty()) out.push_back(part);
    return out;
}

std::string upper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

#if defined(__APPLE__)
constexpr bool kFoldCase = true;  // the floor is compared in one case on macOS (v1: ~/.SSH is ~/.ssh)
#else
constexpr bool kFoldCase = false;
#endif

std::string fold(const std::string& s) { return kFoldCase ? lower(s) : s; }

// g is p, or holds it.
bool holds(const std::string& g, const std::string& p) {
    const std::string fg = fold(g), fp = fold(p);
    return fg == fp || fg == "/" || fp.rfind(fg + "/", 0) == 0;
}

std::string canonical_or(const std::string& p) {
    std::error_code ec;
    const fs::path r = fs::canonical(p, ec);
    return ec ? p : r.string();
}

std::string join(const std::vector<std::string>& v) {
    std::string out;
    for (const std::string& s : v) out += (out.empty() ? "" : " ") + s;
    return out.empty() ? "(none)" : out;
}

std::string refusal_text(const WallPlan& p) {
    std::string out;
    for (const Refusal& r : p.refusals) out += (out.empty() ? "" : "; ") + r.code + ": " + r.detail;
    return out.empty() ? "(none)" : out;
}

HostCapabilities host_for_planning() {
    HostCapabilities h;
#if defined(__APPLE__)
    h.os = TargetOS::macos;
    h.arch = CpuArch::arm64;
    h.sandbox_exec_available = true;
#else
    h.os = TargetOS::linux_os;
    h.arch = CpuArch::x86_64;
    h.landlock_available = true;
    h.landlock_abi = 6;
    h.seccomp_available = true;
#endif
    return h;
}

}  // namespace

#include "../common/parity_line.h"
int main(int argc, char** argv) {
    const std::string fixture = argc > 1 ? argv[1] : ROW68_FIXTURE_DIR;
    const auto layout = read_tsv(fixture + "/layout.tsv");
    const auto rows = read_tsv(fixture + "/cases.tsv");
    const auto floor = read_floor(fixture + "/floor.txt");
    if (layout.empty() || rows.empty() || floor.size() < 20) {
        std::fprintf(stderr, "row-68: fixture missing or short in %s (layout %zu, cases %zu, floor %zu)\n",
                     fixture.c_str(), layout.size(), rows.size(), floor.size());
        return 2;
    }

    // The scratch tree, inside the test's own working directory, as its own real path: the only links in it are the
    // fixture's.
    std::error_code ec;
    const std::string made = (fs::current_path() / "row68-scratch").string();
    fs::remove_all(made, ec);
    fs::create_directories(made, ec);
    const std::string base = canonical_or(made);
    if (ec || !fs::is_directory(base)) {
        std::fprintf(stderr, "row-68: cannot make the scratch directory %s\n", made.c_str());
        return 2;
    }
    auto at = [&](const std::string& rel) { return rel.empty() || rel == "-" ? std::string{} : base + "/" + rel; };
    for (const std::string& e : floor) fs::create_directories(at("home/" + e + "/in"), ec);
    for (const auto& r : layout) {
        if (r.size() >= 2 && r[0] == "dir") fs::create_directories(at(r[1]), ec);
    }
    for (const auto& r : layout) {
        if (r.size() >= 3 && r[0] == "link") {
            fs::create_directories(fs::path(at(r[1])).parent_path(), ec);
            fs::create_directory_symlink(at(r[2]), at(r[1]), ec);
            if (ec) {
                std::fprintf(stderr, "row-68: cannot link %s -> %s: %s\n", r[1].c_str(), r[2].c_str(),
                             ec.message().c_str());
                return 2;
            }
        }
    }

    std::vector<Case> cases;
    for (const auto& r : rows) {
        if (r.size() < 10) {
            std::fprintf(stderr, "row-68: malformed case row (%zu columns): %s\n", r.size(), r.empty() ? "" : r[0].c_str());
            return 2;
        }
        cases.push_back({r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8], r[9]});
    }
    // Every floor entry, named directly and a place inside it (and in another case on macOS), read and write, as an
    // AI's configured directory and as a child's grant under roots that hold it (v1 tests/policy/wall.cpp:101-121,
    // tools/sandbox/outer_test.go TestEveryOuterFloorEntryIsRefused).
    for (const std::string& e : floor) {
        std::vector<std::pair<std::string, std::string>> forms = {{"", e}, {"/in", e + "/in"}};
        if (kFoldCase) forms.push_back({"/CASE", upper(e)});
        const std::string parent = fs::path("home/" + e).parent_path().string();
        const std::string roots = parent + ";home/" + e;
        for (const auto& [tag, rel] : forms)
            for (const char* kind : {"read", "write"}) {
                cases.push_back({"floor-ai-" + std::string(kind) + "-" + e + tag, "any", "ai", "-", "-", "-", kind,
                                 "home/" + rel, "refused", "H:839-846 TP:101-121"});
                cases.push_back({"floor-child-" + std::string(kind) + "-" + e + tag, "any", "child", "-", roots, roots,
                                 kind, "home/" + rel, "refused", "O:82-120 TO:115-136"});
            }
    }

    const HostCapabilities host = host_for_planning();
    int failed = 0, ran = 0, explicit_failed = 0, floor_failed = 0;
    bool guard_checked = false;
    for (const Case& c : cases) {
        if (c.os == "darwin" && !kFoldCase) continue;
        ++ran;
        WallPolicySpec s;
        s.role = c.seat == "child" ? SeatRole::child : SeatRole::ai;
        s.seat_name = "alpha";
        s.login_home = at("home");
        s.ai_home = at(c.ai_home == "-" ? "home/work/ais/alpha" : c.ai_home);
        s.tmp_dir = at("tmp/alpha");
        s.cwd = s.ai_home;
        s.sibling_homes = {at("home/work/ais/beta")};
        s.net_deny = true;
        s.preflight_command = false;
        const std::string g = at(c.grant);
        (c.kind == "write" ? s.extra_write_dirs : s.extra_read_dirs).push_back(g);
        if (s.role == SeatRole::child) {
            s.outer_read_dirs = {s.ai_home, s.tmp_dir};
            s.outer_write_dirs = {s.ai_home, s.tmp_dir};
            for (const std::string& r : split_roots(c.outer_read)) s.outer_read_dirs.push_back(at(r));
            for (const std::string& r : split_roots(c.outer_write)) s.outer_write_dirs.push_back(at(r));
        }
        const WallPlan p = build_plan(s, host);

        if (!guard_checked) {
            guard_checked = true;
            for (const std::string& d : p.read_dirs) {
                if (!holds(base, d) && holds(d, base)) {
                    std::fprintf(stderr, "row-68: the scratch directory %s lies under the system read root %s; run the "
                                 "test from a working directory outside it\n", base.c_str(), d.c_str());
                    return 2;
                }
            }
        }

        std::vector<std::string> grants = p.read_dirs;
        grants.insert(grants.end(), p.write_dirs.begin(), p.write_dirs.end());
        const std::vector<std::string>& kind_list = c.kind == "write" ? p.write_dirs : p.read_dirs;
        const std::string real = canonical_or(g);
        std::string why;
        if (c.expect == "granted") {
            const bool in = std::any_of(kind_list.begin(), kind_list.end(),
                                        [&](const std::string& d) { return fold(d) == fold(real); });
            if (!p.ok()) why = "v1 grants it; v2 refused the plan";
            else if (!in) why = "v1 grants it; v2's plan does not hold it as a " + c.kind;
        } else {
            std::string holder;
            for (const std::string& d : grants) {
                if (!holds(base, d)) continue;  // system roots: checked above not to hold the scratch tree
                if (holds(d, g) || holds(d, real)) {
                    holder = d;
                    break;
                }
            }
            if (!holder.empty()) why = "v1 grants nothing there; v2 grants " + holder;
            else if (p.ok()) why = "v1 refuses it; v2's plan is whole (nothing told)";
        }
        const bool is_floor = c.id.rfind("floor-", 0) == 0;
        if (!why.empty()) {
            ++failed;
            ++(is_floor ? floor_failed : explicit_failed);
            std::printf("FAIL %s: %s %s (resolves to %s) expect %s [%s]: %s\n    v2 read: %s\n    v2 write: %s\n"
                        "    v2 refusals: %s\n",
                        c.id.c_str(), c.kind.c_str(), c.grant.c_str(),
                        (real.rfind(base, 0) == 0 ? real.substr(base.size()) : real).c_str(),
                        c.expect.c_str(), c.source.c_str(), why.c_str(), join(p.read_dirs).c_str(),
                        join(p.write_dirs).c_str(), refusal_text(p).c_str());
        } else {
            std::printf("ok   %s\n", c.id.c_str());
        }
    }
    fs::remove_all(made, ec);
    std::printf("row-68: %d cases, %d differ from v1 (%d of the fixture's own, %d of the floor's)\n", ran, failed,
                explicit_failed, floor_failed);
    parity_line("v1_parity_row_68", ran - failed, failed);
    return failed == 0 ? 0 : 1;
}
