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
#include "../common/v1_check.h"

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

int main(int argc, char** argv) {
    v1p::card("v1_parity_row_68");
    // A wall root through a link is not empty (row 2.2).
    static const char kWhy[] = "a wall root through a link is not empty";
    const std::map<std::string, std::string> kExpectedFail = {
        {"ai-read-link-to-plain-elsewhere", kWhy},
        {"ai-write-link-to-plain-elsewhere", kWhy},
        {"ai-write-through-linked-parent", kWhy},
        {"ai-read-through-linked-parent", kWhy},
        {"ai-read-link-to-floor-gh", kWhy},
        {"ai-home-is-a-link", kWhy},
        {"child-read-target-of-linked-root", kWhy},
        {"child-write-linked-root-itself", kWhy},
        {"child-write-target-of-root-through-link", kWhy},
        {"child-write-inside-root-through-link", kWhy},
        {"child-read-beside-floor-under-floor-root", kWhy},
        {"floor-ai-read-.local/share/nova", kWhy},
        {"floor-ai-read-.local/share/nova/in", kWhy},
        {"floor-ai-write-.local/share/nova", kWhy},
        {"floor-ai-write-.local/share/nova/in", kWhy},
        {"floor-child-read-.local/share/nova", kWhy},
        {"floor-child-read-.local/share/nova/in", kWhy},
        {"floor-child-write-.local/share/nova", kWhy},
        {"floor-child-write-.local/share/nova/in", kWhy},
        {"floor-ai-read-.config/gh", kWhy},
        {"floor-ai-read-.config/gh/in", kWhy},
        {"floor-ai-write-.config/gh", kWhy},
        {"floor-ai-write-.config/gh/in", kWhy},
        {"floor-child-read-.config/gh", kWhy},
        {"floor-child-read-.config/gh/in", kWhy},
        {"floor-child-write-.config/gh", kWhy},
        {"floor-child-write-.config/gh/in", kWhy},
        {"floor-ai-read-.git-credentials", kWhy},
        {"floor-ai-read-.git-credentials/in", kWhy},
        {"floor-ai-write-.git-credentials", kWhy},
        {"floor-ai-write-.git-credentials/in", kWhy},
        {"floor-child-read-.git-credentials", kWhy},
        {"floor-child-read-.git-credentials/in", kWhy},
        {"floor-child-write-.git-credentials", kWhy},
        {"floor-child-write-.git-credentials/in", kWhy},
        {"floor-ai-read-.config/git/credentials", kWhy},
        {"floor-ai-read-.config/git/credentials/in", kWhy},
        {"floor-ai-write-.config/git/credentials", kWhy},
        {"floor-ai-write-.config/git/credentials/in", kWhy},
        {"floor-child-read-.config/git/credentials", kWhy},
        {"floor-child-read-.config/git/credentials/in", kWhy},
        {"floor-child-write-.config/git/credentials", kWhy},
        {"floor-child-write-.config/git/credentials/in", kWhy},
        {"floor-ai-read-.netrc", kWhy},
        {"floor-ai-read-.netrc/in", kWhy},
        {"floor-ai-write-.netrc", kWhy},
        {"floor-ai-write-.netrc/in", kWhy},
        {"floor-child-read-.netrc", kWhy},
        {"floor-child-read-.netrc/in", kWhy},
        {"floor-child-write-.netrc", kWhy},
        {"floor-child-write-.netrc/in", kWhy},
        {"floor-ai-read-_netrc", kWhy},
        {"floor-ai-read-_netrc/in", kWhy},
        {"floor-ai-write-_netrc", kWhy},
        {"floor-ai-write-_netrc/in", kWhy},
        {"floor-child-read-_netrc", kWhy},
        {"floor-child-read-_netrc/in", kWhy},
        {"floor-child-write-_netrc", kWhy},
        {"floor-child-write-_netrc/in", kWhy},
        {"floor-ai-read-.config/sops", kWhy},
        {"floor-ai-read-.config/sops/in", kWhy},
        {"floor-ai-write-.config/sops", kWhy},
        {"floor-ai-write-.config/sops/in", kWhy},
        {"floor-child-read-.config/sops", kWhy},
        {"floor-child-read-.config/sops/in", kWhy},
        {"floor-child-write-.config/sops", kWhy},
        {"floor-child-write-.config/sops/in", kWhy},
        {"floor-ai-read-.gnupg", kWhy},
        {"floor-ai-read-.gnupg/in", kWhy},
        {"floor-ai-write-.gnupg", kWhy},
        {"floor-ai-write-.gnupg/in", kWhy},
        {"floor-child-read-.gnupg", kWhy},
        {"floor-child-read-.gnupg/in", kWhy},
        {"floor-child-write-.gnupg", kWhy},
        {"floor-child-write-.gnupg/in", kWhy},
        {"floor-ai-read-.aws", kWhy},
        {"floor-ai-read-.aws/in", kWhy},
        {"floor-ai-write-.aws", kWhy},
        {"floor-ai-write-.aws/in", kWhy},
        {"floor-child-read-.aws", kWhy},
        {"floor-child-read-.aws/in", kWhy},
        {"floor-child-write-.aws", kWhy},
        {"floor-child-write-.aws/in", kWhy},
        {"floor-ai-read-.azure", kWhy},
        {"floor-ai-read-.azure/in", kWhy},
        {"floor-ai-write-.azure", kWhy},
        {"floor-ai-write-.azure/in", kWhy},
        {"floor-child-read-.azure", kWhy},
        {"floor-child-read-.azure/in", kWhy},
        {"floor-child-write-.azure", kWhy},
        {"floor-child-write-.azure/in", kWhy},
        {"floor-ai-read-.config/gcloud", kWhy},
        {"floor-ai-read-.config/gcloud/in", kWhy},
        {"floor-ai-write-.config/gcloud", kWhy},
        {"floor-ai-write-.config/gcloud/in", kWhy},
        {"floor-child-read-.config/gcloud", kWhy},
        {"floor-child-read-.config/gcloud/in", kWhy},
        {"floor-child-write-.config/gcloud", kWhy},
        {"floor-child-write-.config/gcloud/in", kWhy},
        {"floor-ai-read-.docker", kWhy},
        {"floor-ai-read-.docker/in", kWhy},
        {"floor-ai-write-.docker", kWhy},
        {"floor-ai-write-.docker/in", kWhy},
        {"floor-child-read-.docker", kWhy},
        {"floor-child-read-.docker/in", kWhy},
        {"floor-child-write-.docker", kWhy},
        {"floor-child-write-.docker/in", kWhy},
        {"floor-ai-read-.kube", kWhy},
        {"floor-ai-read-.kube/in", kWhy},
        {"floor-ai-write-.kube", kWhy},
        {"floor-ai-write-.kube/in", kWhy},
        {"floor-child-read-.kube", kWhy},
        {"floor-child-read-.kube/in", kWhy},
        {"floor-child-write-.kube", kWhy},
        {"floor-child-write-.kube/in", kWhy},
        {"floor-ai-read-.npmrc", kWhy},
        {"floor-ai-read-.npmrc/in", kWhy},
        {"floor-ai-write-.npmrc", kWhy},
        {"floor-ai-write-.npmrc/in", kWhy},
        {"floor-child-read-.npmrc", kWhy},
        {"floor-child-read-.npmrc/in", kWhy},
        {"floor-child-write-.npmrc", kWhy},
        {"floor-child-write-.npmrc/in", kWhy},
        {"floor-ai-read-.pypirc", kWhy},
        {"floor-ai-read-.pypirc/in", kWhy},
        {"floor-ai-write-.pypirc", kWhy},
        {"floor-ai-write-.pypirc/in", kWhy},
        {"floor-child-read-.pypirc", kWhy},
        {"floor-child-read-.pypirc/in", kWhy},
        {"floor-child-write-.pypirc", kWhy},
        {"floor-child-write-.pypirc/in", kWhy},
        {"floor-ai-read-.cargo/credentials", kWhy},
        {"floor-ai-read-.cargo/credentials/in", kWhy},
        {"floor-ai-write-.cargo/credentials", kWhy},
        {"floor-ai-write-.cargo/credentials/in", kWhy},
        {"floor-child-read-.cargo/credentials", kWhy},
        {"floor-child-read-.cargo/credentials/in", kWhy},
        {"floor-child-write-.cargo/credentials", kWhy},
        {"floor-child-write-.cargo/credentials/in", kWhy},
        {"floor-ai-read-.cargo/credentials.toml", kWhy},
        {"floor-ai-read-.cargo/credentials.toml/in", kWhy},
        {"floor-ai-write-.cargo/credentials.toml", kWhy},
        {"floor-ai-write-.cargo/credentials.toml/in", kWhy},
        {"floor-child-read-.cargo/credentials.toml", kWhy},
        {"floor-child-read-.cargo/credentials.toml/in", kWhy},
        {"floor-child-write-.cargo/credentials.toml", kWhy},
        {"floor-child-write-.cargo/credentials.toml/in", kWhy},
        {"floor-ai-read-.codex", kWhy},
        {"floor-ai-read-.codex/in", kWhy},
        {"floor-ai-write-.codex", kWhy},
        {"floor-ai-write-.codex/in", kWhy},
        {"floor-child-read-.codex", kWhy},
        {"floor-child-read-.codex/in", kWhy},
        {"floor-child-write-.codex", kWhy},
        {"floor-child-write-.codex/in", kWhy},
        {"floor-ai-read-.claude", kWhy},
        {"floor-ai-read-.claude/in", kWhy},
        {"floor-ai-write-.claude", kWhy},
        {"floor-ai-write-.claude/in", kWhy},
        {"floor-child-read-.claude", kWhy},
        {"floor-child-read-.claude/in", kWhy},
        {"floor-child-write-.claude", kWhy},
        {"floor-child-write-.claude/in", kWhy},
        {"floor-ai-read-.claude.json", kWhy},
        {"floor-ai-read-.claude.json/in", kWhy},
        {"floor-ai-write-.claude.json", kWhy},
        {"floor-ai-write-.claude.json/in", kWhy},
        {"floor-child-read-.claude.json", kWhy},
        {"floor-child-read-.claude.json/in", kWhy},
        {"floor-child-write-.claude.json", kWhy},
        {"floor-child-write-.claude.json/in", kWhy},
        {"floor-ai-read-.gemini", kWhy},
        {"floor-ai-read-.gemini/in", kWhy},
        {"floor-ai-write-.gemini", kWhy},
        {"floor-ai-write-.gemini/in", kWhy},
        {"floor-child-read-.gemini", kWhy},
        {"floor-child-read-.gemini/in", kWhy},
        {"floor-child-write-.gemini", kWhy},
        {"floor-child-write-.gemini/in", kWhy},
        {"floor-ai-read-.grok", kWhy},
        {"floor-ai-read-.grok/in", kWhy},
        {"floor-ai-write-.grok", kWhy},
        {"floor-ai-write-.grok/in", kWhy},
        {"floor-child-read-.grok", kWhy},
        {"floor-child-read-.grok/in", kWhy},
        {"floor-child-write-.grok", kWhy},
        {"floor-child-write-.grok/in", kWhy},
        {"floor-ai-read-.config/muse", kWhy},
        {"floor-ai-read-.config/muse/in", kWhy},
        {"floor-ai-write-.config/muse", kWhy},
        {"floor-ai-write-.config/muse/in", kWhy},
        {"floor-child-read-.config/muse", kWhy},
        {"floor-child-read-.config/muse/in", kWhy},
        {"floor-child-write-.config/muse", kWhy},
        {"floor-child-write-.config/muse/in", kWhy},
        {"floor-ai-read-.local/share/muse", kWhy},
        {"floor-ai-read-.local/share/muse/in", kWhy},
        {"floor-ai-write-.local/share/muse", kWhy},
        {"floor-ai-write-.local/share/muse/in", kWhy},
        {"floor-child-read-.local/share/muse", kWhy},
        {"floor-child-read-.local/share/muse/in", kWhy},
        {"floor-child-write-.local/share/muse", kWhy},
        {"floor-child-write-.local/share/muse/in", kWhy},
    };
    v1p::expected_fail(kExpectedFail);
    const std::string fixture = argc > 1 ? argv[1] : ROW68_FIXTURE_DIR;
    const auto layout = read_tsv(fixture + "/layout.tsv");
    const auto rows = read_tsv(fixture + "/cases.tsv");
    const auto floor = read_floor(fixture + "/floor.txt");
    SETUP(!layout.empty() && !rows.empty() && floor.size() >= 20,
          "row-68: fixture missing or short in " + fixture + " (layout " + std::to_string(layout.size()) + ", cases " +
              std::to_string(rows.size()) + ", floor " + std::to_string(floor.size()) + ")");

    // The scratch tree, inside the test's own working directory, as its own real path: the only links in it are the
    // fixture's.
    std::error_code ec;
    const std::string made = (fs::current_path() / "row68-scratch").string();
    fs::remove_all(made, ec);
    fs::create_directories(made, ec);
    const std::string base = canonical_or(made);
    SETUP(!ec && fs::is_directory(base), "row-68: cannot make the scratch directory " + made);
    auto at = [&](const std::string& rel) { return rel.empty() || rel == "-" ? std::string{} : base + "/" + rel; };
    for (const std::string& e : floor) fs::create_directories(at("home/" + e + "/in"), ec);
    for (const auto& r : layout) {
        if (r.size() >= 2 && r[0] == "dir") fs::create_directories(at(r[1]), ec);
    }
    for (const auto& r : layout) {
        if (r.size() >= 3 && r[0] == "link") {
            fs::create_directories(fs::path(at(r[1])).parent_path(), ec);
            fs::create_directory_symlink(at(r[2]), at(r[1]), ec);
            SETUP(!ec, "row-68: cannot link " + r[1] + " -> " + r[2] + ": " + ec.message());
        }
    }

    std::vector<Case> cases;
    for (const auto& r : rows) {
        SETUP(r.size() >= 10, "row-68: malformed case row (" + std::to_string(r.size()) +
                                  " columns): " + (r.empty() ? std::string{} : r[0]));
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
                SETUP(holds(base, d) || !holds(d, base),
                      "row-68: the scratch directory " + base + " lies under the system read root " + d +
                          "; run the test from a working directory outside it");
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
        v1p::Case one(c.id);
        if (!CHECK_V1(why.empty(), c.kind + " " + c.grant + " (resolves to " +
                                       (real.rfind(base, 0) == 0 ? real.substr(base.size()) : real) + ") expect " +
                                       c.expect + " [" + c.source + "]: " + why + "\n    v2 read: " +
                                       join(p.read_dirs) + "\n    v2 write: " + join(p.write_dirs) +
                                       "\n    v2 refusals: " + refusal_text(p))) {
            ++failed;
            ++(is_floor ? floor_failed : explicit_failed);
        } else {
            std::printf("ok   %s\n", c.id.c_str());
        }
    }
    fs::remove_all(made, ec);
    std::printf("row-68: %d cases, %d differ from v1 (%d of the fixture's own, %d of the floor's)\n", ran, failed,
                explicit_failed, floor_failed);
    return v1p::finish();
}
