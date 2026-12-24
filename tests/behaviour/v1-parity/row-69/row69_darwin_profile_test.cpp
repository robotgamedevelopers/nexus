// v1 parity, PORTS row 69 (v1.0.72, PR #1823): the walled macOS profile's Mach-lookup floor.
//
// Drives the row's v2 home, app/wall build_plan for a macOS host (a fake HostCapabilities, so it runs on any OS
// with no sandbox-exec), and checks WallPlan::darwin.profile_text against the v1 fixture in
// tests/fixtures/v1-parity/row-69/ (see its README for the v1 source lines). Profile text only: nothing is spawned.
//
// Usage: row69_darwin_profile_test [fixture-dir]   (default: NEXUS_ROW69_FIXTURE_DIR from the build)
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "wall.h"
#include "../common/v1_check.h"

using namespace nexus::app::wall;
namespace fs = std::filesystem;

namespace {

void check(bool ok, const std::string& what) { CHECK_V1(ok, what); }

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// Non-empty, non-comment lines.
std::vector<std::string> rules(const fs::path& p) {
    std::vector<std::string> out;
    std::istringstream in(read_file(p));
    for (std::string line; std::getline(in, line);) {
        if (line.empty() || line[0] == '#') continue;
        out.push_back(line);
    }
    return out;
}

std::vector<std::string> split_tab(const std::string& line) {
    std::vector<std::string> f;
    std::string cur;
    for (char c : line) {
        if (c == '\t') {
            f.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    f.push_back(cur);
    return f;
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::size_t count_of(const std::string& hay, const std::string& needle) {
    std::size_t n = 0;
    for (std::size_t at = hay.find(needle); at != std::string::npos; at = hay.find(needle, at + needle.size())) ++n;
    return n;
}

// Every (global-name "...") entry in the profile, in order.
std::vector<std::string> global_names(const std::string& text) {
    std::vector<std::string> out;
    const std::string open = "(global-name \"";
    for (std::size_t at = text.find(open); at != std::string::npos; at = text.find(open, at + 1)) {
        const std::size_t start = at + open.size();
        const std::size_t end = text.find('"', start);
        if (end == std::string::npos) break;
        out.push_back(text.substr(start, end - start));
    }
    return out;
}

}  // namespace

int main(int argc, char** argv) {
    v1p::card("v1_parity_row_69");
#ifdef NEXUS_ROW69_FIXTURE_DIR
    fs::path fixture = NEXUS_ROW69_FIXTURE_DIR;
#else
    fs::path fixture = "tests/fixtures/v1-parity/row-69";
#endif
    if (argc > 1) fixture = argv[1];
    SETUP(fs::exists(fixture / "cases.tsv"), "no fixture at " + fixture.string());

    std::string floor = read_file(fixture / "floor-mach-lookup.sbpl");
    while (!floor.empty() && floor.back() == '\n') floor.pop_back();
    const std::vector<std::string> forbidden = rules(fixture / "forbidden.txt");
    const std::vector<std::string> required = rules(fixture / "required.txt");
    const std::vector<std::string> cases = rules(fixture / "cases.tsv");
    SETUP(!floor.empty() && !forbidden.empty() && !required.empty() && !cases.empty(), "fixture files are non-empty");

    // The floor's own global names, from the fixture, for the floor-only cases.
    const std::vector<std::string> floor_names = global_names(floor);

    // Synthetic AI home (invented names), under the test's working directory.
    const fs::path base = fs::absolute("row69_root");
    fs::remove_all(base);
    const fs::path login_home = base / "home" / "pat";
    const fs::path ai_home = login_home / "NexusWorkspaces" / "wren";
    const fs::path tmp_dir = base / "tmp";
    fs::create_directories(ai_home);
    fs::create_directories(tmp_dir);

    HostCapabilities mac;
    mac.os = TargetOS::macos;
    mac.arch = CpuArch::arm64;
    mac.sandbox_exec_available = true;

    for (const std::string& line : cases) {
        const std::vector<std::string> f = split_tab(line);
        SETUP(f.size() == 4, "cases.tsv row has 4 fields: " + line);
        const std::string& name = f[0];
        v1p::Case c(name);
        const std::string& net = f[1];
        const bool gpu = f[2] == "yes";
        const bool floor_only = f[3] == "yes";

        WallPolicySpec s;
        s.role = SeatRole::ai;
        s.login_home = login_home.string();
        s.ai_home = ai_home.string();
        s.tmp_dir = tmp_dir.string();
        s.cwd = ai_home.string();
        s.preflight_command = false;
        s.argv = {"/bin/sh"};
        s.allow_gpu = gpu;
        if (net == "deny") {
            s.net_deny = true;
        } else if (net == "loopback") {
            s.net_deny = true;
            s.net_allow = {"127.0.0.1:47011"};
        } else if (net == "egress") {
            s.net_deny = true;
            s.net_egress_tcp = {443};
        } else if (net == "open") {
            s.net_deny = false;
        } else {
            SETUP(false, name + ": unknown net mode " + net);
        }

        const WallPlan p = build_plan(s, mac);
        std::string why;
        for (const Refusal& r : p.refusals) why += " " + r.code + ": " + r.detail + ";";
        check(p.ok() && !p.unwalled, name + ": plan builds walled" + why);
        const std::string& text = p.darwin.profile_text;
        check(!text.empty(), name + ": profile text is generated");

        check(count_of(text, floor) == 1, name + ": v1 floor mach-lookup block appears verbatim exactly once");
        const std::string ltext = lower(text);
        for (const std::string& bad : forbidden) {
            check(ltext.find(lower(bad)) == std::string::npos, name + ": profile must not contain " + bad);
        }
        for (const std::string& need : required) {
            check(text.find(need) != std::string::npos, name + ": profile must contain " + need);
        }
        if (floor_only) {
            check(global_names(text) == floor_names, name + ": the only global-name lookups are the floor's");
        }
    }

    fs::remove_all(base);
    return v1p::finish();
}
