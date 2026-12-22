// v1 parity, PORTS row 32 (v1 #998, #1041): a refused live edit of the window's bundle draws nothing, leaves the frame
// as it was, and its reason goes to whoever made it, never to another AI.
//
// Drives v2's engine surfaces with tests/fixtures/v1-parity/row-32/refused-bundles.tsv (its README cites v1 source
// lines at main 01058c7a) on a private copy of the game tree (scripts/<prelude|policy|tools|fleet|sprint|views>/*.star):
//   window  UnifiedWindowEngine::render_surface_rgba before and after the module edit, same frame number: v1 draws
//           nothing (session_menu_unit refusedPolicyDrawsNothing: View::problem empty, no transcript entry), so
//           no WindowShell diagnostic is active and the frame's pixels are the same; the reason is still the
//           engine's (starlark_last_error names the setting) for whoever asks.
//   server  UnifiedServerEngine::handle_rpc: "aria" calls into the game (starlark.call), which finds the edit and
//           refuses it; aria's answer names the setting. "bea", another AI, then makes an unrelated call (bus.status):
//           v1 gives the reason to no other AI (AGENTS.md: "never to another AI, a friend note or a broadcast").
//
// Expected on v2 today (2542e007f): window FAILS (render_surface_rgba sets the panel's "script error: ... - showing
// the last good version" banner, engine.cpp UnifiedWindowEngine::render_surface_rgba); server-applier passes;
// server-other-ai FAILS (handle_rpc attaches "starlark_error" to every caller's reply, engine.cpp
// attach_starlark_error).
//
// No sockets or network; the tree copy and state live under the system temp directory and are removed.
// Usage: row32_window_parity_test [repo-root] [fixture-dir]

#include "app/engine/engine.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

#ifndef NEXUS_V1_PARITY_ROW32_ROOT
#define NEXUS_V1_PARITY_ROW32_ROOT "."
#endif
#ifndef NEXUS_V1_PARITY_ROW32_DIR
#define NEXUS_V1_PARITY_ROW32_DIR "tests/fixtures/v1-parity/row-32"
#endif

namespace {

namespace fs = std::filesystem;
namespace ae = nexus::app::engine;

int g_cases = 0;
int g_failed = 0;

void verdict(const std::string& id, bool ok, const std::string& why) {
    ++g_cases;
    if (!ok) ++g_failed;
    std::printf("%s row-32 %s%s%s\n", ok ? "PASS" : "FAIL", id.c_str(), ok ? "" : ": ", ok ? "" : why.c_str());
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void write_file(const fs::path& p, const std::string& text) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << text;
}

std::vector<std::vector<std::string>> read_tsv(const fs::path& p) {
    std::vector<std::vector<std::string>> rows;
    std::istringstream in(read_file(p));
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> cols;
        std::size_t at = 0;
        for (;;) {
            const std::size_t tab = line.find('\t', at);
            cols.push_back(line.substr(at, tab == std::string::npos ? std::string::npos : tab - at));
            if (tab == std::string::npos) break;
            at = tab + 1;
        }
        rows.push_back(std::move(cols));
    }
    return rows;
}

// A private copy of the game tree A13 loads (the subdirectories and file kind collect_game_tree_stat_stamp reads).
bool copy_game_tree(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    for (const char* sub : {"prelude", "policy", "tools", "fleet", "sprint", "views"}) {
        const fs::path src = from / "scripts" / sub;
        if (!fs::is_directory(src, ec)) continue;
        fs::create_directories(to / "scripts" / sub, ec);
        for (const auto& entry : fs::directory_iterator(src, ec)) {
            if (!entry.is_regular_file(ec) || entry.path().extension() != ".star") continue;
            fs::copy_file(entry.path(), to / "scripts" / sub / entry.path().filename(), fs::copy_options::overwrite_existing, ec);
            if (ec) return false;
        }
    }
    return fs::is_regular_file(to / "scripts" / "views" / "theme.star", ec);
}

// Applies the fixture's one textual edit to the copy; false when the text to replace is not there.
bool apply_edit(const fs::path& root, const std::vector<std::string>& row) {
    const fs::path file = root / row[1];
    std::string text = read_file(file);
    const std::size_t at = text.find(row[2]);
    if (at == std::string::npos) return false;
    text.replace(at, row[2].size(), row[3]);
    write_file(file, text);
    return true;
}

std::string active_diagnostics(const ae::UnifiedWindowEngine& win) {
    std::string out;
    for (const auto& d : win.shell().diagnostics())
        if (d.active) out += (out.empty() ? "" : " | ") + d.summary;
    return out;
}

}  // namespace

#include "../common/parity_line.h"
int main(int argc, char** argv) {
#if defined(_WIN32)
    std::printf("row-32 window: skipped on Windows\n");
    return 0;
#else
    const fs::path repo = argc > 1 ? fs::path(argv[1]) : fs::path(NEXUS_V1_PARITY_ROW32_ROOT);
    const fs::path dir = argc > 2 ? fs::path(argv[2]) : fs::path(NEXUS_V1_PARITY_ROW32_DIR);
    const fs::path scratch = fs::temp_directory_path() / ("nexus-v1parity-row32-" + std::to_string(::getpid()));
    std::error_code ec;
    fs::remove_all(scratch, ec);

    const auto rows = read_tsv(dir / "refused-bundles.tsv");
    if (rows.empty()) {
        std::printf("FAIL row-32 fixture: no rows in %s\n", (dir / "refused-bundles.tsv").string().c_str());
        return 1;
    }

    for (const auto& row : rows) {
        if (row.size() < 6) {
            verdict("fixture", false, "refused-bundles.tsv row with fewer than 6 columns");
            continue;
        }
        const std::string& id = row[0];
        const std::string& named = row[4];

        // --- window: nothing drawn, the frame unchanged, the reason kept for the applier ---
        {
            const fs::path root = scratch / (id + "-window");
            if (!copy_game_tree(repo, root)) {
                verdict(id + "/window", false, "could not copy the game tree from " + repo.string());
                continue;
            }
            ae::EngineConfig cfg;
            cfg.repo_root = root.string();
            cfg.viewport_w = 320;
            cfg.viewport_h = 200;
            ae::UnifiedWindowEngine win(cfg);
            std::string why;
            std::vector<std::uint8_t> good, after;
            if (!win.open(nullptr).ok()) {
                why = "the window engine did not open";
            } else if (!win.render_surface_rgba("scripts/views/fleet_app.star", "build_fleet_surface", "", 1, 320, 200, good).ok()) {
                why = "the good frame did not render";
            } else if (!active_diagnostics(win).empty()) {
                why = "a diagnostic is drawn before any edit: " + active_diagnostics(win);
            } else if (!apply_edit(root, row)) {
                why = "fixture edit not found in " + row[1];
            } else if (!win.render_surface_rgba("scripts/views/fleet_app.star", "build_fleet_surface", "", 1, 320, 200, after).ok()) {
                why = "the frame after the refused edit did not render";
            } else if (const std::string drawn = active_diagnostics(win); !drawn.empty()) {
                why = "the refusal is drawn in the person's window: " + drawn;
            } else if (after != good) {
                why = "the frame changed after a refused edit";
            }
            if (why.empty() && !has(win.starlark_last_error(), named))
                why = "the reason kept for the applier does not name " + named + ": " + win.starlark_last_error();
            verdict(id + "/window", why.empty(), why);
        }

        // --- server: the applier gets the reason, another AI does not ---
        {
            const fs::path root = scratch / (id + "-server");
            if (!copy_game_tree(repo, root)) {
                verdict(id + "/server", false, "could not copy the game tree from " + repo.string());
                continue;
            }
            fs::create_directories(scratch / (id + "-state"), ec);
            ae::EngineConfig cfg;
            cfg.repo_root = root.string();
            cfg.state_dir = (scratch / (id + "-state")).string();
            ae::UnifiedServerEngine srv(cfg);
            if (!srv.open().ok()) {
                verdict(id + "/server", false, "the server engine did not open");
                continue;
            }
            const std::string clean = srv.handle_rpc(
                "bea", R"({"op":"bus.status"})");
            if (!has(clean, "\"ok\":true")) {
                verdict(id + "/server", false, "baseline unrelated bus.status call failed: " + clean);
                srv.close();
                continue;
            }
            if (has(clean, "starlark_error")) {
                verdict(id + "/server", false, "a reload error is attached before any edit: " + clean);
                srv.close();
                continue;
            }
            if (!apply_edit(root, row)) {
                verdict(id + "/server", false, "fixture edit not found in " + row[1]);
                srv.close();
                continue;
            }
            const std::string applier = srv.handle_rpc(
                "aria", R"({"op":"starlark.call","module":"scripts/views/theme.star","fn":"resolve_theme","args":[]})");
            std::string why;
            if (!has(applier, named)) why = "the applier's answer does not name " + named + ": " + applier.substr(0, 400);
            else if (has(applier, row[5])) why = "the applier's reason is the generic list";
            verdict(id + "/server-applier", why.empty(), why);

            const std::string other = srv.handle_rpc(
                "bea", R"({"op":"bus.status"})");
            why.clear();
            if (has(other, "starlark_error") || has(other, named))
                why = "another AI's unrelated answer carries the refusal: " + other.substr(0, 400);
            else if (!has(other, "\"ok\":true"))
                why = "another AI's unrelated bus.status call failed: " + other.substr(0, 400);
            verdict(id + "/server-other-ai", why.empty(), why);
            srv.close();
        }
    }

    fs::remove_all(scratch, ec);
    std::printf("row-32 window: %d cases, %d failed\n", g_cases, g_failed);
    parity_line("v1parity_row32_window_test", g_cases - g_failed, g_failed);
    return g_failed == 0 && g_cases > 0 ? 0 : 1;
#endif
}
