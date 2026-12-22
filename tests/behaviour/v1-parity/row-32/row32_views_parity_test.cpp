// v1 parity, PORTS row 32 (v1 #998, #1041): a refused live UI edit is said back to whoever made it, names the
// setting, and changes nothing; the next good edit is taken at once.
//
// Drives v2's S3 views host (scripts/views/host ViewsHost: theme.star's apply_layer_op and the live bundle reload) with
// tests/fixtures/v1-parity/row-32 (its README cites the v1 source lines at main 01058c7a for every case):
//   refused-edits.tsv    apply_ui_layer_op("set", key, value) by the AI "aria": refused, the error names the setting
//                        and is never the generic list, and the live layer, theme and generation are unchanged
//   taken-edits.tsv      a good edit after the refusals is live at once
//   refused-bundles.tsv  a scripts/views module edited so its answer is invalid: the reload is refused, the reason names
//                        the setting, the last good bundle and theme stay; the fixed bundle is taken again
//
// Expected on v2 today (2542e007f): tab-style-opacity and the bundle case pass; ui-flags-mac-mode,
// ui-style-unknown and scanner-motion FAIL, since theme.star's _validate_merged takes any ui_flags / ui_style value
// and any transcript_style key but hide_mode (v1 refuses each and names it).
//
// No time, sockets or network. Usage: row32_views_parity_test [repo-root] [fixture-dir]

#include "views_host.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#ifndef NEXUS_V1_PARITY_ROW32_ROOT
#define NEXUS_V1_PARITY_ROW32_ROOT "."
#endif
#ifndef NEXUS_V1_PARITY_ROW32_DIR
#define NEXUS_V1_PARITY_ROW32_DIR "tests/fixtures/v1-parity/row-32"
#endif

namespace {

using namespace nexus::views;
namespace fs = std::filesystem;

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

// The fixture's rows: tab-separated, '#' lines and blank lines skipped.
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

std::vector<ModuleSource> read_sources(const std::string& root) {
    std::vector<ModuleSource> out;
    for (const auto& rel : ViewsHost::default_module_paths(true)) out.push_back(ModuleSource{rel, read_file(fs::path(root) / rel)});
    return out;
}

struct Live {
    uint64_t generation = 0;
    std::string theme;
    std::string layer;
};

Live live(const ViewsHost& host) {
    Live l;
    if (const auto snap = host.snapshot()) {
        l.generation = snap->generation;
        l.theme = detail::json_dump(snap->resolved_theme);
        l.layer = detail::json_dump(snap->ui_layer);
    }
    return l;
}

bool same(const Live& a, const Live& b) { return a.generation == b.generation && a.theme == b.theme && a.layer == b.layer; }

}  // namespace

#include "../common/parity_line.h"
int main(int argc, char** argv) {
    const std::string root = argc > 1 ? argv[1] : NEXUS_V1_PARITY_ROW32_ROOT;
    const fs::path dir = argc > 2 ? fs::path(argv[2]) : fs::path(NEXUS_V1_PARITY_ROW32_DIR);

    const auto sources = read_sources(root);
    ViewsHost host;
    const CompileReport first = host.load_from_sources(sources);
    if (!first.ok) {
        std::printf("FAIL row-32 setup: the packaged scripts/views bundle did not load: %s\n", first.error.c_str());
        return 1;
    }

    // refused-edits.tsv: id, key, value_json, names, never, v1_reason, v1_source
    for (const auto& row : read_tsv(dir / "refused-edits.tsv")) {
        if (row.size() < 6) {
            verdict("fixture", false, "refused-edits.tsv row with fewer than 6 columns");
            continue;
        }
        const std::string& id = row[0];
        detail::JsonValue value;
        std::string jerr;
        if (!detail::parse_json(row[2], value, jerr)) {
            verdict(id, false, "fixture value is not JSON: " + jerr);
            continue;
        }
        const Live before = live(host);
        const LayerOpOutcome out = host.apply_ui_layer_op("set", row[1], value, "aria", "row-32 fixture", 1000);
        const Live after = live(host);
        std::string why;
        if (out.ok) {
            why = "v2 took " + row[1] + " = " + row[2] + "; v1 refuses it (\"" + row[5] + "\")";
            // Take it back so the next case starts from the last good settings.
            (void)host.apply_ui_layer_op("undo", "", detail::JsonValue(nullptr), "aria", "row-32 fixture", 1001);
        } else if (!has(out.error, row[3])) {
            why = "the reason does not name " + row[3] + ": " + out.error;
        } else if (has(out.error, row[4])) {
            why = "the reason is the generic list, not the setting: " + out.error;
        } else if (!same(before, after)) {
            why = "a refused edit changed the live layer, theme or generation";
        }
        verdict(id, why.empty(), why);
        if (!out.ok || !why.empty()) std::printf("  reason given to aria: %s\n", out.error.c_str());
    }

    // taken-edits.tsv: id, key, value_json, expect_json
    for (const auto& row : read_tsv(dir / "taken-edits.tsv")) {
        if (row.size() < 4) {
            verdict("fixture", false, "taken-edits.tsv row with fewer than 4 columns");
            continue;
        }
        detail::JsonValue value;
        std::string jerr;
        (void)detail::parse_json(row[2], value, jerr);
        const Live before = live(host);
        const LayerOpOutcome out = host.apply_ui_layer_op("set", row[1], value, "aria", "row-32 fixture", 2000);
        const Live after = live(host);
        std::string why;
        if (!out.ok) {
            why = "a good edit was refused: " + out.error;
        } else if (after.generation <= before.generation) {
            why = "a good edit did not advance the live generation";
        } else {
            detail::JsonValue expect;
            (void)detail::parse_json(row[3], expect, jerr);
            const detail::JsonValue* at = nullptr;
            if (const auto snap = host.snapshot()) {
                at = &snap->ui_layer;
                std::size_t from = 0;
                while (at) {
                    const std::size_t dot = row[1].find('.', from);
                    const std::string part = row[1].substr(from, dot == std::string::npos ? std::string::npos : dot - from);
                    const auto* obj = at->as_object();
                    const auto it = obj ? obj->find(part) : detail::JsonObject::const_iterator{};
                    at = obj && it != obj->end() ? &it->second : nullptr;
                    if (dot == std::string::npos) break;
                    from = dot + 1;
                }
                if (!at || detail::json_dump(*at) != detail::json_dump(expect))
                    why = "the live layer does not hold " + row[1] + " = " + row[3] + ": " + after.layer;
            } else {
                why = "no live snapshot after a good edit";
            }
        }
        verdict(row[0], why.empty(), why);
    }

    // refused-bundles.tsv: id, module, find, replace, names, never, v1_reason, v1_source
    for (const auto& row : read_tsv(dir / "refused-bundles.tsv")) {
        if (row.size() < 6) {
            verdict("fixture", false, "refused-bundles.tsv row with fewer than 6 columns");
            continue;
        }
        const std::string& id = row[0];
        auto edited = sources;
        bool found = false;
        for (auto& m : edited) {
            if (m.name != row[1]) continue;
            const std::size_t at = m.source.find(row[2]);
            if (at != std::string::npos) {
                m.source.replace(at, row[2].size(), row[3]);
                found = true;
            }
        }
        if (!found) {
            verdict(id, false, "fixture edit not found in " + row[1] + ": " + row[2]);
            continue;
        }
        const Live before = live(host);
        const uint64_t rejected = host.rejected_reloads();
        const CompileReport rep = host.load_from_sources(edited);
        const Live after = live(host);
        std::string why;
        if (rep.ok) {
            why = "v2 took the bundle with " + row[3] + " in " + row[1] + "; v1 refuses it (\"" + row[6] + "\")";
        } else if (host.rejected_reloads() != rejected + 1) {
            why = "the refusal was not counted";
        } else if (!has(rep.error, row[4])) {
            why = "the reason does not name " + row[4] + ": " + rep.error;
        } else if (has(rep.error, row[5])) {
            why = "the reason is the generic list, not the setting";
        } else if (!same(before, after)) {
            why = "the refused bundle replaced the last good one";
        } else {
            // Fixed and applied again: taken at once, no restart.
            const CompileReport again = host.load_from_sources(sources);
            if (!again.ok) why = "the fixed bundle was not taken: " + again.error;
            else if (live(host).generation <= after.generation) why = "the fixed bundle did not advance the generation";
        }
        verdict(id, why.empty(), why);
        if (!rep.ok) std::printf("  reason: %s\n", rep.error.substr(0, rep.error.find('\n')).c_str());
    }

    // v1-only-wording.tsv: the exact v1 strings v2 has no surface for yet (named, not driven).
    for (const auto& row : read_tsv(dir / "v1-only-wording.tsv"))
        if (!row.empty()) std::printf("NOTE row-32 %s: v1 surface not in v2 yet (not driven)\n", row[0].c_str());

    std::printf("row-32 views: %d cases, %d failed\n", g_cases, g_failed);
    parity_line("v1parity_row32_views_test", g_cases - g_failed, g_failed);
    return g_failed == 0 && g_cases > 0 ? 0 : 1;
}
