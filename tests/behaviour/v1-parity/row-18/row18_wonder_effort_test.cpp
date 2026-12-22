// v1-parity row 18 (PORTS-sync.md): Muse's `wonder` sub-agent runs muse-wonder-1.0 at medium effort (main #1217,
// v1.0.62). Drives v2's home for the row (app/drivers: HarnessAdapter's Muse child-run resolution, write_muse_room,
// muse_subagent_instructions) with the fixture in tests/fixtures/v1-parity/row-18/, generated from main 01058c7a.
//
// Usage: v1_parity_row18_test <fixture-dir>
// Prints one PASS/FAIL line per case; exits 1 if any case fails. No network, sockets or real time; the only file
// I/O is reading the fixture and one private temp directory for the Muse room.

#include "adapters.h"
#include "wall_spec.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

using namespace nexus::app::drivers;
namespace fs = std::filesystem;

namespace {

int g_failed = 0;
int g_passed = 0;

void report(bool ok, const std::string& name, const std::string& detail = "") {
    if (ok) {
        ++g_passed;
        std::printf("PASS %s\n", name.c_str());
    } else {
        ++g_failed;
        std::printf("FAIL %s%s%s\n", name.c_str(), detail.empty() ? "" : ": ", detail.c_str());
    }
}

bool read_file(const fs::path& p, std::string& out) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

std::vector<std::string> split_tabs(const std::string& line) {
    std::vector<std::string> cols;
    std::size_t start = 0;
    while (true) {
        const std::size_t tab = line.find('\t', start);
        cols.push_back(line.substr(start, tab == std::string::npos ? std::string::npos : tab - start));
        if (tab == std::string::npos) break;
        start = tab + 1;
    }
    return cols;
}

// Data rows of a TSV fixture (header skipped).
std::vector<std::vector<std::string>> read_tsv(const fs::path& p) {
    std::vector<std::vector<std::string>> rows;
    std::ifstream in(p, std::ios::binary);
    std::string line;
    bool header = true;
    while (std::getline(in, line)) {
        if (header) { header = false; continue; }
        if (line.empty()) continue;
        rows.push_back(split_tabs(line));
    }
    return rows;
}

std::string quoted(const std::pair<std::string, std::string>& run) {
    return "(" + run.first + ", " + run.second + ")";
}

// The (model, effort) v2 records for one Muse child item started under a parent at (model, effort).
bool child_run(const std::string& parent_model, const std::string& parent_effort, const std::string& item_json,
               std::pair<std::string, std::string>& out) {
    HarnessAdapter muse(Harness::Muse);
    muse.set_parent_model_effort(parent_model, parent_effort);
    std::vector<proto::DriverMessage> evs;
    const std::string line =
        R"({"jsonrpc":"2.0","method":"item/started","params":{"item":)" + item_json + "}}";
    if (!muse.feed_vendor_line(line, 1, evs).is_ok()) return false;
    const auto runs = muse.active_child_runs();
    if (runs.empty()) return false;
    out = runs.back();
    return true;
}

void check_child_runs(const fs::path& dir) {
    const auto rows = read_tsv(dir / "child_runs.tsv");
    report(rows.size() == 8, "child_runs.tsv has 8 cases", std::to_string(rows.size()));
    for (const auto& r : rows) {
        if (r.size() != 6) { report(false, "child_runs row", "expected 6 columns"); continue; }
        const std::pair<std::string, std::string> want{r[4], r[5]};
        std::pair<std::string, std::string> got;
        if (!child_run(r[1], r[2], r[3], got)) {
            report(false, "child-run/" + r[0], "no child run recorded");
            continue;
        }
        report(got == want, "child-run/" + r[0], "want " + quoted(want) + " got " + quoted(got));
    }
}

void check_room(const fs::path& dir) {
#if defined(_WIN32)
    report(true, "room (skipped on Windows: write_muse_room is POSIX-only)");
    (void)dir;
#else
    std::string tmpl = (fs::temp_directory_path() / "v1-parity-row18-XXXXXX").string();
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    if (::mkdtemp(buf.data()) == nullptr) { report(false, "room", "mkdtemp failed"); return; }
    const fs::path home(buf.data());
    const Status st = write_muse_room(home.string(), true);
    report(st.is_ok(), "room/write_muse_room");
    for (const auto& r : read_tsv(dir / "role_defaults.tsv")) {
        if (r.empty()) continue;
        const std::string name = r[0];
        std::string want, got;
        if (!read_file(dir / "room" / (name + ".md"), want)) { report(false, "room/" + name, "fixture missing"); continue; }
        if (!read_file(home / "room" / ".agents" / "agents" / (name + ".md"), got)) {
            report(false, "room/" + name + ".md", "not written");
            continue;
        }
        report(got == want, "room/" + name + ".md", "differs from v1:\n--- v1\n" + want + "--- v2\n" + got);
    }
    std::error_code ec;
    fs::remove_all(home, ec);
#endif
}

void check_role_table(const fs::path& dir) {
    // Each role's defaults as v1's SUBAGENT_ROLES gives them, seen through a bare child of that role.
    for (const auto& r : read_tsv(dir / "role_defaults.tsv")) {
        if (r.size() != 4) { report(false, "role_defaults row", "expected 4 columns"); continue; }
        const std::pair<std::string, std::string> want{r[1], r[2]};
        std::pair<std::string, std::string> got;
        const std::string item = R"({"kind":"subagent","itemId":"rd","agentPath":"main/)" + r[0] +
                                 R"(/1","status":"inProgress"})";
        // A parent unlike every role, so a role that fell back to the parent shows it.
        if (!child_run("muse-parent-x", "low", item, got)) { report(false, "role/" + r[0], "no child run"); continue; }
        report(got == want, "role/" + r[0], "want " + quoted(want) + " got " + quoted(got));
    }
}

void check_instructions(const fs::path& dir) {
    std::string want;
    if (!read_file(dir / "subagent_instructions.txt", want)) { report(false, "instructions", "fixture missing"); return; }
    const std::string got = muse_subagent_instructions();
    report(got == want, "instructions/exact", "differs from v1:\n--- v1\n" + want + "\n--- v2\n" + got);
    report(got.find("wonder: muse-wonder-1.0, medium") != std::string::npos, "instructions/wonder-medium");
}

} // namespace

#include "../common/parity_line.h"
int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <fixture-dir>\n", argv[0]);
        return 2;
    }
    const fs::path dir(argv[1]);
    if (!fs::exists(dir / "child_runs.tsv")) {
        std::fprintf(stderr, "fixture not found in %s\n", argv[1]);
        return 2;
    }
    check_role_table(dir);
    check_child_runs(dir);
    check_room(dir);
    check_instructions(dir);
    std::printf("%d passed, %d failed\n", g_passed, g_failed);
    parity_line("v1_parity_row18", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
